#include "fairy_protocol.h"

namespace fairy {

const char* SERVICE_UUID     = "49535343-fe7d-4ae5-8fa9-9fafd205e455";
const char* CHAR_WRITE_UUID  = "49535343-8841-43f4-a8d4-ecbe34729bb3";
const char* CHAR_NOTIFY_UUID = "49535343-1e4d-4bd9-ba61-23c647249616";

uint8_t checksum(const uint8_t* data, size_t len) {
    uint32_t sum = 0;
    for (size_t i = 0; i < len; i++) sum += data[i];
    return static_cast<uint8_t>(sum & 0xFF);
}

std::vector<uint8_t> buildPacket(uint8_t type, const std::vector<uint8_t>& payload) {
    std::vector<uint8_t> p;
    p.reserve(payload.size() + 4);
    p.push_back(0xAA);
    p.push_back(type);
    p.push_back(static_cast<uint8_t>(payload.size()));
    p.insert(p.end(), payload.begin(), payload.end());
    p.push_back(checksum(p.data(), p.size()));
    return p;
}

std::vector<uint8_t> buildPower(bool on) {
    return buildPacket(CMD_POWER, {on ? 0x01 : 0x00});
}

std::vector<uint8_t> buildColor(uint16_t hue, uint16_t sat, uint16_t bri) {
    if (hue > 359) hue = 359;
    if (sat > 1000) sat = 1000;
    if (bri > 1000) bri = 1000;
    std::vector<uint8_t> payload = {
        0x01, // mode couleur
        static_cast<uint8_t>(hue >> 8), static_cast<uint8_t>(hue & 0xFF),
        static_cast<uint8_t>(sat >> 8), static_cast<uint8_t>(sat & 0xFF),
        static_cast<uint8_t>(bri >> 8), static_cast<uint8_t>(bri & 0xFF),
    };
    return buildPacket(CMD_COLOR, payload);
}

std::vector<uint8_t> buildPreset(uint8_t preset, uint16_t speed) {
    std::vector<uint8_t> payload = {
        0x02, // mode preset
        preset,
        static_cast<uint8_t>(speed >> 8), static_cast<uint8_t>(speed & 0xFF),
    };
    return buildPacket(CMD_COLOR, payload);
}

std::vector<uint8_t> buildD0(uint8_t motion, uint8_t brightness, uint16_t speed, uint8_t action) {
    if (brightness > 100) brightness = 100;
    if (speed > 100) speed = 100;
    return buildPacket(CMD_D0, {
        motion,
        brightness,
        static_cast<uint8_t>(speed & 0xFF),
        action,
    });
}

std::vector<std::vector<uint8_t>> buildPixelPackets(const std::vector<uint8_t>& pixels,
                                                    size_t perPacket) {
    std::vector<std::vector<uint8_t>> packets;
    if (perPacket == 0) perPacket = MAX_PIXELS_PER_PACKET;
    if (pixels.size() > MAX_STRING_LEDS) {
        // Tronque proprement plutôt que d'envoyer un paquet invalide.
        packets.reserve(1);
    }
    size_t count = pixels.size();
    if (count > MAX_STRING_LEDS) count = MAX_STRING_LEDS;

    for (size_t off = 0; off < count; off += perPacket) {
        size_t n = (count - off < perPacket) ? (count - off) : perPacket;
        std::vector<uint8_t> payload;
        payload.reserve(1 + n * 3);
        payload.push_back(DIY_SLOT);
        for (size_t i = 0; i < n; i++) {
            uint16_t index = static_cast<uint16_t>(off + i);
            payload.push_back(static_cast<uint8_t>(index >> 8));
            payload.push_back(static_cast<uint8_t>(index & 0xFF));
            payload.push_back(pixels[off + i]);
        }
        packets.push_back(buildPacket(CMD_DA, payload));
    }
    return packets;
}

size_t pixelsPerPacket(size_t maxWrite) {
    if (maxWrite < 5) return 0;
    size_t n = (maxWrite - 5) / 3;
    if (n > MAX_PIXELS_PER_PACKET) n = MAX_PIXELS_PER_PACKET;
    return n;
}

uint8_t rgbToPixelByte(uint8_t r, uint8_t g, uint8_t b) {
    // Le protocole DIY ne porte que la teinte par pixel (0-180 = 0-360°/2),
    // plus deux valeurs spéciales : 0xFE éteint, 0xFF blanc.
    const int maxV = (r > g ? r : g) > b ? (r > g ? r : g) : b;
    const int minV = (r < g ? r : g) < b ? (r < g ? r : g) : b;
    const int delta = maxV - minV;

    if (maxV < 8) return PIXEL_OFF;   // quasi noir
    if (delta < 8) return PIXEL_WHITE; // gris / très peu saturé

    int hue = 0;
    if (maxV == r)      hue = 60 * ((g - b) / delta);
    else if (maxV == g) hue = 60 * ((b - r) / delta) + 120;
    else                hue = 60 * ((r - g) / delta) + 240;
    if (hue < 0) hue += 360;

    int half = (hue + 1) / 2; // arrondi : 359° -> 180
    if (half > PIXEL_MAX_HUE) half = PIXEL_MAX_HUE;
    return static_cast<uint8_t>(half);
}

bool parseNotify(const uint8_t* data, size_t len, FairyStatus& out) {
    out = FairyStatus{};
    if (len < 4 || data[0] != 0xAA) return false;

    out.checksumOk = (checksum(data, len - 1) == data[len - 1]);

    const uint8_t type  = data[1];
    const uint8_t plen  = data[2];

    // Acquittement : AA <cmd> 00 <checksum> (observed: aa0200ac, aa0300ad)
    if (plen == 0) {
        out.isAck  = true;
        out.ackCmd = type;
        out.valid  = true;
        return true;
    }

    // Paquet d'état : AA 01 <len> …
    // index 6 = power (01/00), index 7 = mode (01 couleur, 02 preset).
    if (type == 0x01 && len >= 8) {
        out.power = (data[6] != 0);
        out.mode  = data[7];
        out.valid = true;

        if (out.mode == 1 && len >= 14) {
            // couleur : H (2 o, 0-359), S (2 o, 0-1000), B (2 o, 0-1000)
            out.hue = static_cast<uint16_t>((data[8] << 8) | data[9]);
            out.sat = static_cast<uint16_t>((data[10] << 8) | data[11]);
            out.bri = static_cast<uint16_t>((data[12] << 8) | data[13]);
        } else if (out.mode == 2 && len >= 11) {
            // preset : n° (1 o), luminosité (2 o, 0-1000)
            out.preset    = data[8];
            out.presetBri = static_cast<uint16_t>((data[9] << 8) | data[10]);
        }
        return true;
    }

    return false;
}

std::string toHex(const uint8_t* data, size_t len) {
    static const char* digits = "0123456789abcdef";
    std::string s;
    s.reserve(len * 2);
    for (size_t i = 0; i < len; i++) {
        s.push_back(digits[data[i] >> 4]);
        s.push_back(digits[data[i] & 0x0F]);
    }
    return s;
}

} // namespace fairy