#pragma once

// =====================================================================
// Protocole Hello Fairy (guirlandes et rideaux BLE, famille ISSC)
//
// Module PUR C++ (aucune dépendance Arduino) : construction et analyse
// des paquets, testable sur PC avec `pio test -e native`.
//
// Format général : AA <type> <longueur payload> <payload…> <checksum>
// checksum = somme de tous les octets du paquet (en-tête compris) mod 256.
//
// Sources : fil Home Assistant « Control Hello Fairy BLE string lights
// with ESPHome » (818595), repo nzrutman/hello_fairy_ble
// (PROTOCOL_STRING.md, string_protocol.py, pixel_protocol.py).
// =====================================================================

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace fairy {

// ---- UUID BLE du module Hello Fairy ----
extern const char* SERVICE_UUID;     // 49535343-fe7d-4ae5-8fa9-9fafd205e455
extern const char* CHAR_WRITE_UUID;  // 49535343-8841-43f4-a8d4-ecbe34729bb3 (écrire)
extern const char* CHAR_NOTIFY_UUID; // 49535343-1e4d-4bd9-ba61-23c647249616 (notify)

// ---- Types de commande ----
constexpr uint8_t CMD_POWER  = 0x02; // allumage / extinction
constexpr uint8_t CMD_COLOR  = 0x03; // couleur HSV ou preset
constexpr uint8_t CMD_D0     = 0xD0; // réglages motif DIY (clear/begin/commit/show)
constexpr uint8_t CMD_DA     = 0xDA; // pixels du motif DIY

// ---- Actions D0 (motif DIY) ----
constexpr uint8_t D0_BEGIN  = 0x00;
constexpr uint8_t D0_SHOW   = 0x01;
constexpr uint8_t D0_CLEAR  = 0x03;
constexpr uint8_t D0_COMMIT = 0x04;

// ---- Codes « motion » pour l'affichage d'un motif (guirlande testée v3.0.2) ----
constexpr uint8_t MOTION_STILL    = 0; // fixe
constexpr uint8_t MOTION_BACKWARD = 3; // défile vers l'arrière (avec bouclage)
constexpr uint8_t MOTION_FORWARD  = 4; // défile vers l'avant (avec bouclage)
constexpr uint8_t MOTION_BLINK    = 5; // clignote
constexpr uint8_t MOTION_BREATHE  = 6; // respire

// ---- Octets pixel DIY ----
constexpr uint8_t PIXEL_OFF     = 0xFE; // éteint/noir
constexpr uint8_t PIXEL_WHITE   = 0xFF; // blanc
constexpr uint8_t PIXEL_MAX_HUE = 180;  // 0-180 = teinte 0-360° divisée par 2

// ---- Limites DIY ----
constexpr uint8_t  DIY_SLOT             = 0x01; // identifiant canvas observé dans l'appli
constexpr size_t   MAX_PIXELS_PER_PACKET = 79;  // valeur GATT 242 octets comme l'appli officielle
constexpr size_t   MIN_PIXELS_PER_PACKET = 20;  // en dessous, format non vérifié sur guirlande
constexpr size_t   MAX_STRING_LEDS       = 1024;

// ---- Délais d'upload (ms), calqués sur l'upload matériellement testé ----
constexpr uint32_t DELAY_CLEAR_MS         = 20;
constexpr uint32_t DELAY_BEGIN_MS         = 250;
constexpr uint32_t DELAY_PIXEL_PACKET_MS  = 300;
constexpr uint32_t DELAY_SETTLE_MS        = 1200;
constexpr uint32_t DELAY_COMMIT_MS        = 20;
constexpr uint32_t DELAY_SHOW_MS          = 200;

// Numéro de scène rapportée par le contrôleur tant qu'un motif DIY s'affiche
constexpr uint16_t SCENE_DIY_PICTURE = 201;

// ---- État de la guirlande (décodé depuis les notifications) ----
struct FairyStatus {
    bool     valid        = false; // un statut a été décodé
    bool     isAck        = false; // paquet = acquittement de commande
    uint8_t  ackCmd       = 0;     // cmd acquittée (0x02 power, 0x03 couleur/preset…)
    bool     power        = false; // allumée
    uint8_t  mode         = 0;     // 1 = couleur HSV, 2 = preset/effet
    uint16_t hue          = 0;     // 0-359°
    uint16_t sat          = 0;     // 0-1000
    uint16_t bri          = 0;     // 0-1000
    uint8_t  preset       = 0;     // 1-130 (selon famille)
    uint16_t presetBri    = 0;     // luminosité du preset, 0-1000
    bool     checksumOk   = true;  // checksum vérifiée
};

// Somme additive mod 256 sur `len` octets.
uint8_t checksum(const uint8_t* data, size_t len);

// Construit un paquet complet : AA + type + longueur + payload + checksum.
std::vector<uint8_t> buildPacket(uint8_t type, const std::vector<uint8_t>& payload);

// Allumer / éteindre. Réponses connues : aa 02 01 01 ae / aa 02 01 00 ad.
std::vector<uint8_t> buildPower(bool on);

// Couleur unie. hue 0-359°, sat 0-1000, bri 0-1000.
std::vector<uint8_t> buildColor(uint16_t hue, uint16_t sat, uint16_t bri);

// Preset/effet. preset 1-130, speed = valeur déjà mise à l'échelle (0-1000
// avec PRESET_SPEED_SCALE=10, 0-200 avec 2).
std::vector<uint8_t> buildPreset(uint8_t preset, uint16_t speed);

// Réglages d'un motif DIY : motion (codes MOTION_*), brightness/speed 0-100,
// action (D0_BEGIN/D0_SHOW/D0_CLEAR/D0_COMMIT).
std::vector<uint8_t> buildD0(uint8_t motion, uint8_t brightness, uint8_t speed, uint8_t action);

// Paquets DA : slot 1 + (index_hi, index_lo, couleur) par pixel,
// `perPacket` pixels par paquet (5 octets de cadrage + 3 par pixel).
std::vector<std::vector<uint8_t>> buildPixelPackets(const std::vector<uint8_t>& pixels,
                                                    size_t perPacket);

// Nombre de pixels qui tiennent dans une écriture de `maxWrite` octets
// (cadrage 5 octets + 3 par pixel), borné à MAX_PIXELS_PER_PACKET.
size_t pixelsPerPacket(size_t maxWrite);

// Convertit RGB (0-255) en octet pixel DIY : teinte/2, ou 0xFE (sombre) /
// 0xFF (peu saturée). Le protocole DIY ne porte pas saturation/luminosité
// par pixel — seule la teinte compte, mis à part blanc et noir.
uint8_t rgbToPixelByte(uint8_t r, uint8_t g, uint8_t b);

// Décode une notification (statut d'état ou acquittement).
// Retourne false si le paquet n'est pas recognu (le appelant loggue le brut).
bool parseNotify(const uint8_t* data, size_t len, FairyStatus& out);

// Hexadécimal minuscule « aa020101ae » — pour les logs et le diagnostic.
std::string toHex(const uint8_t* data, size_t len);

} // namespace fairy