#include "fairy_protocol.h"

#include <cmath>
#include <cstdio>

namespace fairy {

// --- UUID BLE (const.py de l'intégration de référence) ---
const char* SERVICE_UUID = "49535343-fe7d-4ae5-8fa9-9fafd205e455";
const char* CHAR_WRITE_UUID = "49535343-8841-43f4-a8d4-ecbe34729bb3";
const char* CHAR_NOTIFY_UUID = "49535343-1e4d-4bd9-ba61-23c647249616";

uint8_t checksum(const uint8_t* data, size_t len) {
    uint32_t sum = 0;
    for (size_t i = 0; i < len; i++) sum += data[i];
    return (uint8_t)(sum & 0xFF);
}

static bool checksumOk(const uint8_t* data, size_t len) {
    // len >= 4 : au minimum aa <cmd> <plen> <checksum>
    return len >= 4 && checksum(data, len - 1) == data[len - 1];
}

std::vector<uint8_t> buildPacket(uint8_t type, const std::vector<uint8_t>& payload) {
    if (payload.size() > 255) return {};
    std::vector<uint8_t> out;
    out.reserve(payload.size() + 4);
    out.push_back(0xAA);
    out.push_back(type);
    out.push_back((uint8_t)payload.size());
    out.insert(out.end(), payload.begin(), payload.end());
    out.push_back(checksum(out.data(), out.size()));
    return out;
}

std::vector<uint8_t> buildPower(bool on) {
    return buildPacket(CMD_POWER, {(uint8_t)(on ? 1 : 0)});
}

std::vector<uint8_t> buildColor(uint16_t hue, uint16_t sat, uint16_t bri) {
    if (hue > 359) hue = 359;
    if (sat > 1000) sat = 1000;
    if (bri > 1000) bri = 1000;
    std::vector<uint8_t> payload;
    payload.push_back(MODE_COLOR);
    payload.push_back((uint8_t)(hue >> 8));
    payload.push_back((uint8_t)(hue & 0xFF));
    payload.push_back((uint8_t)(sat >> 8));
    payload.push_back((uint8_t)(sat & 0xFF));
    payload.push_back((uint8_t)(bri >> 8));
    payload.push_back((uint8_t)(bri & 0xFF));
    return buildPacket(CMD_COLOR, payload);
}

std::vector<uint8_t> buildPreset(uint8_t preset, uint16_t brightness) {
    if (preset < 1) preset = 1;
    if (preset > MAX_PRESET) preset = MAX_PRESET;
    if (brightness > 1000) brightness = 1000;
    std::vector<uint8_t> payload;
    payload.push_back(MODE_PRESET);
    payload.push_back(preset);
    payload.push_back((uint8_t)(brightness >> 8));
    payload.push_back((uint8_t)(brightness & 0xFF));
    return buildPacket(CMD_COLOR, payload);
}

std::vector<uint8_t> buildSpeed(uint8_t speed) {
    if (speed > 100) speed = 100;
    return buildPacket(CMD_SPEED, {speed});
}

std::vector<uint8_t> buildStatusRequest() {
    return buildPacket(CMD_STATUS_REQ, {});
}

std::vector<uint8_t> buildDeviceInfoRequestLegacy() {
    return buildPacket(CMD_INFO_REQ, {});
}

std::vector<uint8_t> buildDeviceInfoRequestCaptured() {
    // Variante capturée sur le profil rideau BSL78A (trailleuse fixe 0xBB).
    // Inutile pour les guirlandes (legacy) : garder uniquement à des fins de diagnostic.
    return {0xAA, 0x00, 0x00, 0xBB};
}

std::vector<uint8_t> buildD0(uint8_t motion, uint8_t brightness, uint8_t speed, uint8_t action) {
    if (motion > 10) motion = 10;
    if (brightness > 100) brightness = 100;
    if (speed > 100) speed = 100;
    return buildPacket(CMD_DIY_MODE, {motion, brightness, speed, action});
}

static bool validPixel(uint8_t v) {
    return v <= PIXEL_MAX_HUE || v == PIXEL_OFF || v == PIXEL_WHITE;
}

std::vector<std::vector<uint8_t>> buildPixelPackets(const std::vector<uint8_t>& pixels,
                                                    size_t perPacket, uint8_t slot) {
    std::vector<std::vector<uint8_t>> packets;
    if (pixels.empty()) return packets;
    if (perPacket < 1) perPacket = 1;
    if (perPacket > MAX_PIXELS_PER_PACKET) perPacket = MAX_PIXELS_PER_PACKET;
    for (size_t start = 0; start < pixels.size(); start += perPacket) {
        size_t end = start + perPacket;
        if (end > pixels.size()) end = pixels.size();
        std::vector<uint8_t> payload;
        payload.reserve(1 + (end - start) * 3);
        payload.push_back(slot);
        for (size_t i = start; i < end; i++) {
            payload.push_back((uint8_t)((i >> 8) & 0xFF));
            payload.push_back((uint8_t)(i & 0xFF));
            payload.push_back(validPixel(pixels[i]) ? pixels[i] : PIXEL_OFF);
        }
        packets.push_back(buildPacket(CMD_DIY_PIXELS, payload));
    }
    return packets;
}

size_t pixelsPerPacket(size_t maxWrite) {
    // 5 octets de cadrage (aa <cmd> <plen> <slot> <checksum>) + 3 par pixel.
    // Miroir exact de pixels_per_packet() : jamais moins de 1, jamais plus de 79.
    size_t n = (maxWrite <= 5) ? 0 : (maxWrite - 5) / 3;
    if (n > MAX_PIXELS_PER_PACKET) n = MAX_PIXELS_PER_PACKET;
    if (n < 1) n = 1;
    return n;
}

std::vector<UploadStep> buildUploadSequence(const std::vector<uint8_t>& pixels,
                                            uint8_t motion, uint8_t speed, uint8_t brightness,
                                            size_t perPacket) {
    std::vector<UploadStep> steps;
    if (pixels.empty()) return steps;
    if (perPacket < 1) perPacket = 1;
    if (perPacket > MAX_PIXELS_PER_PACKET) perPacket = MAX_PIXELS_PER_PACKET;

    UploadStep clear;
    clear.label = "effacer";
    clear.packet = buildD0(0, brightness, speed, D0_CLEAR);
    clear.delayMs = DELAY_CLEAR_MS;
    steps.push_back(clear);

    UploadStep begin;
    begin.label = "debut";
    begin.packet = buildD0(0, brightness, speed, D0_BEGIN);
    begin.delayMs = DELAY_BEGIN_MS;
    steps.push_back(begin);

    auto packets = buildPixelPackets(pixels, perPacket);
    char label[32];
    for (size_t i = 0; i < packets.size(); i++) {
        UploadStep step;
        std::snprintf(label, sizeof(label), "pixels %u/%u", (unsigned)(i + 1),
                      (unsigned)packets.size());
        step.label = label;
        step.packet = packets[i];
        step.delayMs = (i + 1 < packets.size()) ? DELAY_PIXEL_PACKET_MS : DELAY_SETTLE_MS;
        steps.push_back(step);
    }

    UploadStep commit;
    commit.label = "commit";
    commit.packet = buildD0(0, brightness, speed, D0_COMMIT);
    commit.delayMs = DELAY_COMMIT_MS;
    steps.push_back(commit);

    UploadStep show;
    show.label = "afficher";
    show.packet = buildD0(motion, brightness, speed, D0_SHOW);
    show.delayMs = DELAY_SHOW_MS;
    steps.push_back(show);

    return steps;
}

std::vector<UploadStep> buildAnimationSequence(const std::vector<std::vector<uint8_t>>& frames,
                                               size_t perPacket, uint8_t speedPct) {
    std::vector<UploadStep> steps;
    const size_t count = frames.size();
    if (count < MIN_ANIMATION_FRAMES || count > MAX_ANIMATION_FRAMES) return steps;
    if (frames[0].empty()) return steps;
    for (size_t i = 1; i < count; i++) {
        if (frames[i].size() != frames[0].size()) return steps;  // images de tailles inégales
    }
    if (perPacket < 1) perPacket = 1;
    if (perPacket > MAX_PIXELS_PER_PACKET) perPacket = MAX_PIXELS_PER_PACKET;

    // Paramètres capturés de l'intégration de référence (animation_protocol.py) :
    // mouvement 5, luminosité à 100 pour toutes les trames D0 ; le tempo est
    // paramétré (100 = valeur capturée de l'app officielle).
    const uint8_t motion = 5, bri = 100, speed = speedPct;

    auto add = [&steps](const char* label, const std::vector<uint8_t>& packet, uint32_t delayMs) {
        UploadStep s;
        s.label = label;
        s.packet = packet;
        s.delayMs = delayMs;
        steps.push_back(s);
    };

    char label[48];

    // 3 à 8 images : la trame « nombre d'images » précède l'initialisation.
    // Pour 2 images, l'app officielle envoie directement l'initialisation.
    if (count > MIN_ANIMATION_FRAMES) {
        snprintf(label, sizeof(label), "nombre d'images (%u)", (unsigned)count);
        add(label, buildD0(motion, bri, speed, (uint8_t)count), DELAY_ANIM_COUNT_MS);
    }
    add("initialisation animation", buildD0(motion, bri, speed, D0_ANIM_INIT), DELAY_ANIM_INIT_MS);

    for (size_t slot = 1; slot <= count; slot++) {
        snprintf(label, sizeof(label), "slot %u ouverture", (unsigned)slot);
        add(label, buildPacket(CMD_DIY_SLOT, {(uint8_t)slot, 0}), DELAY_SLOT_MS);

        // Capturé « upload config », uniquement pour une animation de 2 images.
        if (slot == 1 && count == MIN_ANIMATION_FRAMES) {
            add("upload config", buildD0(motion, bri, speed, D0_BEGIN), DELAY_BEGIN_MS);
        }

        auto packets = buildPixelPackets(frames[slot - 1], perPacket, (uint8_t)slot);
        for (size_t i = 0; i < packets.size(); i++) {
            snprintf(label, sizeof(label), "slot %u pixels %u/%u", (unsigned)slot,
                     (unsigned)(i + 1), (unsigned)packets.size());
            add(label, packets[i], DELAY_PIXEL_PACKET_MS);
        }

        snprintf(label, sizeof(label), "slot %u fermeture", (unsigned)slot);
        add(label, buildPacket(CMD_DIY_SLOT, {(uint8_t)slot, 2}), DELAY_SLOT_MS);
    }

    add("lecture", buildD0(motion, bri, speed, D0_PLAY), DELAY_ANIM_PLAY_MS);
    add("clôture", buildPacket(CMD_ANIM_END, {0}), DELAY_ANIM_CLOSE_MS);
    return steps;
}

std::vector<uint8_t> renderPattern(const std::vector<uint8_t>& unit, size_t ledCount, bool stretch) {
    std::vector<uint8_t> out;
    if (unit.empty() || ledCount < 1 || ledCount > MAX_STRING_LEDS) return out;
    out.reserve(ledCount);
    if (stretch) {
        // Échelle une seule couverture du motif, proportions conservées.
        for (size_t i = 0; i < ledCount; i++) {
            size_t src = i * unit.size() / ledCount;
            out.push_back(validPixel(unit[src]) ? unit[src] : PIXEL_OFF);
        }
    } else {
        for (size_t i = 0; i < ledCount; i++) {
            size_t src = i % unit.size();
            out.push_back(validPixel(unit[src]) ? unit[src] : PIXEL_OFF);
        }
    }
    return out;
}

bool parseNotify(const uint8_t* data, size_t len, FairyStatus& out) {
    out = FairyStatus{};
    if (len < 4 || data[0] != 0xAA) return false;
    if (!checksumOk(data, len)) return false;
    out.checksumOk = true;

    // Accusé de réception : aa <cmd> 00 <checksum>, 4 octets, cmd = 0x02 ou 0x03.
    if (len == 4 && data[2] == 0 && (data[1] == CMD_POWER || data[1] == CMD_COLOR)) {
        out.isAck = true;
        out.ackCmd = data[1];
        return true;
    }

    // Trame d'état : aa 01 <plen> <compte à rebours 3B BE> <power> <mode> … <checksum>
    if (data[1] != CMD_STATUS_REQ) return false;
    size_t plen = data[2];
    if (len != 4 + plen) return false;
    if (len < 9) return false;
    const uint8_t* p = data + 3;
    if (p[3] != 0 && p[3] != 1) return false;
    out.countdownSeconds = ((uint32_t)p[0] << 16) | ((uint32_t)p[1] << 8) | p[2];
    out.power = (p[3] != 0);
    out.mode = p[4];
    if (out.mode == MODE_COLOR) {
        if (plen < 11) return false;
        out.hue = ((uint16_t)p[5] << 8) | p[6];
        out.sat = ((uint16_t)p[7] << 8) | p[8];
        out.bri = ((uint16_t)p[9] << 8) | p[10];
    } else if (out.mode == MODE_PRESET) {
        if (plen < 8) return false;
        out.preset = p[5];
        out.presetBri = ((uint16_t)p[6] << 8) | p[7];
    }
    out.valid = true;
    return true;
}

static bool asciiOk(const uint8_t* data, size_t len) {
    for (size_t i = 0; i < len; i++) {
        if (data[i] < 0x20 || data[i] > 0x7E) return false;
    }
    return true;
}

bool parseDeviceInfo(const uint8_t* data, size_t len, DeviceInfo& out) {
    out = DeviceInfo{};
    if (len < 31 || data[0] != 0xAA || data[1] != CMD_INFO_REQ) return false;
    size_t plen = data[2];
    if (len != 4 + plen) return false;
    if (!checksumOk(data, len)) return false;
    const uint8_t* payload = data + 3;
    if (plen < 27) return false;
    if (!asciiOk(payload, 5)) return false;  // firmware

    // Modèle : 15 octets, terminés par 0 (le reste est du remplissage).
    size_t modelLen = 0;
    while (modelLen < 15 && payload[5 + modelLen] != 0) modelLen++;
    if (!asciiOk(payload + 5, modelLen)) return false;

    out.valid = true;
    out.firmware.assign((const char*)payload, 5);
    out.model.assign((const char*)payload + 5, modelLen);
    out.ledCount = ((uint16_t)payload[20] << 8) | payload[21];
    out.columns = payload[22];
    out.rows = payload[24];
    out.diyType = payload[26];
    return true;
}

bool isStringProfile(const DeviceInfo& info) {
    return info.valid && info.diyType == 1 && info.rows <= 1 &&
           info.ledCount >= 1 && info.ledCount <= MAX_STRING_LEDS;
}

uint8_t rgbToPixelByte(uint8_t r, uint8_t g, uint8_t b) {
    // Miroir de rgb_to_pixel_byte() : v <= 0.05 -> OFF, s <= 0.10 -> WHITE,
    // sinon teinte/2 (0..180).
    uint16_t max = r > g ? (r > b ? r : b) : (g > b ? g : b);
    uint16_t min = r < g ? (r < b ? r : b) : (g < b ? g : b);
    double v = max / 255.0;
    if (v <= 0.05) return PIXEL_OFF;
    uint16_t delta = max - min;
    if (delta == 0) return PIXEL_WHITE;  // s = 0 <= 0.10
    double s = (double)delta / max;
    if (s <= 0.10) return PIXEL_WHITE;
    double h;
    if (max == r) {
        h = ((double)(g - b) / delta);
        if (h < 0) h += 6.0;
    } else if (max == g) {
        h = (double)(b - r) / delta + 2.0;
    } else {
        h = (double)(r - g) / delta + 4.0;
    }
    h *= 60.0;  // degrés 0..360
    long byte = std::lround(h / 2.0);
    if (byte < 0) byte = 0;
    if (byte > PIXEL_MAX_HUE) byte = PIXEL_MAX_HUE;
    return (uint8_t)byte;
}

std::string toHex(const std::vector<uint8_t>& bytes) {
    return toHex(bytes.data(), bytes.size());
}

std::string toHex(const uint8_t* data, size_t len) {
    std::string out;
    out.reserve(len * 2);
    char buf[3];
    for (size_t i = 0; i < len; i++) {
        std::snprintf(buf, sizeof(buf), "%02x", data[i]);
        out += buf;
    }
    return out;
}

static int hexVal(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

bool fromHex(const char* hex, size_t len, std::vector<uint8_t>& out) {
    out.clear();
    if (len % 2 != 0) return false;
    out.reserve(len / 2);
    for (size_t i = 0; i < len; i += 2) {
        int hi = hexVal(hex[i]);
        int lo = hexVal(hex[i + 1]);
        if (hi < 0 || lo < 0) {
            out.clear();
            return false;
        }
        out.push_back((uint8_t)((hi << 4) | lo));
    }
    return true;
}

bool fromHex(const std::string& hex, std::vector<uint8_t>& out) {
    return fromHex(hex.c_str(), hex.size(), out);
}

}  // namespace fairy