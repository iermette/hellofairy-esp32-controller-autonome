// Tests unitaires du protocole Hello Fairy (encodeurs + décodeurs), sans matériel.
// Lancement : pio test -e native
#include <unity.h>
#include <string>
#include <vector>

#include "fairy_protocol.h"

using namespace fairy;
using Bytes = std::vector<uint8_t>;

void setUp(void) {}
void tearDown(void) {}

// --- utilitaires de test ---

// Construit une trame de référence aa <type> <plen> <payload> <checksum>
// de façon indépendante des encodeurs, pour vérifier cadrage ET payload.
static Bytes refFrame(uint8_t type, const Bytes& payload) {
    Bytes f;
    f.push_back(0xAA);
    f.push_back(type);
    f.push_back((uint8_t)payload.size());
    f.insert(f.end(), payload.begin(), payload.end());
    f.push_back(checksum(f.data(), f.size()));
    return f;
}

static void assertHex(const Bytes& got, const char* expectedHex) {
    Bytes expected;
    TEST_ASSERT_TRUE_MESSAGE(fromHex(expectedHex, expected), "hexa du test invalide");
    TEST_ASSERT_EQUAL_HEX8_ARRAY(expected.data(), got.data(), expected.size());
}

// --- encodeurs : trames de référence connues ---

static void test_checksum(void) {
    TEST_ASSERT_EQUAL_HEX8(0xAE, checksum((const uint8_t*)"\xaa\x02\x01\x01", 4));
    TEST_ASSERT_EQUAL_HEX8(0xFF, checksum((const uint8_t*)"\xff", 1));
}

static void test_checksum_overflow(void) {
    // 0xff + 0x01 = 256 -> 0
    TEST_ASSERT_EQUAL_HEX8(0x00, checksum((const uint8_t*)"\xff\x01", 2));
}

static void test_build_power(void) {
    assertHex(buildPower(true), "aa020101ae");
    assertHex(buildPower(false), "aa020100ad");
}

static void test_build_color(void) {
    // aa 03 07 01 <H 120> <S 500> <B 1000>
    assertHex(buildColor(120, 500, 1000), "aa030701007801f403e80d");
}

static void test_build_color_clamps(void) {
    // H borné à 359, S/B bornés à 1000
    Bytes clamped = buildColor(400, 5000, 5000);
    Bytes reference = buildColor(359, 1000, 1000);
    TEST_ASSERT_EQUAL_HEX8_ARRAY(reference.data(), clamped.data(), clamped.size());
}

static void test_build_preset(void) {
    // aa 03 04 02 <scene 17> <B 1000>
    assertHex(buildPreset(17, 1000), "aa0304021103e8af");
}

static void test_build_preset_clamps(void) {
    Bytes zero = buildPreset(0, 1000);
    Bytes one = buildPreset(1, 1000);
    TEST_ASSERT_EQUAL_HEX8_ARRAY(one.data(), zero.data(), one.size());
    Bytes big = buildPreset(200, 1000);
    Bytes max = buildPreset(MAX_PRESET, 1000);
    TEST_ASSERT_EQUAL_HEX8_ARRAY(max.data(), big.data(), max.size());
}

static void test_build_speed(void) {
    assertHex(buildSpeed(50), "aa0c0132e9");
}

static void test_build_status_and_info_requests(void) {
    assertHex(buildStatusRequest(), "aa0100ab");
    assertHex(buildDeviceInfoRequestLegacy(), "aa0000aa");
    assertHex(buildDeviceInfoRequestCaptured(), "aa0000bb");
}

static void test_build_d0(void) {
    // aa d0 04 <motion 0> <brightness 100> <speed 50> <action commit=4>
    assertHex(buildD0(0, 100, 50, D0_COMMIT), "aad0040064320418");
    // affichage avant -> motion 4, action show=1
    assertHex(buildD0(4, 100, 50, D0_SHOW), "aad0040464320119");
}

static void test_build_pixel_packets(void) {
    Bytes pixels = {0, 1, 254};  // couleurs : teinte 0, teinte 1, OFF
    auto packets = buildPixelPackets(pixels, 2);
    TEST_ASSERT_EQUAL_UINT(2, packets.size());
    Bytes ref0 = refFrame(CMD_DIY_PIXELS, {DIY_SLOT, 0x00, 0x00, 0x00, 0x00, 0x01, 0x01});
    Bytes ref1 = refFrame(CMD_DIY_PIXELS, {DIY_SLOT, 0x00, 0x02, 0xFE});
    TEST_ASSERT_EQUAL_HEX8_ARRAY(ref0.data(), packets[0].data(), packets[0].size());
    TEST_ASSERT_EQUAL_HEX8_ARRAY(ref1.data(), packets[1].data(), packets[1].size());
}

static void test_build_pixel_packets_odd_tail(void) {
    Bytes pixels(5, 30);
    auto packets = buildPixelPackets(pixels, 2);
    TEST_ASSERT_EQUAL_UINT(3, packets.size());
    // dernier paquet : 1 pixel -> aa da 04 <slot> <idx 2B> <couleur> <cksum> = 8 octets
    TEST_ASSERT_EQUAL_UINT(1 + 1 + 1 + 4 + 1, packets[2].size());
    TEST_ASSERT_EQUAL_HEX8(DIY_SLOT, packets[2][3]);
}

static void test_pixels_per_packet(void) {
    TEST_ASSERT_EQUAL_UINT(79, pixelsPerPacket(247));
    TEST_ASSERT_EQUAL_UINT(79, pixelsPerPacket(244));
    TEST_ASSERT_EQUAL_UINT(21, pixelsPerPacket(68));
    TEST_ASSERT_EQUAL_UINT(1, pixelsPerPacket(5));
    TEST_ASSERT_EQUAL_UINT(1, pixelsPerPacket(0));
}

static void test_build_upload_sequence(void) {
    Bytes pixels(100, 60);
    auto steps = buildUploadSequence(pixels, 4, 50, 100, 79);
    TEST_ASSERT_EQUAL_UINT(6, steps.size());
    TEST_ASSERT_EQUAL_STRING("effacer", steps[0].label.c_str());
    assertHex(steps[0].packet, toHex(buildD0(0, 100, 50, D0_CLEAR)).c_str());
    TEST_ASSERT_EQUAL_UINT(DELAY_CLEAR_MS, steps[0].delayMs);
    assertHex(steps[1].packet, toHex(buildD0(0, 100, 50, D0_BEGIN)).c_str());
    TEST_ASSERT_EQUAL_UINT(DELAY_BEGIN_MS, steps[1].delayMs);
    TEST_ASSERT_EQUAL_STRING("pixels 1/2", steps[2].label.c_str());
    TEST_ASSERT_EQUAL_UINT(DELAY_PIXEL_PACKET_MS, steps[2].delayMs);
    TEST_ASSERT_EQUAL_STRING("pixels 2/2", steps[3].label.c_str());
    TEST_ASSERT_EQUAL_UINT(DELAY_SETTLE_MS, steps[3].delayMs);
    assertHex(steps[4].packet, toHex(buildD0(0, 100, 50, D0_COMMIT)).c_str());
    assertHex(steps[5].packet, toHex(buildD0(4, 100, 50, D0_SHOW)).c_str());
    TEST_ASSERT_EQUAL_UINT(DELAY_SHOW_MS, steps[5].delayMs);
}

static void test_build_upload_sequence_empty(void) {
    auto steps = buildUploadSequence({}, 4, 50, 100, 79);
    TEST_ASSERT_EQUAL_UINT(0, steps.size());
}

// --- animation native (D0/D7/DA/DC, séquence capturée de animation_protocol.py) ---

// Vérifie qu'une trame DA porte le bon slot : cadrage aa da <plen> <slot> … <checksum>.
static void assertDaSlot(const Bytes& packet, uint8_t slot, size_t plen) {
    TEST_ASSERT_EQUAL_HEX8(0xAA, packet[0]);
    TEST_ASSERT_EQUAL_HEX8(0xDA, packet[1]);
    TEST_ASSERT_EQUAL_HEX8((uint8_t)plen, packet[2]);
    TEST_ASSERT_EQUAL_HEX8(slot, packet[3]);
    // Le checksum porte sur tous les octets SAUF lui-même.
    TEST_ASSERT_EQUAL_HEX8(checksum(packet.data(), packet.size() - 1), packet.back());
}

static void test_build_animation_sequence_two_frames(void) {
    // 2 images : pas de trame « nombre d'images », mais une trame « upload config »
    // capturée de l'app officielle (D0 action 00) après l'ouverture du slot 1.
    Bytes f1(100, 60), f2(100, 0xFF);
    auto steps = buildAnimationSequence({f1, f2}, 79);
    TEST_ASSERT_EQUAL_UINT(12, steps.size());

    // 0 : initialisation — octets capturés aad0040564640752 (motion 5, 100, 100, action 07).
    TEST_ASSERT_EQUAL_STRING("initialisation animation", steps[0].label.c_str());
    assertHex(steps[0].packet, "aad0040564640752");
    TEST_ASSERT_EQUAL_UINT(DELAY_ANIM_INIT_MS, steps[0].delayMs);

    // 1 : ouverture slot 1, puis upload config (capturé aad004056464004b, action 00).
    TEST_ASSERT_EQUAL_STRING("slot 1 ouverture", steps[1].label.c_str());
    assertHex(steps[1].packet, toHex(refFrame(CMD_DIY_SLOT, {1, 0})).c_str());
    TEST_ASSERT_EQUAL_UINT(DELAY_SLOT_MS, steps[1].delayMs);
    TEST_ASSERT_EQUAL_STRING("upload config", steps[2].label.c_str());
    assertHex(steps[2].packet, "aad004056464004b");
    TEST_ASSERT_EQUAL_UINT(DELAY_BEGIN_MS, steps[2].delayMs);

    // 3-4 : pixels du slot 1 (100 px en 2 paquets de 79), slot 1 dans chaque trame DA.
    assertDaSlot(steps[3].packet, 1, 1 + 79 * 3);
    assertDaSlot(steps[4].packet, 1, 1 + 21 * 3);
    TEST_ASSERT_EQUAL_UINT(DELAY_PIXEL_PACKET_MS, steps[3].delayMs);
    TEST_ASSERT_EQUAL_UINT(DELAY_PIXEL_PACKET_MS, steps[4].delayMs);

    // 5 : fermeture slot 1.
    TEST_ASSERT_EQUAL_STRING("slot 1 fermeture", steps[5].label.c_str());
    assertHex(steps[5].packet, toHex(refFrame(CMD_DIY_SLOT, {1, 2})).c_str());

    // 6-9 : slot 2, sans upload config (capturé uniquement pour 2 images, slot 1).
    assertHex(steps[6].packet, toHex(refFrame(CMD_DIY_SLOT, {2, 0})).c_str());
    assertDaSlot(steps[7].packet, 2, 1 + 79 * 3);
    assertDaSlot(steps[8].packet, 2, 1 + 21 * 3);
    assertHex(steps[9].packet, toHex(refFrame(CMD_DIY_SLOT, {2, 2})).c_str());

    // 10-11 : lecture (capturé aad004056464024d, action 02) puis clôture DC 00
    // (capturé aadc010087).
    TEST_ASSERT_EQUAL_STRING("lecture", steps[10].label.c_str());
    assertHex(steps[10].packet, "aad004056464024d");
    TEST_ASSERT_EQUAL_UINT(DELAY_ANIM_PLAY_MS, steps[10].delayMs);
    TEST_ASSERT_EQUAL_STRING("clôture", steps[11].label.c_str());
    assertHex(steps[11].packet, "aadc010087");
    TEST_ASSERT_EQUAL_UINT(DELAY_ANIM_CLOSE_MS, steps[11].delayMs);
}

static void test_build_animation_sequence_three_frames(void) {
    // 3 images de 400 pixels (taille réelle de la guirlande) : 6 paquets DA par slot
    // (5×79 + 1×5), trame « nombre d'images » en tête, pas d'« upload config ».
    Bytes f1(400), f2(400), f3(400);
    for (size_t i = 0; i < 400; i++) {
        f1[i] = (uint8_t)(i % 181);
        f2[i] = 0xFF;
        f3[i] = (uint8_t)(180 - (i % 181));
    }
    auto steps = buildAnimationSequence({f1, f2, f3}, 79);
    // 1 count + 1 init + 3 slots × (1 ouverture + 6 pixels + 1 fermeture) + lecture + clôture
    TEST_ASSERT_EQUAL_UINT(28, steps.size());

    // 0 : nombre d'images — D0 [5, 100, 100, 3].
    TEST_ASSERT_EQUAL_STRING("nombre d'images (3)", steps[0].label.c_str());
    assertHex(steps[0].packet, toHex(refFrame(CMD_DIY_MODE, {5, 100, 100, 3})).c_str());
    TEST_ASSERT_EQUAL_UINT(DELAY_ANIM_COUNT_MS, steps[0].delayMs);

    // 1 : initialisation (mêmes octets capturés que pour 2 images).
    assertHex(steps[1].packet, "aad0040564640752");

    // Aucun « upload config » quand il y a plus de 2 images.
    for (size_t i = 0; i < steps.size(); i++) {
        TEST_ASSERT_TRUE_MESSAGE(steps[i].label != "upload config", "upload config indésirable à 3 images");
    }

    // Slots : ouverture D7 <n> 0, 6 paquets DA au slot <n>, fermeture D7 <n> 2.
    size_t idx = 2;
    for (uint8_t slot = 1; slot <= 3; slot++) {
        assertHex(steps[idx].packet, toHex(refFrame(CMD_DIY_SLOT, {slot, 0})).c_str());
        idx++;
        for (size_t p = 0; p < 6; p++) {
            size_t plen = (p < 5) ? (1 + 79 * 3) : (1 + 5 * 3);
            assertDaSlot(steps[idx].packet, slot, plen);
            TEST_ASSERT_EQUAL_UINT(DELAY_PIXEL_PACKET_MS, steps[idx].delayMs);
            idx++;
        }
        assertHex(steps[idx].packet, toHex(refFrame(CMD_DIY_SLOT, {slot, 2})).c_str());
        TEST_ASSERT_EQUAL_UINT(DELAY_SLOT_MS, steps[idx].delayMs);
        idx++;
    }
    TEST_ASSERT_EQUAL_UINT(26, idx);

    // Lecture + clôture.
    assertHex(steps[26].packet, "aad004056464024d");
    assertHex(steps[27].packet, "aadc010087");
}

static void test_build_animation_sequence_invalid(void) {
    Bytes f1(100, 60);
    // 1 image ou 9 images : hors bornes 2..8.
    TEST_ASSERT_EQUAL_UINT(0, buildAnimationSequence({f1}, 79).size());
    TEST_ASSERT_EQUAL_UINT(0, buildAnimationSequence({f1, f1, f1, f1, f1, f1, f1, f1, f1}, 79).size());
    // Tailles inégales entre images.
    Bytes f2(101, 60);
    TEST_ASSERT_EQUAL_UINT(0, buildAnimationSequence({f1, f2}, 79).size());
    // Image vide.
    TEST_ASSERT_EQUAL_UINT(0, buildAnimationSequence({{}, {}}, 79).size());
    // 8 images : dans les bornes, séquence complète.
    TEST_ASSERT_TRUE(buildAnimationSequence({f1, f1, f1, f1, f1, f1, f1, f1}, 79).size() > 0);
}

// Tempo paramétré : les trames D0 portent le speed demandé au lieu de la
// valeur capturée (100) ; motion et actions inchangées.
static void test_build_animation_sequence_tempo(void) {
    Bytes f1(400), f2(400), f3(400);
    auto steps = buildAnimationSequence({f1, f2, f3}, 79, 30);
    TEST_ASSERT_EQUAL_UINT(28, steps.size());
    // Nombre d'images (action 03), initialisation (action 07), lecture (action 02) :
    // D0 [5, 100, 30, action].
    assertHex(steps[0].packet, toHex(refFrame(CMD_DIY_MODE, {5, 100, 30, 3})).c_str());
    assertHex(steps[1].packet, toHex(refFrame(CMD_DIY_MODE, {5, 100, 30, 7})).c_str());
    assertHex(steps[26].packet, toHex(refFrame(CMD_DIY_MODE, {5, 100, 30, 2})).c_str());
    // Le défaut reste 100 (valeur capturée) — couvert par le test deux images
    // qui vérifie les octets capturés exacts.
}

static void test_render_pattern(void) {
    Bytes unit = {0, 60, 120};
    Bytes repeat = renderPattern(unit, 7, false);
    Bytes expected = {0, 60, 120, 0, 60, 120, 0};
    TEST_ASSERT_EQUAL_HEX8_ARRAY(expected.data(), repeat.data(), repeat.size());

    Bytes stretch = renderPattern(unit, 6, true);
    // 6 LEDs : i*3/6 -> 0,0,1,1,2,2
    Bytes expectedStretch = {0, 0, 60, 60, 120, 120};
    TEST_ASSERT_EQUAL_HEX8_ARRAY(expectedStretch.data(), stretch.data(), stretch.size());

    TEST_ASSERT_EQUAL_UINT(0, renderPattern(unit, 0, false).size());
    TEST_ASSERT_EQUAL_UINT(0, renderPattern({}, 7, false).size());
    TEST_ASSERT_EQUAL_UINT(0, renderPattern(unit, MAX_STRING_LEDS + 1, false).size());
}

// --- décodeurs : notify ---

static Bytes statusColorFrame() {
    // aa 01 0b <cd=5 3B BE> <power 1> <mode 1> <H 120> <S 500> <B 1000>
    return refFrame(CMD_STATUS_REQ,
                    {0x00, 0x00, 0x05, 0x01, MODE_COLOR, 0x00, 0x78, 0x01, 0xF4, 0x03, 0xE8});
}

static void test_parse_color_status(void) {
    auto frame = statusColorFrame();
    FairyStatus st;
    TEST_ASSERT_TRUE(parseNotify(frame.data(), frame.size(), st));
    TEST_ASSERT_TRUE(st.valid);
    TEST_ASSERT_TRUE(st.checksumOk);
    TEST_ASSERT_FALSE(st.isAck);
    TEST_ASSERT_TRUE(st.power);
    TEST_ASSERT_EQUAL_UINT(5, st.countdownSeconds);
    TEST_ASSERT_EQUAL_UINT(MODE_COLOR, st.mode);
    TEST_ASSERT_EQUAL_UINT(120, st.hue);
    TEST_ASSERT_EQUAL_UINT(500, st.sat);
    TEST_ASSERT_EQUAL_UINT(1000, st.bri);
}

static void test_parse_preset_status(void) {
    auto frame = refFrame(CMD_STATUS_REQ,
                          {0x00, 0x00, 0x00, 0x01, MODE_PRESET, 17, 0x03, 0xE8});
    FairyStatus st;
    TEST_ASSERT_TRUE(parseNotify(frame.data(), frame.size(), st));
    TEST_ASSERT_TRUE(st.valid);
    TEST_ASSERT_TRUE(st.power);
    TEST_ASSERT_EQUAL_UINT(MODE_PRESET, st.mode);
    TEST_ASSERT_EQUAL_UINT(17, st.preset);
    TEST_ASSERT_EQUAL_UINT(1000, st.presetBri);
}

static void test_parse_acks(void) {
    FairyStatus st;
    TEST_ASSERT_TRUE(parseNotify((const uint8_t*)"\xaa\x02\x00\xac", 4, st));
    TEST_ASSERT_TRUE(st.isAck);
    TEST_ASSERT_EQUAL_UINT(CMD_POWER, st.ackCmd);
    TEST_ASSERT_TRUE(parseNotify((const uint8_t*)"\xaa\x03\x00\xad", 4, st));
    TEST_ASSERT_TRUE(st.isAck);
    TEST_ASSERT_EQUAL_UINT(CMD_COLOR, st.ackCmd);
}

static void test_parse_rejects(void) {
    FairyStatus st;
    // somme de contrôle incorrecte
    Bytes bad = statusColorFrame();
    bad[bad.size() - 1] ^= 0xFF;
    TEST_ASSERT_FALSE(parseNotify(bad.data(), bad.size(), st));
    // plénitude incohérente avec la longueur
    Bytes mismatch = statusColorFrame();
    mismatch[2] = 0x0A;
    TEST_ASSERT_FALSE(parseNotify(mismatch.data(), mismatch.size(), st));
    // trop court
    TEST_ASSERT_FALSE(parseNotify((const uint8_t*)"\xaa\x01\x00", 3, st));
    // mauvaise signature
    TEST_ASSERT_FALSE(parseNotify((const uint8_t*)"\xbb\x01\x00\x00", 4, st));
    // power hors {0,1}
    Bytes badPower = refFrame(CMD_STATUS_REQ, {0, 0, 0, 0x02, MODE_COLOR, 0, 0x78, 0, 0xF4, 0x03, 0xE8});
    TEST_ASSERT_FALSE(parseNotify(badPower.data(), badPower.size(), st));
}

// --- décodeurs : device info ---

static Bytes deviceInfoFrame(const char* model = "M4", uint16_t leds = 50,
                             uint8_t rows = 1, uint8_t diy = 1) {
    Bytes payload;
    const char* fw = "3.0.2";
    payload.insert(payload.end(), fw, fw + 5);
    size_t mlen = std::string(model).size();
    Bytes modelBytes(model, model + mlen);
    modelBytes.resize(15, 0);
    payload.insert(payload.end(), modelBytes.begin(), modelBytes.end());
    payload.push_back((uint8_t)(leds >> 8));
    payload.push_back((uint8_t)(leds & 0xFF));
    payload.push_back(1);       // columns
    payload.push_back(0);       // reserved
    payload.push_back(rows);    // rows
    payload.push_back(0);       // reserved
    payload.push_back(diy);     // diy_type
    return refFrame(CMD_INFO_REQ, payload);
}

static void test_parse_device_info(void) {
    auto frame = deviceInfoFrame("M4", 50, 1, 1);
    DeviceInfo info;
    TEST_ASSERT_TRUE(parseDeviceInfo(frame.data(), frame.size(), info));
    TEST_ASSERT_TRUE(info.valid);
    TEST_ASSERT_EQUAL_STRING("3.0.2", info.firmware.c_str());
    TEST_ASSERT_EQUAL_STRING("M4", info.model.c_str());
    TEST_ASSERT_EQUAL_UINT(50, info.ledCount);
    TEST_ASSERT_EQUAL_UINT(1, info.rows);
    TEST_ASSERT_EQUAL_UINT(1, info.diyType);
    TEST_ASSERT_TRUE(isStringProfile(info));
}

static void test_parse_device_info_curtain(void) {
    // diy_type 3 (rideau), rows 20 -> pas un profil guirlande
    auto frame = deviceInfoFrame("SL20", 400, 20, 3);
    DeviceInfo info;
    TEST_ASSERT_TRUE(parseDeviceInfo(frame.data(), frame.size(), info));
    TEST_ASSERT_FALSE(isStringProfile(info));
}

static void test_parse_device_info_rejects(void) {
    DeviceInfo info;
    TEST_ASSERT_FALSE(parseDeviceInfo((const uint8_t*)"\x00\x00\x00\x00", 4, info));
    Bytes bad = deviceInfoFrame();
    bad[bad.size() - 1] ^= 0xFF;
    TEST_ASSERT_FALSE(parseDeviceInfo(bad.data(), bad.size(), info));
    // firmware non-ASCII
    Bytes noisy = deviceInfoFrame();
    noisy[3] = 0x80;
    TEST_ASSERT_FALSE(parseDeviceInfo(noisy.data(), noisy.size(), info));
}

// --- couleur RGB -> pixel ---

static void test_rgb_to_pixel_byte(void) {
    TEST_ASSERT_EQUAL_HEX8(PIXEL_OFF, rgbToPixelByte(0, 0, 0));
    TEST_ASSERT_EQUAL_HEX8(PIXEL_OFF, rgbToPixelByte(10, 10, 10));   // v <= 0.05
    TEST_ASSERT_EQUAL_HEX8(PIXEL_WHITE, rgbToPixelByte(255, 255, 255));
    TEST_ASSERT_EQUAL_HEX8(PIXEL_WHITE, rgbToPixelByte(128, 128, 128));
    TEST_ASSERT_EQUAL_HEX8(PIXEL_WHITE, rgbToPixelByte(230, 228, 225));  // s <= 0.10
    TEST_ASSERT_EQUAL_UINT8(0, rgbToPixelByte(255, 0, 0));      // rouge -> 0
    TEST_ASSERT_EQUAL_UINT8(60, rgbToPixelByte(0, 255, 0));     // vert -> 120/2
    TEST_ASSERT_EQUAL_UINT8(120, rgbToPixelByte(0, 0, 255));    // bleu -> 240/2
    TEST_ASSERT_EQUAL_UINT8(30, rgbToPixelByte(255, 255, 0));   // jaune -> 60/2
    TEST_ASSERT_EQUAL_UINT8(15, rgbToPixelByte(255, 128, 0));   // orange
    TEST_ASSERT_EQUAL_UINT8(135, rgbToPixelByte(128, 0, 255));  // violet ~270°/2
}

// --- hex utilitaire ---

static void test_hex_roundtrip(void) {
    Bytes in = {0x00, 0x0F, 0xA0, 0xFF};
    std::string hex = toHex(in);
    TEST_ASSERT_EQUAL_STRING("000fa0ff", hex.c_str());
    Bytes out;
    TEST_ASSERT_TRUE(fromHex(hex, out));
    TEST_ASSERT_EQUAL_HEX8_ARRAY(in.data(), out.data(), in.size());
    // entrées invalides
    TEST_ASSERT_FALSE(fromHex("abc", out));
    TEST_ASSERT_FALSE(fromHex("zz", out));
    TEST_ASSERT_EQUAL_UINT(0, out.size());
    // variante avec longueur : lit exactement len caractères même si le
    // tampon continue (pièce non terminée par NUL, comme rendues par le
    // découpage en pièces).
    const char* tampon = "aabbcc,ffeedd";
    const Bytes attendus = {0xAA, 0xBB, 0xCC};
    Bytes pieces;
    TEST_ASSERT_TRUE(fromHex(tampon, 6, pieces));
    TEST_ASSERT_EQUAL_HEX8_ARRAY(attendus.data(), pieces.data(), attendus.size());
    TEST_ASSERT_FALSE(fromHex(tampon, 7, pieces));  // longueur impaire
    TEST_ASSERT_FALSE(fromHex("aabbzdd", 6, pieces));  // caractère invalide
    TEST_ASSERT_EQUAL_UINT(0, pieces.size());
}

int main(void) {
    UNITY_BEGIN();
    RUN_TEST(test_checksum);
    RUN_TEST(test_checksum_overflow);
    RUN_TEST(test_build_power);
    RUN_TEST(test_build_color);
    RUN_TEST(test_build_color_clamps);
    RUN_TEST(test_build_preset);
    RUN_TEST(test_build_preset_clamps);
    RUN_TEST(test_build_speed);
    RUN_TEST(test_build_status_and_info_requests);
    RUN_TEST(test_build_d0);
    RUN_TEST(test_build_pixel_packets);
    RUN_TEST(test_build_pixel_packets_odd_tail);
    RUN_TEST(test_pixels_per_packet);
    RUN_TEST(test_build_upload_sequence);
    RUN_TEST(test_build_upload_sequence_empty);
    RUN_TEST(test_build_animation_sequence_two_frames);
    RUN_TEST(test_build_animation_sequence_three_frames);
    RUN_TEST(test_build_animation_sequence_invalid);
    RUN_TEST(test_build_animation_sequence_tempo);
    RUN_TEST(test_render_pattern);
    RUN_TEST(test_parse_color_status);
    RUN_TEST(test_parse_preset_status);
    RUN_TEST(test_parse_acks);
    RUN_TEST(test_parse_rejects);
    RUN_TEST(test_parse_device_info);
    RUN_TEST(test_parse_device_info_curtain);
    RUN_TEST(test_parse_device_info_rejects);
    RUN_TEST(test_rgb_to_pixel_byte);
    RUN_TEST(test_hex_roundtrip);
    return UNITY_END();
}