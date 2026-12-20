#pragma once
// Protocole binaire des guirlandes "Hello Fairy" (famille OEM AX5-999195).
//
// Trame : aa <cmd> <len> <donnees…> <checksum>
//   - checksum = somme de tous les octets précédents, mod 256
//   - l'appareil accuse réception sur la caractéristique notify avec une trame
//     courte (len = 0) du même type de commande (ex. aa 02 00 ac)
//
// Source de vérité : intégration Home Assistant `hello_fairy_ble` (nzrutman),
// testée sur matériel réel (guirlandes ruban DIY type 1, firmware 3.0.2).
// Module pur (aucune dépendance BLE/WiFi/Arduino) : testable sur PC avec g++.

#include <cstdint>
#include <cstddef>
#include <string>
#include <vector>

namespace fairy {

// --- UUID BLE (service + caractéristiques) ---
extern const char* SERVICE_UUID;
extern const char* CHAR_WRITE_UUID;   // écriture des commandes (write without response)
extern const char* CHAR_NOTIFY_UUID;  // notify : accusés de réception, états, infos appareil

// --- Types de commande ---
constexpr uint8_t CMD_POWER = 0x02;          // aa 02 01 01/00 : allumer / éteindre
constexpr uint8_t CMD_COLOR = 0x03;          // couleur HSV (01) ou preset (02)
constexpr uint8_t CMD_STATUS_REQ = 0x01;     // aa 01 00 ab : demande d'état (réponse en notify)
constexpr uint8_t CMD_INFO_REQ = 0x00;       // demande d'infos appareil (modèle, nb de LED, DIY)
constexpr uint8_t CMD_SPEED = 0x0C;          // aa 0c 01 <v> : vitesse 0-100 (pas d'accusé)
constexpr uint8_t CMD_DIY_MODE = 0xD0;       // contrôle des motifs DIY (effacement, début, commit, show)
constexpr uint8_t CMD_DIY_PIXELS = 0xDA;     // upload de pixels DIY
constexpr uint8_t CMD_DIY_SLOT = 0xD7;       // ouverture/fermeture d'un slot d'animation (D7 <slot> <0|2>)
constexpr uint8_t CMD_ANIM_END = 0xDC;       // clôture d'une animation (DC 00), capturé de l'app officielle

// --- Modes sur le fil (const.py + api.py de l'intégration HA) ---
// Le premier octet du payload de la commande couleur/preset (0x03) EST le mode :
//   couleur : aa 03 07 <MODE_COLOR> <h 2B> <s 2B> <v 2B>
//   preset  : aa 03 04 <MODE_PRESET> <n°> <bri 2B>
// Le même octet « mode » revient dans la trame d'état (AA 01).
constexpr uint8_t MODE_COLOR = 0x01;  // état : couleur HSV
constexpr uint8_t MODE_PRESET = 0x02; // état : preset/effet

// --- Constantes de protocole vérifiées sur matériel ---
constexpr uint8_t DIY_SLOT = 0x01;           // identifiant du canvas DIY observé dans l'app officielle
constexpr size_t MAX_PIXELS_PER_PACKET = 79; // valeur GATT 242 octets comme l'app officielle
// Cadre DA complet : aa da <plen=0xEE> <slot=0x01> <237 data> <checksum> = 242.
// Le cadrage est le même que les commandes standards (build_packet côté
// intégration HA), seulement avec un plen plein : l'en-tête observé « AA DA EE 01 »
// est aa + da + plen(238) + slot(1), pas un cadre à part.
constexpr size_t DA_FRAME_BYTES = 5 + 3 * MAX_PIXELS_PER_PACKET;
constexpr size_t MIN_PIXELS_PER_PACKET = 20; // en dessous : lien trop étroit, DIY refusé
constexpr size_t MAX_STRING_LEDS = 1024;     // guirlandes supportées jusqu'à 1024 LED
constexpr uint8_t PIXEL_OFF = 0xFE;          // LED éteinte
constexpr uint8_t PIXEL_WHITE = 0xFF;        // LED blanche
constexpr uint8_t PIXEL_MAX_HUE = 180;       // byte couleur = teinte/2 (0..180)
constexpr uint8_t STORED_PICTURE_SCENE = 201; // scène signalée pendant l'affichage d'un motif DIY
constexpr uint8_t MAX_PRESET = 130;          // presets 1..130

// Actions D0 (séquence DIY guirlande, vérifiée sur ruban 300 LED)
constexpr uint8_t D0_BEGIN = 0x00;   // commencer le dessin
constexpr uint8_t D0_SHOW = 0x01;    // afficher
constexpr uint8_t D0_CLEAR = 0x03;   // effacer le canvas
constexpr uint8_t D0_COMMIT = 0x04;  // valider le dessin
// Actions D0 d'animation native (animation_protocol.py de l'intégration de référence) :
// 07 = initialiser l'animation, 02 = lancer la lecture ; un autre octet = nombre d'images.
constexpr uint8_t D0_PLAY = 0x02;      // lancer la lecture de l'animation
constexpr uint8_t D0_ANIM_INIT = 0x07; // initialiser l'animation multi-images

// Mouvements DIY pour guirlande (1 ligne) : tests vfxsoup sur firmware 3.0.2
constexpr uint8_t MOTION_STILL = 0;
constexpr uint8_t MOTION_BACKWARD = 3;
constexpr uint8_t MOTION_FORWARD = 4;
constexpr uint8_t MOTION_BLINK = 5;
constexpr uint8_t MOTION_BREATHE = 6;

// Délais de la séquence d'upload DIY (ms), repris de l'implémentation testée
constexpr uint32_t DELAY_CLEAR_MS = 20;
constexpr uint32_t DELAY_BEGIN_MS = 250;
constexpr uint32_t DELAY_PIXEL_PACKET_MS = 300;
constexpr uint32_t DELAY_SETTLE_MS = 1200;
constexpr uint32_t DELAY_COMMIT_MS = 20;
constexpr uint32_t DELAY_SHOW_MS = 200;

// Animation native : 2 à 8 images (CHANGELOG de l'intégration de référence,
// profil model 25025 / fw 4.7.2). Délais capturés de animation_protocol.py.
constexpr size_t MIN_ANIMATION_FRAMES = 2;
constexpr size_t MAX_ANIMATION_FRAMES = 8;
constexpr uint32_t DELAY_ANIM_COUNT_MS = 300;  // D0 <nombre d'images>
constexpr uint32_t DELAY_ANIM_INIT_MS = 25;    // D0 07 initialisation
constexpr uint32_t DELAY_SLOT_MS = 25;         // D7 ouverture/fermeture de slot
constexpr uint32_t DELAY_ANIM_PLAY_MS = 25;    // D0 02 lecture
constexpr uint32_t DELAY_ANIM_CLOSE_MS = 200;  // DC 00 clôture

// --- États / statuts décodés ---
struct FairyStatus {
    bool valid = false;      // trame d'état bien formée et reçue
    bool isAck = false;      // accusation de réception (len = 0)
    uint8_t ackCmd = 0;      // type de commande accusée (si isAck)
    bool checksumOk = false; // checksum de la trame vérifiée
    uint32_t countdownSeconds = 0; // décompte 3 octets BE en tête de trame d'état
    bool power = false;
    uint8_t mode = 0;        // MODE_COLOR=1, MODE_PRESET=2, autre = inconnu
    uint16_t hue = 0;        // 0-359 (si mode couleur)
    uint16_t sat = 0;        // 0-1000 (si mode couleur)
    uint16_t bri = 0;        // 0-1000 (si mode couleur)
    uint8_t preset = 0;      // 1-130, ou 201 si motif DIY affiché (si mode preset)
    uint16_t presetBri = 0;  // 0-1000 (si mode preset)
};

struct DeviceInfo {
    bool valid = false;
    std::string firmware;   // 5 octets ASCII
    std::string model;      // 15 octets ASCII (terminé par 0)
    uint16_t ledCount = 0;  // nombre de LED de la guirlande
    uint8_t columns = 0;    // colonnes (grille)
    uint8_t rows = 0;       // lignes (grille) ; <= 1 pour une guirlande
    uint8_t diyType = 0;    // 1 = DIY guirlande (1 ligne) supporté
};

// Une étape d'upload DIY : paquet à écrire + attente après écriture (ms).
struct UploadStep {
    std::string label;
    std::vector<uint8_t> packet;
    uint32_t delayMs = 0;
};

// Somme de checksum : tous les octets passés, mod 256.
uint8_t checksum(const uint8_t* data, size_t len);

// Construit une trame complète : aa <type> <len> <payload> <checksum>.
// Retourne un vecteur vide si le payload dépasse 255 octets.
std::vector<uint8_t> buildPacket(uint8_t type, const std::vector<uint8_t>& payload);

// Allumer / éteindre.
std::vector<uint8_t> buildPower(bool on);

// Couleur HSV. h en degrés 0-359, s et v en 0-1000.
std::vector<uint8_t> buildColor(uint16_t hue, uint16_t sat, uint16_t bri);

// Preset (effet de la télécommande IR) n° 1-130, avec luminosité 0-1000.
std::vector<uint8_t> buildPreset(uint8_t preset, uint16_t brightness);

// Vitesse d'animation 0-100 (commande séparée, sans accusé de réception).
std::vector<uint8_t> buildSpeed(uint8_t speed);

// Demande d'état : l'appareil répond par une trame AA 01 en notify.
std::vector<uint8_t> buildStatusRequest();

// Demande d'infos appareil : deux variantes observées (legacy puis capturée).
std::vector<uint8_t> buildDeviceInfoRequestLegacy();   // aa 00 00 aa
std::vector<uint8_t> buildDeviceInfoRequestCaptured(); // aa 00 00 bb

// Paquet D0 : mouvement (0-10), luminosité 0-100, vitesse 0-100, action.
std::vector<uint8_t> buildD0(uint8_t motion, uint8_t brightness, uint8_t speed, uint8_t action);

// Séquence d'upload d'une animation native (D0/D7/DA/DC), capturé de
// animation_protocol.py de l'intégration de référence : chaque image occupe
// un slot, les pixels suivent le chemin DA déjà validé en matériel.
// `speedPct` : tempo 0-100 porté par les trames D0 (100 = valeur capturée de
// l'app officielle).
// Retourne une liste vide si le nombre d'images ou les tailles sont invalides.
std::vector<UploadStep> buildAnimationSequence(const std::vector<std::vector<uint8_t>>& frames,
                                               size_t perPacket, uint8_t speedPct = 100);

// Paquets DA : slot 1 par défaut (canvas DIY statique), index 16 bits grandeEndian
// + byte couleur, par lots de `perPacket`. Les bytes pixels invalides sont
// remplacés par PIXEL_OFF. Pour une animation, le slot de l'image est passé explicitement.
std::vector<std::vector<uint8_t>> buildPixelPackets(const std::vector<uint8_t>& pixels,
                                                    size_t perPacket, uint8_t slot = DIY_SLOT);

// Combien de pixels tiennent dans une écriture de `maxWrite` octets
// (5 octets de cadrage + 3 par pixel), borné à MAX_PIXELS_PER_PACKET.
size_t pixelsPerPacket(size_t maxWrite);

// Séquence complète d'upload d'un motif DIY guirlande (étapes + délais),
// calquée sur string_protocol.build_upload_sequence (testée matériellement) :
// clear(0) 20ms, begin(0) 250ms, paquets DA 300ms (1200ms après le dernier),
// commit(0) 20ms, show(motion) 200ms. speed/brightness en pourcentages bruts 0-100.
// Retourne un vecteur vide si `pixels` est vide.
std::vector<UploadStep> buildUploadSequence(const std::vector<uint8_t>& pixels,
                                            uint8_t motion, uint8_t speed, uint8_t brightness,
                                            size_t perPacket);

// Étend un motif unitaire à `ledCount` LED : repeat (tuilage, coupé)
// ou stretch (échelle une seule couverture, proportions conservées).
// Renvoie un vecteur vide si ledCount hors 1..MAX_STRING_LEDS ou motif vide.
std::vector<uint8_t> renderPattern(const std::vector<uint8_t>& unit,
                                   size_t ledCount, bool stretch);

// Décode une notification reçue (accusé de réception ou trame d'état AA 01).
// Les trames AA 00 (infos appareil) sont décodées par parseDeviceInfo.
// Retourne false si la trame est illisible ; dans ce cas `out` est réinitialisé.
bool parseNotify(const uint8_t* data, size_t len, FairyStatus& out);

// Décode une trame d'infos appareil (AA 00 …). Retourne false si illisible.
bool parseDeviceInfo(const uint8_t* data, size_t len, DeviceInfo& out);

// Profil "guirlande" : DIY type 1, une seule rangée, 1..MAX_STRING_LEDS LED.
bool isStringProfile(const DeviceInfo& info);

// RGB (0-255 chacun) -> byte couleur DIY : teinte/2, ou OFF si très sombre,
// WHITE si très désaturé. Le protocole DIY ne transporte pas saturation/luminosité
// par pixel : la luminosité globale passe par la commande D0.
uint8_t rgbToPixelByte(uint8_t r, uint8_t g, uint8_t b);

// Hexadécimal lisible ("aa020101ae"), pour les logs et l'API web.
std::string toHex(const std::vector<uint8_t>& bytes);
std::string toHex(const uint8_t* data, size_t len);

// Décode un hexadécimal (2 caractères par octet). Retourne false si invalide/impaire.
bool fromHex(const std::string& hex, std::vector<uint8_t>& out);
// Variante avec longueur explicite : lit exactement `len` caractères ; le
// tampon peut contenir une suite non terminée par NUL (pièce découpée d'un
// buffer plus grand). Retourne false si invalide/impaire.
bool fromHex(const char* hex, size_t len, std::vector<uint8_t>& out);

}  // namespace fairy