// =====================================================================
// Contrôleur Hello Fairy autonome — ESP32 WROOM.
//
// Rôle : point d'entrée. WiFi (+ AP de secours), serveur HTTP, API REST,
// service de l'interface web et OTA. Toute la logique métier vit dans
// fairy_ble (BLE) et fairy_protocol (trames).
//
// API :
//   GET  /                 interface web (LittleFS)
//   GET  /api/state        état BLE + guirlande + appareil
//   GET  /api/power?on=1   allumer / éteindre
//   GET  /api/color?h=&s=&v=   couleur HSV (h 0-359, s/v 0-1000)
//   GET  /api/preset?n=&b=     preset 1-130, luminosité 0-1000
//   GET  /api/speed?v=     vitesse d'animation 0-100
//   GET  /api/info         infos appareil détectées
//   GET  /api/scan         debug : appareils BLE vus par le scan
//   POST /api/upload       envoi d'un motif DIY (voir handleUpload)
//   POST /api/anim         animation native 2-8 images + tempo speed 0-100 (voir handleAnimation)
//   GET  /api/bibliotheque           liste de la bibliothèque (motifs + animations)
//   POST /api/bibliotheque/sauver    enregistrer un motif fixe ou une animation
//   POST /api/bibliotheque/envoyer   renvoyer un élément de la bibliothèque
//   POST /api/bibliotheque/supprimer supprimer un élément de la bibliothèque
//   POST /api/update       mise à jour OTA du firmware (slot OTA inactif)
//   POST /api/updatefs     mise à jour OTA du système de fichiers LittleFS
// =====================================================================

#include <Arduino.h>
#include <WiFi.h>
#include <ESPmDNS.h>
#include <WebServer.h>
#include <DNSServer.h>
#include <LittleFS.h>
#include <Update.h>

#include <exception>

#include "fairy_config.h"
#include "fairy_ble.h"
#include "fairy_protocol.h"

static WebServer server(80);
static DNSServer dnsServer;
static bool apMode = false;

// Délai max de connexion WiFi au démarrage avant bascule en AP de secours.
static constexpr uint32_t WIFI_TIMEOUT_DEMARRAGE_MS = 15000;
// Coupure WiFi prolongée -> bascule en AP de secours.
static constexpr uint32_t WIFI_CESURE_AP_MS = 60000;

// ---------------------------------------------------------------------
// Petits utilitaires JSON
// ---------------------------------------------------------------------

static void envoyerJson(int code, const String& corps) {
    server.send(code, "application/json; charset=utf-8", corps);
}

static void envoyerOk() {
    envoyerJson(200, "{\"ok\":true}");
}

static void envoyerErreur(int code, const char* message) {
    char buf[160];
    snprintf(buf, sizeof(buf), "{\"ok\":false,\"error\":\"%s\"}", message);
    envoyerJson(code, buf);
}

// ---------------------------------------------------------------------
// WiFi : STA au démarrage, AP de secours en cas d'échec ou de coupure
// ---------------------------------------------------------------------

static void demarrerAp() {
    WiFi.mode(WIFI_AP);
    WiFi.softAP(AP_SSID, AP_PASSWORD);
    dnsServer.start(53, "*", WiFi.softAPIP()); // capte toutes les requêtes
    apMode = true;
    Serial.printf("[wifi] AP de secours « %s » — ouvre http://%s\n",
                  AP_SSID, WiFi.softAPIP().toString().c_str());
}

static void wifiDemarrage() {
    WiFi.mode(WIFI_STA);
    WiFi.begin(WIFI_SSID, WIFI_PASSWORD);
    Serial.print("[wifi] connexion à ");
    Serial.println(WIFI_SSID);
    uint32_t debut = millis();
    while (WiFi.status() != WL_CONNECTED &&
           millis() - debut < WIFI_TIMEOUT_DEMARRAGE_MS) {
        delay(250);
        Serial.print(".");
    }
    Serial.println();
    if (WiFi.status() == WL_CONNECTED) {
        Serial.printf("[wifi] connecté : %s\n", WiFi.localIP().toString().c_str());
        // Le modem-sleep ESP32 (MIN_MODEM par défaut) rend la réception bursty
        // et étouffe un upload TCP soutenu : on le désactive pour l'OTA.
        WiFi.setSleep(false);
    } else {
        demarrerAp();
    }
}

static void wifiPoll() {
    if (apMode) {
        dnsServer.processNextRequest();
        return;
    }
    static uint32_t chuteMs = 0;
    if (WiFi.status() == WL_CONNECTED) {
        chuteMs = 0;
        return;
    }
    if (chuteMs == 0) chuteMs = millis();
    if (millis() - chuteMs > WIFI_CESURE_AP_MS) {
        Serial.println("[wifi] coupure prolongée : bascule en AP de secours");
        demarrerAp();
    }
}

// ---------------------------------------------------------------------
// API : état
// ---------------------------------------------------------------------

static void handleState() {
    const fairy::FairyStatus& s = garland.status();
    const fairy::DeviceInfo& i = garland.deviceInfo();
    char buf[768];
    snprintf(buf, sizeof(buf),
             "{\"ble\":\"%s\",\"connecte\":%s,\"tramesPerdues\":%lu,"
             "\"etat\":{\"valide\":%s,\"power\":%s,\"mode\":%u,"
             "\"teinte\":%u,\"sat\":%u,\"lum\":%u,\"preset\":%u,\"presetLum\":%u,"
             "\"decompte\":%lu},"
             "\"appareil\":{\"valide\":%s,\"modele\":\"%s\",\"firmware\":\"%s\","
             "\"leds\":%u,\"diyType\":%u,\"lignes\":%u,\"colonnes\":%u}}",
             stateName(garland.state()),
             garland.connected() ? "true" : "false",
             (unsigned long)garland.droppedNotifications(),
             s.valid ? "true" : "false", s.power ? "true" : "false",
             (unsigned)s.mode, (unsigned)s.hue, (unsigned)s.sat, (unsigned)s.bri,
             (unsigned)s.preset, (unsigned)s.presetBri,
             (unsigned long)s.countdownSeconds,
             i.valid ? "true" : "false", i.model.c_str(), i.firmware.c_str(),
             (unsigned)i.ledCount, (unsigned)i.diyType,
             (unsigned)i.rows, (unsigned)i.columns);
    envoyerJson(200, buf);
}

// ---------------------------------------------------------------------
// API : debug scan — appareils BLE observés (diagnostic de portée)
// ---------------------------------------------------------------------

static void jsonEscape(const char* src, char* dst, size_t dstSize) {
    size_t d = 0;
    for (size_t i = 0; src[i] != '\0' && d + 6 < dstSize; i++) {
        const unsigned char c = (unsigned char)src[i];
        if (c == '"' || c == '\\') {
            dst[d++] = '\\';
            dst[d++] = (char)c;
        } else if (c < 0x20) {
            d += (size_t)snprintf(dst + d, dstSize - d, "\\u%04x", c);
        } else {
            dst[d++] = (char)c;
        }
    }
    dst[d] = '\0';
}

static void handleScanDebug() {
    ScanEntry entries[FairyBle::SCAN_LOG_SLOTS];
    const size_t n = garland.scanLogRecent(entries, FairyBle::SCAN_LOG_SLOTS);
    const uint32_t maintenant = millis();

    String json;
    json.reserve(768 + n * 112);
    json += "{\"ble\":\"";
    json += stateName(garland.state());
    json += "\",\"cible\":\"";
    json += garland.targetAddr().c_str();
    json += "\",\"cycles\":";
    json += (unsigned long)garland.scanCycles();
    json += ",\"vus\":";
    json += (unsigned long)garland.scanSeen();
    json += ",\"appareils\":[";
    for (size_t i = 0; i < n; i++) {
        char nom[96];
        jsonEscape(entries[i].name, nom, sizeof(nom));
        if (i) json += ',';
        json += "{\"nom\":\"";
        json += nom;
        json += "\",\"mac\":\"";
        json += entries[i].mac;
        json += "\",\"rssi\":";
        json += (int)entries[i].rssi;
        json += ",\"ageMs\":";
        json += (unsigned long)(maintenant - entries[i].atMs);
        json += '}';
    }
    json += "]}";
    envoyerJson(200, json);
}

static void handleInfo() {
    const fairy::DeviceInfo& i = garland.deviceInfo();
    char buf[256];
    snprintf(buf, sizeof(buf),
             "{\"valide\":%s,\"modele\":\"%s\",\"firmware\":\"%s\","
             "\"leds\":%u,\"diyType\":%u,\"lignes\":%u,\"colonnes\":%u}",
             i.valid ? "true" : "false", i.model.c_str(), i.firmware.c_str(),
             (unsigned)i.ledCount, (unsigned)i.diyType,
             (unsigned)i.rows, (unsigned)i.columns);
    envoyerJson(200, buf);
}

// ---------------------------------------------------------------------
// API : commandes simples
// ---------------------------------------------------------------------

static void handlePower() {
    if (!server.hasArg("on")) {
        envoyerErreur(400, "paramètre on manquant (0 ou 1)");
        return;
    }
    const int on = server.arg("on").toInt();
    if (on != 0 && on != 1) {
        envoyerErreur(400, "on doit valoir 0 ou 1");
        return;
    }
    garland.power(on == 1);
    envoyerOk();
}

static void handleColor() {
    if (!server.hasArg("h") || !server.hasArg("s") || !server.hasArg("v")) {
        envoyerErreur(400, "paramètres h, s et v requis");
        return;
    }
    const int h = server.arg("h").toInt();
    const int s = server.arg("s").toInt();
    const int v = server.arg("v").toInt();
    if (h < 0 || h > 359 || s < 0 || s > 1000 || v < 0 || v > 1000) {
        envoyerErreur(400, "h 0-359, s et v 0-1000");
        return;
    }
    garland.color((uint16_t)h, (uint16_t)s, (uint16_t)v);
    envoyerOk();
}

static void handlePreset() {
    if (!server.hasArg("n")) {
        envoyerErreur(400, "paramètre n manquant (1-130)");
        return;
    }
    const int n = server.arg("n").toInt();
    if (n < 1 || n > (int)fairy::MAX_PRESET) {
        envoyerErreur(400, "n doit valoir 1 à 130");
        return;
    }
    int b = 1000;
    if (server.hasArg("b")) {
        b = server.arg("b").toInt();
        if (b < 0 || b > 1000) {
            envoyerErreur(400, "b doit valoir 0 à 1000");
            return;
        }
    }
    garland.preset((uint8_t)n, (uint16_t)b);
    envoyerOk();
}

static void handleSpeed() {
    if (!server.hasArg("v")) {
        envoyerErreur(400, "paramètre v manquant (0-100)");
        return;
    }
    const int v = server.arg("v").toInt();
    if (v < 0 || v > 100) {
        envoyerErreur(400, "v doit valoir 0 à 100");
        return;
    }
    garland.speed((uint8_t)v);
    envoyerOk();
}

// ---------------------------------------------------------------------
// API : upload DIY
//
// Corps POST en application/x-www-form-urlencoded :
//   pixels = hexadécimal RGB à plat, triplets de 6 caractères
//            (ex. "ff000000ff00" = rouge, vert)
//   motion = 0 immobile, 3 arrière, 4 avant, 5 clignote, 6 respire
//   speed  = 0-100 (défaut 100)
//   bri    = 0-100 (défaut 100)
//   fit    = repeat (défaut, tuilage) ou stretch (étirement)
//
// Le motif est étendu au nombre de LED réellement détecté, puis découpé
// en paquets DA (79 LED max, borné par le MTU négocié).
// ---------------------------------------------------------------------

// Hexadécimal RGB -> bytes couleur DIY (teinte/2, OFF si sombre,
// WHITE si très désaturé). Lit exactement `len` caractères (le tampon peut
// contenir une suite sans terminaison NUL). Retourne false en cas d'hex
// invalide ou de longueur non multiple de 3 ; `message` reçoit un libellé
// d'erreur prêt.
static bool pixelHexToDiy(const char* hex, size_t len, std::vector<uint8_t>& diy, const char*& message) {
    std::vector<uint8_t> rgb;
    if (!fairy::fromHex(hex, len, rgb)) {
        message = "pixels : hexadécimal invalide";
        return false;
    }
    if (rgb.empty() || rgb.size() % 3 != 0) {
        message = "pixels : longueur invalide (triplets RGB attendus)";
        return false;
    }
    diy.clear();
    diy.reserve(rgb.size() / 3);
    for (size_t i = 0; i + 2 < rgb.size(); i += 3) {
        diy.push_back(fairy::rgbToPixelByte(rgb[i], rgb[i + 1], rgb[i + 2]));
    }
    return true;
}

static void handleUpload() {
    if (!garland.connected()) {
        envoyerErreur(409, "guirlande non connectée");
        return;
    }
    const fairy::DeviceInfo& infos = garland.deviceInfo();
    if (!infos.valid || infos.ledCount == 0 || infos.ledCount > fairy::MAX_STRING_LEDS) {
        envoyerErreur(409, "nombre de LED inconnu : attends la détection appareil");
        return;
    }
    if (!server.hasArg("pixels")) {
        envoyerErreur(400, "paramètre pixels manquant (hex RGB)");
        return;
    }

    // 1-2. Hexadécimal -> bytes couleur DIY.
    std::vector<uint8_t> diy;
    const char* message = nullptr;
    const String pixels = server.arg("pixels");
    if (!pixelHexToDiy(pixels.c_str(), pixels.length(), diy, message)) {
        envoyerErreur(400, message);
        return;
    }

    // 3. Extension au nombre réel de LED (tuilage ou étirement).
    const bool stretch = server.arg("fit") == "stretch";
    std::vector<uint8_t> motif = fairy::renderPattern(diy, infos.ledCount, stretch);
    if (motif.empty()) {
        envoyerErreur(400, "motif invalide pour ce nombre de LED");
        return;
    }

    // 4. Paramètres d'animation.
    int motion = 0;
    if (server.hasArg("motion")) {
        motion = server.arg("motion").toInt();
        if (motion < 0 || motion > 10) {
            envoyerErreur(400, "motion doit valoir 0 à 10");
            return;
        }
    }
    int vitesse = 100;
    if (server.hasArg("speed")) {
        vitesse = server.arg("speed").toInt();
        if (vitesse < 0 || vitesse > 100) {
            envoyerErreur(400, "speed doit valoir 0 à 100");
            return;
        }
    }
    int bri = 100;
    if (server.hasArg("bri")) {
        bri = server.arg("bri").toInt();
        if (bri < 0 || bri > 100) {
            envoyerErreur(400, "bri doit valoir 0 à 100");
            return;
        }
    }

    // 5. Mise en file (0 = 79 LED par paquet, borné par le MTU).
    garland.uploadPattern(motif, (uint8_t)motion, (uint8_t)vitesse, (uint8_t)bri, 0);

    char buf[128];
    snprintf(buf, sizeof(buf),
             "{\"ok\":true,\"leds\":%u,\"motif\":%u}",
             (unsigned)infos.ledCount, (unsigned)motif.size());
    envoyerJson(200, buf);
}

// Parcours en place une liste d'hexadécimaux séparés par des virgules
// (espaces tolérés autour de chaque pièce) : appelle `f(piece, longueur)`
// pour chaque pièce non vide et s'arrête si `f` renvoie false. La liste
// n'est jamais recopiée — seules les pièces traitées le sont, une par
// une. Un POST de 8 images pèse ~19 Ko : recopier la liste dans un
// vector épuise le tas de l'ESP32 (abort -> redémarrage).
// La version `const char*`+taille sert au corps brut accumulé (pointeur dans
// corpsBrut), décodé en place : aucune String, aucune copie de la liste.
template<typename Foncteur>
static void pourChaquePieceHex(const char* base, size_t longueur, Foncteur f) {
    size_t pos = 0;
    while (pos <= longueur) {
        size_t sep = longueur; // sentinelle « aucune virgule » = longueur
        for (size_t i = pos; i < longueur; i++) {
            if (base[i] == ',') { sep = i; break; }
        }
        // Espaces en début/fin de pièce.
        size_t a = pos, b = sep;
        while (a < b && (base[a] == ' ' || base[a] == '\t')) a++;
        while (b > a && (base[b - 1] == ' ' || base[b - 1] == '\t')) b--;
        if (a < b && !f(base + a, b - a)) return;
        if (sep >= longueur) break; // plus de virgule suivante
        pos = sep + 1;
    }
}

// ---------------------------------------------------------------------
// Bibliothèque : motifs fixes et animations enregistrés dans LittleFS
//
// Un fichier texte par élément dans /bibliotheque :
//   type: fixe|anim · nom: <nom> · fit: repeat|stretch
//   motion/bri (fixe uniquement) · speed: tempo 0-100 (fixe et anim)
//   img: <hex RGB> par image
// Le nom fait aussi office de nom de fichier : sans '/', ni '\', ni
// « .. », ni contrôle. Enregistrer deux fois le même nom remplace
// l'élément (mise à jour). L'envoi repasse par le même pipeline que
// /api/upload et /api/anim : hex -> DIY -> étendu aux LED réelles.
// ---------------------------------------------------------------------

static constexpr const char* BIBLIOTHEQUE_REP = "/bibliotheque";
static constexpr size_t BIBLIOTHEQUE_NOM_MAX = 120;             // octets UTF-8
static constexpr size_t BIBLIOTHEQUE_FICHIER_MAX = 256 * 1024;  // garde-fou lecture

struct ElementBibliotheque {
    std::string nom;
    bool anim = false;               // false = motif fixe, true = animation
    std::string fit = "repeat";      // "repeat" | "stretch"
    int motion = 0;                  // fixe uniquement
    int vitesse = 100;               // tempo 0-100 (fixe et anim)
    int bri = 100;
    // Dimensions de l'image d'origine, conservées pour que la réédition
    // recadre la grille comme à la création (0 = fichier ancien, inconnu).
    unsigned largeur = 0;
    unsigned hauteur = 0;
    std::vector<std::string> images; // hex RGB par image, ordre colonnes
};

// Copie de `texte` sans les espaces/onglets de bord.
static std::string sansEspacesBord(const std::string& texte) {
    const size_t a = texte.find_first_not_of(" \t");
    if (a == std::string::npos) return std::string();
    const size_t b = texte.find_last_not_of(" \t");
    return texte.substr(a, b - a + 1);
}

// « cle: valeur » -> true si la ligne commence par `cle` suivie de « : » ;
// `valeur` reçoit la suite (espaces après les deux-points ignorés,
// \r final retiré).
static bool lireCleValeur(const char* ligne, size_t longueur, const char* cle, std::string& valeur) {
    const size_t lg = strlen(cle);
    if (longueur < lg + 1 || strncmp(ligne, cle, lg) != 0 || ligne[lg] != ':') return false;
    size_t i = lg + 1;
    while (i < longueur && ligne[i] == ' ') i++;
    valeur.assign(ligne + i, longueur - i);
    if (!valeur.empty() && valeur.back() == '\r') valeur.pop_back();
    return true;
}

// Lit un fichier de la bibliothèque ; false + `erreur` si illisible ou
// incohérent (type/nom/images manquants, nombre d'images hors bornes).
static bool lireElement(File& f, ElementBibliotheque& el, std::string& erreur) {
    el = ElementBibliotheque();
    bool typeVu = false;
    String ligne;
    while (f.available() > 0) {
        ligne = f.readStringUntil('\n');
        const char* t = ligne.c_str();
        const size_t n = ligne.length();
        std::string valeur;
        if (lireCleValeur(t, n, "type", valeur)) {
            el.anim = (valeur == "anim");
            typeVu = true;
        } else if (lireCleValeur(t, n, "nom", valeur)) {
            el.nom = valeur;
        } else if (lireCleValeur(t, n, "fit", valeur)) {
            el.fit = valeur;
        } else if (lireCleValeur(t, n, "motion", valeur)) {
            el.motion = atoi(valeur.c_str());
        } else if (lireCleValeur(t, n, "speed", valeur)) {
            el.vitesse = atoi(valeur.c_str());
        } else if (lireCleValeur(t, n, "bri", valeur)) {
            el.bri = atoi(valeur.c_str());
        } else if (lireCleValeur(t, n, "largeur", valeur)) {
            el.largeur = (unsigned)atoi(valeur.c_str());
        } else if (lireCleValeur(t, n, "hauteur", valeur)) {
            el.hauteur = (unsigned)atoi(valeur.c_str());
        } else if (lireCleValeur(t, n, "img", valeur)) {
            el.images.push_back(valeur);
        }
    }
    if (!typeVu) { erreur = "fichier illisible : type manquant"; return false; }
    if (el.nom.empty()) { erreur = "fichier illisible : nom manquant"; return false; }
    if (el.anim) {
        if (el.images.size() < fairy::MIN_ANIMATION_FRAMES ||
            el.images.size() > fairy::MAX_ANIMATION_FRAMES) {
            erreur = "fichier illisible : nombre d'images invalide";
            return false;
        }
    } else if (el.images.size() != 1) {
        erreur = "fichier illisible : un motif fixe demande une image";
        return false;
    }
    return true;
}

// Valide un nom reçu (longueur, caractères dangereux) et construit son
// chemin dans /bibliotheque. 0 = ok, 400 = nom invalide.
static int cheminBibliotheque(const std::string& nom, std::string& chemin, std::string& erreur) {
    if (nom.empty()) { erreur = "nom manquant"; return 400; }
    if (nom.size() > BIBLIOTHEQUE_NOM_MAX) { erreur = "nom trop long"; return 400; }
    if (nom.find("..") != std::string::npos) { erreur = "nom invalide"; return 400; }
    for (char c : nom) {
        if (c == '/' || c == '\\' || (unsigned char)c < 0x20) { erreur = "nom invalide"; return 400; }
    }
    chemin = std::string(BIBLIOTHEQUE_REP) + "/" + nom;
    return 0;
}

// GET /api/bibliotheque — liste des éléments enregistrés.
static void handleBibliothequeListe() {
    String corps = "{\"ok\":true,\"elements\":[";
    unsigned nombre = 0;
    File dossier = LittleFS.open(BIBLIOTHEQUE_REP);
    bool premier = true;
    if (dossier && dossier.isDirectory()) {
        File f = dossier.openNextFile();
        while (f) {
            const std::string nom = f.name();
            const size_t octets = f.size();
            const bool estDossier = f.isDirectory();
            ElementBibliotheque el;
            std::string erreur;
            bool valide = false;
            if (!estDossier) {
                if (octets > BIBLIOTHEQUE_FICHIER_MAX) {
                    erreur = "fichier trop gros";
                } else {
                    valide = lireElement(f, el, erreur);
                }
            }
            f.close();
            if (!valide && !estDossier) {
                Serial.printf("[biblio] fichier ignoré : %s (%s)\n",
                              nom.c_str(), erreur.c_str());
            }
            if (valide) {
                if (!premier) corps += ",";
                premier = false;
                nombre++;
                corps += "{\"nom\":\"";
                char nomEchappe[512];
                jsonEscape(nom.c_str(), nomEchappe, sizeof(nomEchappe));
                corps += nomEchappe;
                corps += "\",\"type\":\"";
                corps += el.anim ? "anim" : "fixe";
                corps += "\",\"images\":";
                corps += String((unsigned)el.images.size());
                corps += ",\"octets\":";
                corps += String((unsigned long)octets);
                if (el.largeur > 0 && el.hauteur > 0) {
                    corps += ",\"largeur\":";
                    corps += String(el.largeur);
                    corps += ",\"hauteur\":";
                    corps += String(el.hauteur);
                }
                corps += "}";
            }
            f = dossier.openNextFile();
        }
    }
    dossier.close();
    corps += "]}";
    envoyerJson(200, corps);
    Serial.printf("[biblio] liste demandée : %u élément(s)\n", nombre);
}

// GET /api/bibliotheque/lire?nom=... — renvoie le fichier brut pour la
// réédition : le navigateur recharge exactement ce qui a été écrit. Les
// fichiers de cette bibliothèque sont écrits par le firmware (pas de saisie
// utilisateur), mais le nom est quand même nettoyé : il peut arriver d'une URL
// et traverser les dossiers si on le laisse tel quel.
static void handleBibliothequeLire() {
    const std::string nom = sansEspacesBord(server.arg("nom").c_str());
    if (nom.empty()) {
        envoyerErreur(400, "paramètre nom manquant");
        return;
    }
    std::string chemin, erreur;
    if (cheminBibliotheque(nom, chemin, erreur) != 0) {
        envoyerErreur(400, erreur.c_str());
        return;
    }
    File f = LittleFS.open(chemin.c_str(), "r");
    if (!f) {
        envoyerErreur(404, "élément introuvable");
        return;
    }
    server.streamFile(f, "text/plain; charset=utf-8");
    f.close();
}

// ----------------------------------------------------------------------------
// POST volumineux (/api/anim, /api/bibliotheque/sauver) — mode corps brut
// (HTTPRaw), commun aux deux routes.
//
// Le WebServer d'framework-arduinoespressif32 lit le corps d'un POST
// urlencoded par tranches avec un timeout court, et le chemin « plain »
// reconstruit le corps en réallocations progressives : sur un POST de 8
// images (~19 Ko) la heap sature et le champ `images` se retrouve tronqué
// (400 « longueur invalide » sur la dernière pièce hexadécimale).
// Enregistrer les routes avec un callback raw (`on(uri, POST, fn, ufn)`) fait
// streamer le corps par tranches de 1436 octets sans reconstruction : on les
// compose ici dans un seul buffer. Chaque `fn` (handleAnimation,
// handleBibliothequeSauver) extrait ensuite lui-même les champs —
// `server.arg()` ne renvoie rien en mode raw.
// ----------------------------------------------------------------------------

// Corps accumulé, réutilisé d'une requête à l'autre (clear conserve la
// capacité : pas de réallocation à chaque POST).
static std::string corpsBrut;
static bool corpsTropLong = false;  // garde-fou heap : fn répondra 413

// Timeout de lecture par tranche, même motif que le handler OTA (30 s au
// lieu des 5 s du Stream par défaut).
static constexpr unsigned long CORPS_TIMEOUT_MS = 30000;
// 8 images de 400 px en hex (~19,2 Ko) + champs annexes, avec marge.
static constexpr size_t CORPS_MAX = 24 * 1024;

// Valeur hexadécimale d'un caractère, -1 si invalide.
static int valeurHexChar(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

// Décode en place la région [debut, fin) : « %XX » -> octet, « + » ->
// espace (même logique que WebServer::urlDecode du framework). Le curseur
// d'écriture ne dépasse jamais le curseur de lecture : la région ne fait que
// raccourcir. Renvoie la nouvelle fin.
static size_t decoderRegionUrlencode(std::string& corps, size_t debut, size_t fin) {
    size_t r = debut;
    for (size_t w = debut; w < fin; w++) {
        const char c = corps[w];
        if (c == '%' && w + 2 < fin) {
            const int hi = valeurHexChar(corps[w + 1]);
            const int lo = valeurHexChar(corps[w + 2]);
            if (hi >= 0 && lo >= 0) {
                corps[r++] = (char)((hi << 4) | lo);
                w += 2;
                continue;
            }
        }
        corps[r++] = (c == '+') ? ' ' : c;
    }
    return r;
}

// Décode une copie de champ (petits champs : nom, type, fit, motion...).
static void decoderChampUrlencode(std::string& valeur) {
    const size_t nouvelleFin = decoderRegionUrlencode(valeur, 0, valeur.size());
    valeur.resize(nouvelleFin);
}

// Région encodée du champ `cle` dans le corps brut (découpe sur « & » puis
// « = », comme _parseArguments du framework). Renvoie false si absent.
struct PlageUrlencodee { size_t debut; size_t fin; };
static bool plageUrlencodee(const std::string& corps, const char* cle, PlageUrlencodee& plage) {
    const size_t lgCle = strlen(cle);
    size_t debut = 0;
    while (debut <= corps.size()) {
        size_t fin = corps.find('&', debut);
        if (fin == std::string::npos) fin = corps.size();
        const size_t eq = corps.find('=', debut);
        if (eq != std::string::npos && eq < fin && eq - debut == lgCle &&
            corps.compare(debut, lgCle, cle) == 0) {
            plage.debut = eq + 1;
            plage.fin = fin;
            return true;
        }
        if (fin >= corps.size()) break;
        debut = fin + 1;
    }
    return false;
}

// Copie + décodage d'un champ. Renvoie false si absent (sémantique de
// hasArg : présent même vide).
static bool champUrlencode(const std::string& corps, const char* cle, std::string& valeur) {
    PlageUrlencodee plage;
    if (!plageUrlencodee(corps, cle, plage)) return false;
    valeur.assign(corps, plage.debut, plage.fin - plage.debut);
    decoderChampUrlencode(valeur);
    return true;
}

// ---------------------------------------------------------------------
// POST /api/anim — animation native (2 à 8 images, même nombre de LED)
//
//   images = liste d'hexadécimaux RGB séparés par des virgules ; chaque
//            image est un plan de pixels complet (leds × 3 caractères)
//   fit    = repeat ou stretch, appliqué à chaque image (défaut repeat)
//
// Chaque image est étendue au nombre réel de LED puis envoyée dans son
// slot d'animation (protocole D0/D7/DA/DC de l'intégration de référence).
//
// Route enregistrée en mode corps brut (fnCorpsBrut) : le corps est accumulé
// tranche par tranche dans corpsBrut et les champs sont extraits ici — même
// raison que pour /api/bibliotheque/sauver (voir commentaire plus haut).
// ---------------------------------------------------------------------

static void handleAnimation() {
    if (!garland.connected()) {
        envoyerErreur(409, "guirlande non connectée");
        return;
    }
    const fairy::DeviceInfo& infos = garland.deviceInfo();
    if (!infos.valid || infos.ledCount == 0 || infos.ledCount > fairy::MAX_STRING_LEDS) {
        envoyerErreur(409, "nombre de LED inconnu : attends la détection appareil");
        return;
    }
    if (corpsTropLong) {
        envoyerErreur(413, "corps trop volumineux");
        return;
    }

    // `fit` est un petit champ : copie + décodage. `images` reste une région
    // encodée (pointeur dans corpsBrut), décodée en place ensuite pour ne
    // pas recopier ~19 Ko.
    std::string fit, vitesseTexte;
    PlageUrlencodee plageImages;
    if (!plageUrlencodee(corpsBrut, "images", plageImages)) {
        envoyerErreur(400, "paramètre images manquant (hex RGB séparés par des virgules)");
        return;
    }
    champUrlencode(corpsBrut, "fit", fit);
    const bool stretch = (fit == "stretch");

    // Tempo optionnel (0-100, défaut 100 = valeur capturée de l'app officielle) :
    // porté par les trames D0 de la séquence d'animation.
    int vitesse = 100;
    if (champUrlencode(corpsBrut, "speed", vitesseTexte)) {
        vitesse = atoi(vitesseTexte.c_str());
        if (vitesse < 0 || vitesse > 100) {
            envoyerErreur(400, "speed doit valoir 0 à 100");
            return;
        }
    }

    const size_t finImages = decoderRegionUrlencode(corpsBrut, plageImages.debut, plageImages.fin);
    const char* images = corpsBrut.c_str() + plageImages.debut;
    const size_t longueurImages = finImages - plageImages.debut;

    // Parcours en place de la région décodée : les pièces ne sont jamais
    // recopiées dans un vector. Un POST de 8 images pèse ~19 Ko ; recopier
    // la liste épuise le tas de l'ESP32 (abort -> redémarrage).
    unsigned nbImages = 0;
    pourChaquePieceHex(images, longueurImages, [&nbImages](const char*, size_t) {
        nbImages++;
        return true;
    });
    if (nbImages < fairy::MIN_ANIMATION_FRAMES || nbImages > fairy::MAX_ANIMATION_FRAMES) {
        char msg[96];
        snprintf(msg, sizeof(msg), "il faut entre %u et %u images",
                 (unsigned)fairy::MIN_ANIMATION_FRAMES, (unsigned)fairy::MAX_ANIMATION_FRAMES);
        envoyerErreur(400, msg);
        return;
    }

    std::vector<std::vector<uint8_t>> frames;
    frames.reserve(nbImages);
    const char* message = nullptr;
    pourChaquePieceHex(images, longueurImages, [&](const char* piece, size_t len) {
        std::vector<uint8_t> diy;
        if (!pixelHexToDiy(piece, len, diy, message)) return false;
        std::vector<uint8_t> image = fairy::renderPattern(diy, infos.ledCount, stretch);
        if (image.empty()) {
            message = "image invalide pour ce nombre de LED";
            return false;
        }
        frames.push_back(std::move(image));
        return true;
    });
    if (message != nullptr) {
        envoyerErreur(400, message);
        return;
    }

    garland.uploadAnimation(frames, 0, (uint8_t)vitesse);
    Serial.printf("[anim] animation envoyée : %u image(s), fit=%s, tempo=%d\n",
                  nbImages, stretch ? "stretch" : "repeat", vitesse);
    char buf[128];
    snprintf(buf, sizeof(buf),
             "{\"ok\":true,\"images\":%u,\"leds\":%u}",
             (unsigned)frames.size(), (unsigned)infos.ledCount);
    envoyerJson(200, buf);
}

// Accumulateur brut commun aux routes POST volumineuses (/api/anim et
// /api/bibliotheque/sauver) : compose les tranches dans corpsBrut. Ne valide
// rien — chaque `fn` de route fait sa propre vérification.
static void fnCorpsBrut() {
    HTTPRaw& brut = server.raw();
    switch (brut.status) {
        case RAW_START:
            corpsBrut.clear();
            corpsTropLong = false;
            server.client().setTimeout(CORPS_TIMEOUT_MS);
            if (server.clientContentLength() > 0) {
                const size_t attendu =
                    (size_t)server.clientContentLength() < CORPS_MAX
                        ? (size_t)server.clientContentLength()
                        : CORPS_MAX;
                corpsBrut.reserve(attendu);
            }
            break;
        case RAW_WRITE:
            if (corpsTropLong) break;  // on draine sans accumuler
            corpsBrut.append(reinterpret_cast<const char*>(brut.buf), brut.currentSize);
            if (corpsBrut.size() > CORPS_MAX) {
                corpsTropLong = true;
                corpsBrut.clear();
            }
            break;
        case RAW_END:
            break;  // le framework rappelle fn ensuite
        case RAW_ABORTED:
            // Le framework ne rappelle jamais fn en abort : on répond ici.
            envoyerErreur(408, "corps incomplet");
            break;
    }
}

// POST /api/bibliotheque/sauver — nom, type (fixe|anim), images (hex,
// séparées par des virgules pour une animation), fit, speed (fixe et anim),
// et motion/bri pour un fixe. Enregistrer deux fois le même nom remplace
// l'élément.
//
// Le corps est déjà accumulé en mode brut (fnCorpsBrut) :
// on extrait les champs nous-mêmes depuis corpsBrut.
static void handleBibliothequeSauver() {
    if (corpsTropLong) {
        envoyerErreur(413, "corps trop volumineux");
        return;
    }

    // Petits champs : copie + décodage tout de suite. `images` est gardé en
    // région encodée (pointeurs dans corpsBrut) et décodée en place après,
    // pour ne pas recopier ~19 Ko.
    std::string nom, type, fit, motionTexte, vitesseTexte, briTexte;
    PlageUrlencodee plageImages;
    if (!champUrlencode(corpsBrut, "nom", nom) ||
        !champUrlencode(corpsBrut, "type", type) ||
        !plageUrlencodee(corpsBrut, "images", plageImages)) {
        envoyerErreur(400, "paramètres nom, type et images requis");
        return;
    }
    champUrlencode(corpsBrut, "fit", fit);
    const bool motionPresent = champUrlencode(corpsBrut, "motion", motionTexte);
    const bool vitessePresent = champUrlencode(corpsBrut, "speed", vitesseTexte);
    const bool briPresent = champUrlencode(corpsBrut, "bri", briTexte);

    // Dimensions de l'image d'origine (facultatif) : conservées dans le fichier
    // pour que la réédition recadre la grille comme à la création.
    std::string largeurTexte;
    std::string hauteurTexte;
    const bool largeurPresente = champUrlencode(corpsBrut, "largeur", largeurTexte);
    const bool hauteurPresente = champUrlencode(corpsBrut, "hauteur", hauteurTexte);
    unsigned largeurDemandee = largeurPresente ? (unsigned)atoi(largeurTexte.c_str()) : 0;
    unsigned hauteurDemandee = hauteurPresente ? (unsigned)atoi(hauteurTexte.c_str()) : 0;

    // Décodage en place de la région `images` : les champs extraits avant
    // sont déjà des copies, la région ne fait que raccourcir (%2C -> ','...).
    const size_t finImages = decoderRegionUrlencode(corpsBrut, plageImages.debut, plageImages.fin);
    const char* images = corpsBrut.c_str() + plageImages.debut;
    const size_t longueurImages = finImages - plageImages.debut;

    nom = sansEspacesBord(nom);
    std::string chemin, erreur;
    if (cheminBibliotheque(nom, chemin, erreur) != 0) {
        envoyerErreur(400, erreur.c_str());
        return;
    }
    if (type != "fixe" && type != "anim") {
        envoyerErreur(400, "type doit valoir fixe ou anim");
        return;
    }
    const bool anim = (type == "anim");

    // Parcours en place de la région décodée : les pièces ne sont jamais
    // recopiées dans un vector. Un POST de 8 images pèse ~19 Ko ; recopier
    // la liste épuise le tas de l'ESP32 (abort -> redémarrage).
    unsigned nbImages = 0;
    pourChaquePieceHex(images, longueurImages, [&nbImages](const char*, size_t) {
        nbImages++;
        return true;
    });
    if (anim) {
        if (nbImages < fairy::MIN_ANIMATION_FRAMES ||
            nbImages > fairy::MAX_ANIMATION_FRAMES) {
            char msg[96];
            snprintf(msg, sizeof(msg), "une animation demande entre %u et %u images",
                     (unsigned)fairy::MIN_ANIMATION_FRAMES, (unsigned)fairy::MAX_ANIMATION_FRAMES);
            envoyerErreur(400, msg);
            return;
        }
    } else if (nbImages != 1) {
        envoyerErreur(400, "un motif fixe demande exactement une image");
        return;
    }
    // Géométrie : dimensions facultatives (clients anciens et scripts de test
    // n'envoient rien, le fichier est alors marqué 0×0 et la liste ne les
    // renvoie pas). Si envoyées : chaque image doit mesurer exactement
    // largeur × hauteur × 6 caractères hexadécimaux et le total doit
    // correspondre au nombre d'images, virgules séparatrices comprises.
    const bool geometrieVerifiee = (largeurDemandee > 0 && hauteurDemandee > 0);
    if (geometrieVerifiee &&
        largeurDemandee * hauteurDemandee > (unsigned)fairy::MAX_STRING_LEDS) {
        envoyerErreur(400, "dimensions invalides (grille de la carte dépassée)");
        return;
    }

    // Chaque hexadécimal doit décoder en triplets RGB valides.
    const char* message = nullptr;
    const size_t hexParImage = geometrieVerifiee
        ? (size_t)largeurDemandee * hauteurDemandee * 6 : 0;
    pourChaquePieceHex(images, longueurImages, [&](const char* piece, size_t len) {
        if (geometrieVerifiee && len != hexParImage) {
            message = "dimensions incohérentes avec le contenu (largeur × hauteur × 6 hex par image)";
            return false;
        }
        std::vector<uint8_t> diy;
        if (!pixelHexToDiy(piece, len, diy, message)) return false;
        return true;
    });
    if (message != nullptr) {
        envoyerErreur(400, message);
        return;
    }
    if (geometrieVerifiee) {
        const size_t longueurAttendue =
            (size_t)nbImages * hexParImage + (nbImages > 1 ? nbImages - 1 : 0);
        if (longueurImages != longueurAttendue) {
            char msg[128];
            snprintf(msg, sizeof(msg), "contenu incohérent : %u image(s) de %u px",
                     (unsigned)nbImages,
                     (unsigned)(largeurDemandee * hauteurDemandee));
            envoyerErreur(400, msg);
            return;
        }
    }
    fit = sansEspacesBord(fit);
    if (!fit.empty() && fit != "repeat" && fit != "stretch") {
        envoyerErreur(400, "fit doit valoir repeat ou stretch");
        return;
    }

    int motion = 0;
    int vitesse = 100;
    int bri = 100;
    // Le tempo s'applique aux deux types ; motion et bri au fixe uniquement.
    if (vitessePresent) {
        vitesse = atoi(vitesseTexte.c_str());
        if (vitesse < 0 || vitesse > 100) { envoyerErreur(400, "speed doit valoir 0 à 100"); return; }
    }
    if (!anim) {
        if (motionPresent) {
            motion = atoi(motionTexte.c_str());
            if (motion < 0 || motion > 10) { envoyerErreur(400, "motion doit valoir 0 à 10"); return; }
        }
        if (briPresent) {
            bri = atoi(briTexte.c_str());
            if (bri < 0 || bri > 100) { envoyerErreur(400, "bri doit valoir 0 à 100"); return; }
        }
    }

    LittleFS.mkdir(BIBLIOTHEQUE_REP);  // idempotent : sans effet si déjà créé
    File f = LittleFS.open(chemin.c_str(), "w");
    if (!f) {
        envoyerErreur(500, "écriture impossible : LittleFS plein ?");
        return;
    }
    f.print("type: "); f.println(anim ? "anim" : "fixe");
    f.print("nom: "); f.println(nom.c_str());
    f.print("fit: "); f.println(fit.empty() ? "repeat" : fit.c_str());
    if (largeurDemandee > 0 && hauteurDemandee > 0) {
        f.print("largeur: "); f.println(largeurDemandee);
        f.print("hauteur: "); f.println(hauteurDemandee);
    }
    if (!anim) {
        f.print("motion: "); f.println(motion);
        f.print("speed: "); f.println(vitesse);
        f.print("bri: "); f.println(bri);
    } else {
        f.print("speed: "); f.println(vitesse);
    }
    // Les pièces sont relues en place depuis la région décodée, une par une.
    pourChaquePieceHex(images, longueurImages, [&f](const char* piece, size_t len) {
        f.print("img: ");
        f.write(reinterpret_cast<const uint8_t*>(piece), len);
        f.println();
        return true;
    });
    f.close();

    Serial.printf("[biblio] %s enregistré : %s (%u image(s), tas libre %u)\n",
                  anim ? "animation" : "motif", nom.c_str(), nbImages,
                  (unsigned)ESP.getFreeHeap());
    String reponse = "{\"ok\":true,\"nom\":\"";
    char nomEchappe[512];
    jsonEscape(nom.c_str(), nomEchappe, sizeof(nomEchappe));
    reponse += nomEchappe;
    reponse += "\"}";
    envoyerJson(200, reponse);
}

// Envoie à la guirlande l'élément de la bibliothèque porté par `nom`, via le
// même pipeline que /api/upload et /api/anim. 0 = ok ; sinon code HTTP et
// `erreur` renseigné. Partagé par la route « renvoyer » et le spectacle.
static int envoyerElementParNom(const std::string& nom, std::string& erreur,
                                std::string* nomLu = nullptr, bool* anim = nullptr) {
    std::string chemin;
    const int codeNom = cheminBibliotheque(nom, chemin, erreur);
    if (codeNom != 0) return codeNom;
    if (!LittleFS.exists(chemin.c_str())) { erreur = "élément inconnu"; return 404; }
    File f = LittleFS.open(chemin.c_str(), "r");
    if (!f) { erreur = "lecture impossible"; return 500; }
    if (f.size() > BIBLIOTHEQUE_FICHIER_MAX) {
        f.close();
        erreur = "fichier trop gros";
        return 400;
    }
    ElementBibliotheque el;
    if (!lireElement(f, el, erreur)) {
        f.close();
        return 400;
    }
    f.close();

    if (!garland.connected()) { erreur = "guirlande non connectée"; return 409; }
    const fairy::DeviceInfo& infos = garland.deviceInfo();
    if (!infos.valid || infos.ledCount == 0 || infos.ledCount > fairy::MAX_STRING_LEDS) {
        erreur = "nombre de LED inconnu : attends la détection appareil";
        return 409;
    }

    const bool stretch = (el.fit == "stretch");
    if (!el.anim) {
        std::vector<uint8_t> diy;
        const char* message = nullptr;
        if (!pixelHexToDiy(el.images[0].c_str(), el.images[0].size(), diy, message)) {
            erreur = message ? message : "image invalide";
            return 400;
        }
        std::vector<uint8_t> motif = fairy::renderPattern(diy, infos.ledCount, stretch);
        if (motif.empty()) { erreur = "motif invalide pour ce nombre de LED"; return 400; }
        garland.uploadPattern(motif, (uint8_t)el.motion, (uint8_t)el.vitesse, (uint8_t)el.bri, 0);
        Serial.printf("[biblio] renvoi motif fixe : %s\n", el.nom.c_str());
    } else {
        std::vector<std::vector<uint8_t>> frames;
        frames.reserve(el.images.size());
        for (const std::string& hex : el.images) {
            std::vector<uint8_t> diy;
            const char* message = nullptr;
            if (!pixelHexToDiy(hex.c_str(), hex.size(), diy, message)) {
                erreur = message ? message : "image invalide";
                return 400;
            }
            std::vector<uint8_t> image = fairy::renderPattern(diy, infos.ledCount, stretch);
            if (image.empty()) { erreur = "image invalide pour ce nombre de LED"; return 400; }
            frames.push_back(std::move(image));
        }
        garland.uploadAnimation(frames, 0, (uint8_t)el.vitesse);
        Serial.printf("[biblio] renvoi animation : %s (%u image(s), tempo %d)\n",
                      el.nom.c_str(), (unsigned)el.images.size(), el.vitesse);
    }
    if (nomLu) *nomLu = el.nom;
    if (anim) *anim = el.anim;
    return 0;
}

// POST /api/bibliotheque/envoyer — renvoie à la guirlande l'élément
// porté par `nom`, via le même pipeline que /api/upload et /api/anim.
static void handleBibliothequeEnvoyer() {
    if (!server.hasArg("nom")) {
        envoyerErreur(400, "paramètre nom manquant");
        return;
    }
    const std::string nom = sansEspacesBord(server.arg("nom").c_str());
    std::string erreur, nomLu;
    bool anim = false;
    const int code = envoyerElementParNom(nom, erreur, &nomLu, &anim);
    if (code != 0) {
        envoyerErreur(code, erreur.c_str());
        return;
    }
    String reponse = "{\"ok\":true,\"nom\":\"";
    char nomEchappe[512];
    jsonEscape(nomLu.c_str(), nomEchappe, sizeof(nomEchappe));
    reponse += nomEchappe;
    reponse += "\",\"type\":\"";
    reponse += anim ? "anim" : "fixe";
    reponse += "\"}";
    envoyerJson(200, reponse);
}

// POST /api/bibliotheque/supprimer — retire l'élément `nom` de la
// bibliothèque.
static void handleBibliothequeSupprimer() {
    if (!server.hasArg("nom")) {
        envoyerErreur(400, "paramètre nom manquant");
        return;
    }
    const std::string nom = sansEspacesBord(server.arg("nom").c_str());
    std::string chemin, erreur;
    if (cheminBibliotheque(nom, chemin, erreur) != 0) {
        envoyerErreur(400, erreur.c_str());
        return;
    }
    if (!LittleFS.exists(chemin.c_str())) {
        envoyerErreur(404, "élément inconnu");
        return;
    }
    if (!LittleFS.remove(chemin.c_str())) {
        envoyerErreur(500, "suppression impossible");
        return;
    }
    Serial.printf("[biblio] suppression : %s\n", nom.c_str());
    envoyerOk();
}

// ---------------------------------------------------------------------
// Spectacle : enchaînement de pas de la bibliothèque (motifs fixes et
// animations). C'est la carte qui joue, en boucle, chaque pas pendant sa
// durée : le téléphone peut s'éteindre entre deux pas.
//
// Le spectacle vit dans /spectacle.txt, une ligne par pas « nom;duree ».
// ---------------------------------------------------------------------

struct PasSpectacle {
    std::string nom;
    // Durée d'affichage d'un dessin, en centièmes de seconde (25 à 400, soit
    // 0,25 s à 4 s). Un quart de seconde est trop fin pour un entier de
    // secondes : d'où l'encodage en centièmes.
    int duree = 100; // 100 centièmes = 1 s
};

const char SPECTACLE_FICHIER[] = "/spectacle.txt";
const size_t SPECTACLE_PAS_MAX = 32;
const int SPECTACLE_DUREE_MIN = 25;  // 0,25 s par dessin
const int SPECTACLE_DUREE_MAX = 400; // 4 s par dessin

bool spectacleActif = false;
std::vector<PasSpectacle> spectaclePas;
size_t spectacleIdx = 0;
uint32_t spectacleProchainMs = 0;

// Un nom de pas doit aussi survivre aux séparateurs du fichier de spectacle.
static bool nomPasValide(const std::string& nom, std::string& erreur) {
    if (nom.empty()) { erreur = "nom manquant"; return false; }
    if (nom.size() > BIBLIOTHEQUE_NOM_MAX) { erreur = "nom trop long"; return false; }
    if (nom.find("..") != std::string::npos) { erreur = "nom invalide"; return false; }
    for (char c : nom) {
        if (c == '/' || c == '\\' || c == ';' || c == '|' || (unsigned char)c < 0x20) {
            erreur = "nom invalide";
            return false;
        }
    }
    return true;
}

// « nom;duree » -> true si la ligne est valide ; `erreur` renseigné sinon.
static bool lirePasSpectacle(const std::string& ligne, PasSpectacle& pas, std::string& erreur) {
    const size_t sep = ligne.rfind(';');
    if (sep == std::string::npos) { erreur = "ligne sans durée (nom;duree)"; return false; }
    pas.nom = sansEspacesBord(ligne.substr(0, sep));
    const std::string dureeTexte = sansEspacesBord(ligne.substr(sep + 1));
    if (dureeTexte.empty()) { erreur = "durée manquante"; return false; }
    // La durée voyage en centièmes de seconde (nom;duree en centièmes).
    int duree = atoi(dureeTexte.c_str());
    if (duree < SPECTACLE_DUREE_MIN || duree > SPECTACLE_DUREE_MAX) {
        erreur = "durée hors bornes (0,25 à 4 s par dessin)";
        return false;
    }
    pas.duree = duree;
    return nomPasValide(pas.nom, erreur);
}

// Lit /spectacle.txt dans `pas`. Fichier absent : false sans erreur (l'appelant
// décide — pour la lecture d'état, absent = spectacle vide).
static bool lireFichierSpectacle(std::vector<PasSpectacle>& pas, std::string& erreur) {
    pas.clear();
    File f = LittleFS.open(SPECTACLE_FICHIER, "r");
    if (!f) return false;
    String ligne;
    while (f.available() > 0) {
        ligne = f.readStringUntil('\n');
        std::string brut(ligne.c_str(), ligne.length());
        while (!brut.empty() && (brut.back() == '\r' || brut.back() == ' ' || brut.back() == '\t')) {
            brut.pop_back();
        }
        if (brut.empty() || brut[0] == '#') continue;
        PasSpectacle p;
        if (!lirePasSpectacle(brut, p, erreur)) { f.close(); return false; }
        if (pas.size() >= SPECTACLE_PAS_MAX) {
            f.close();
            erreur = "trop de pas (32 maximum)";
            return false;
        }
        pas.push_back(std::move(p));
    }
    f.close();
    return true;
}

static int ecrireFichierSpectacle(const std::vector<PasSpectacle>& pas) {
    File f = LittleFS.open(SPECTACLE_FICHIER, "w");
    if (!f) return 500;
    f.println("# spectacle : un pas par ligne — nom;duree en centièmes de seconde (25 à 400)");
    for (const PasSpectacle& p : pas) {
        f.print(p.nom.c_str());
        f.print(';');
        f.println(p.duree);
    }
    f.close();
    return 0;
}

// GET /api/spectacle — pas enregistrés et état d'exécution.
static void handleSpectacleGet() {
    std::vector<PasSpectacle> pas;
    std::string erreur;
    if (LittleFS.exists(SPECTACLE_FICHIER) && !lireFichierSpectacle(pas, erreur)) {
        envoyerErreur(400, erreur.c_str());
        return;
    }
    String reponse = "{\"ok\":true,\"actif\":";
    reponse += spectacleActif ? "true" : "false";
    reponse += ",\"etapes\":[";
    for (size_t i = 0; i < pas.size(); i++) {
        if (i) reponse += ",";
        char buf[640];
        char nomEchappe[512];
        jsonEscape(pas[i].nom.c_str(), nomEchappe, sizeof(nomEchappe));
        snprintf(buf, sizeof(buf), "{\"nom\":\"%s\",\"duree\":%d}", nomEchappe, pas[i].duree);
        reponse += buf;
    }
    reponse += "]}";
    envoyerJson(200, reponse);
}

// POST /api/spectacle — enregistre la liste : etapes=nom;duree|nom;duree.
// Liste vide = supprime le fichier.
static void handleSpectacleSauver() {
    if (!server.hasArg("etapes")) {
        envoyerErreur(400, "paramètre etapes manquant (nom;duree|nom;duree)");
        return;
    }
    const std::string brut = server.arg("etapes").c_str();
    std::vector<PasSpectacle> pas;
    if (!brut.empty()) {
        size_t debut = 0;
        while (true) {
            const size_t sep = brut.find('|', debut);
            const std::string piece =
                brut.substr(debut, sep == std::string::npos ? std::string::npos : sep - debut);
            if (!piece.empty()) {
                std::string erreur;
                PasSpectacle p;
                if (!lirePasSpectacle(piece, p, erreur)) {
                    envoyerErreur(400, erreur.c_str());
                    return;
                }
                std::string chemin;
                if (cheminBibliotheque(p.nom, chemin, erreur) != 0) {
                    envoyerErreur(400, erreur.c_str());
                    return;
                }
                if (!LittleFS.exists(chemin.c_str())) {
                    envoyerErreur(400, ("élément inconnu : " + p.nom).c_str());
                    return;
                }
                if (pas.size() >= SPECTACLE_PAS_MAX) {
                    envoyerErreur(400, "trop de pas (32 maximum)");
                    return;
                }
                pas.push_back(std::move(p));
            }
            if (sep == std::string::npos) break;
            debut = sep + 1;
        }
    }
    if (pas.empty()) {
        LittleFS.remove(SPECTACLE_FICHIER);
    } else if (ecrireFichierSpectacle(pas) != 0) {
        envoyerErreur(500, "écriture impossible");
        return;
    }
    char buf[64];
    snprintf(buf, sizeof(buf), "{\"ok\":true,\"pas\":%u}", (unsigned)pas.size());
    envoyerJson(200, buf);
}

// POST /api/spectacle/demarrer — lance l'enchaînement ; la carte joue seule.
static void handleSpectacleDemarrer() {
    if (!LittleFS.exists(SPECTACLE_FICHIER)) {
        envoyerErreur(404, "spectacle introuvable : enregistre d'abord un spectacle");
        return;
    }
    std::vector<PasSpectacle> pas;
    std::string erreur;
    if (!lireFichierSpectacle(pas, erreur)) {
        envoyerErreur(400, erreur.c_str());
        return;
    }
    if (pas.empty()) {
        envoyerErreur(400, "spectacle vide");
        return;
    }
    spectaclePas = std::move(pas);
    spectacleIdx = 0;
    spectacleProchainMs = 0; // premier pas immédiat (ou dès reconnexion)
    spectacleActif = true;
    Serial.printf("[spectacle] lancé : %u pas\n", (unsigned)spectaclePas.size());
    envoyerJson(200, "{\"ok\":true}");
}

// POST /api/spectacle/arreter — coupe l'enchaînement.
static void handleSpectacleArreter() {
    spectacleActif = false;
    Serial.println("[spectacle] arrêté");
    envoyerJson(200, "{\"ok\":true}");
}

// loop() : renvoie le pas courant quand sa durée est écoulée, la file BLE vide
// et la guirlande connectée. En pause sinon (déconnexion, OTA — le garde
// otaEnCours est dans loop()) : le spectacle reprend tout seul dès que la
// liaison est là.
static void spectaclePoll() {
    if (!spectacleActif || spectaclePas.empty()) return;
    if ((int32_t)(millis() - spectacleProchainMs) < 0) return;
    if (!garland.connected()) return;
    if (!garland.queueVide()) return;
    const PasSpectacle pas = spectaclePas[spectacleIdx]; // copie : l'envoi est asynchrone
    std::string erreur;
    const int code = envoyerElementParNom(pas.nom, erreur);
    if (code != 0) {
        Serial.printf("[spectacle] pas ignoré (%d) : %s\n", code, erreur.c_str());
    } else {
        Serial.printf("[spectacle] pas envoyé : %s (%d ms)\n", pas.nom.c_str(), pas.duree * 10);
    }
    spectacleIdx = (spectacleIdx + 1) % spectaclePas.size();
    // La durée est en centièmes de seconde : ×10 pour des millisecondes.
    spectacleProchainMs = millis() + (uint32_t)pas.duree * 10UL;
}

// ---------------------------------------------------------------------
// OTA
// ---------------------------------------------------------------------

// Résultat de la tentative OTA en cours : vrai seulement si tous les octets
// sont arrivés ET que Update.end() a validé l'image. On ne peut pas se fier
// à Update.isFinished() : avec une taille inconnue la partition réserve plus
// que le fichier, et un begin() raté laisse progress == size == 0 donc
// isFinished() == true alors que rien n'a été écrit.
static bool otaReussie = false;
// Instrumentation de mesure : le START erase toute la partition (plusieurs
// secondes de stall flash pendant que le cache est désactivé), et un upload
// avorte silencieusement si le flux data reste vide trop longtemps. Ces
// horodatages disent où ça casse sans avoir à deviner.
static unsigned long otaDebutMs = 0;
static bool otaPremierWrite = false;
static unsigned long otaDernierProg = 0;
static unsigned long otaDernierWriteMs = 0;
static unsigned long otaWriteMaxUs = 0;    // duree max d'un Update.write() : stall flash ou pas
static unsigned long otaWriteTotalUs = 0;
static unsigned long otaWriteCount = 0;
// Octets réellement acceptés par Update.write() (tamponnés ou vidés). Update
// bufferise dans un tampon de 4096 o et progress() ne compte que les secteurs
// déjà vidés sur la flash : au END les derniers octets (< 4096) restent donc
// tamponnés et absents de progress(). La troncature se détecte en comparant
// totalSize (reçu par le parser) à ce compteur (accepté par Update), pas à
// progress() qui sous-compte la queue tamponnée.
static unsigned long otaOctetsAcceptes = 0;
// Un upload OTA est en cours : on suspend le polling BLE pour laisser tout
// le radio/CPU à l'upload TCP (WiFi et BLE partagent le même radio 2,4 GHz).
static bool otaEnCours = false;
// Timeout de lecture des données pendant le parsing multipart. Le défaut du
// framework est de 5 s (HTTP_MAX_SEND_WAIT) : un trou de données plus long
// avorte l'upload (curl 52). Sur un lien WiFi partagé avec le radio BLE les
// trous sont fréquents, on élargit donc pour l'OTA. Posé via
// server.client().setTimeout() au START : le WebServer ne le repositionne
// qu'avant le parsing, pas pendant, donc la valeur tient tout l'upload.
static constexpr unsigned long OTA_UPLOAD_TIMEOUT_MS = 30000;

static void handleUpdateTermine() {
    if (otaReussie) {
        envoyerJson(200, "{\"ok\":true,\"reboot\":true}");
        Serial.println("[ota] mise à jour terminée, redémarrage…");
        delay(500);
        ESP.restart();
    } else {
        envoyerErreur(500, "écriture OTA incomplète");
    }
}

static void handleUpdateData() {
    HTTPUpload& upload = server.upload();
    if (upload.status == UPLOAD_FILE_START) {
        otaReussie = false;
        otaEnCours = true;
        otaPremierWrite = false;
        otaDernierProg = 0;
        otaDebutMs = millis();
        otaWriteMaxUs = 0;
        otaWriteTotalUs = 0;
        otaWriteCount = 0;
        otaOctetsAcceptes = 0;
        // Libère le radio pour l'upload : coupe le scan ET la connexion BLE
        // (tâche hôte) et élargit le timeout de données du parser (défaut 5 s
        // trop court). La machine à états repartira en backoff après l'upload.
        garland.muteRadioForOta();
        server.client().setTimeout(OTA_UPLOAD_TIMEOUT_MS);
        // totalSize vaut toujours 0 au START : on réserve le slot OTA inactif
        // entier (UPDATE_SIZE_UNKNOWN) ; le fichier doit simplement y tenir.
        bool ok = Update.begin(UPDATE_SIZE_UNKNOWN);
        Serial.printf("[ota] begin() %s en %lums (wifi %d)\n",
                      ok ? "ok" : "ECHEC", millis() - otaDebutMs, WiFi.status());
        if (!ok) Update.printError(Serial);
    } else if (upload.status == UPLOAD_FILE_WRITE) {
        if (!otaPremierWrite) {
            otaPremierWrite = true;
            Serial.printf("[ota] premier WRITE a %lums\n", millis() - otaDebutMs);
        }
        otaDernierWriteMs = millis();
        unsigned long wDebutUs = micros();
        bool wOk = (Update.write(upload.buf, upload.currentSize) == upload.currentSize);
        if (wOk) otaOctetsAcceptes += upload.currentSize;
        unsigned long wUs = micros() - wDebutUs;
        if (!wOk) Update.printError(Serial);
        otaWriteCount++;
        otaWriteTotalUs += wUs;
        if (wUs > otaWriteMaxUs) otaWriteMaxUs = wUs;
        if ((Update.progress() >> 16) != (otaDernierProg >> 16)) {
            otaDernierProg = Update.progress();
            Serial.printf("[ota] %lu/%lu octets (%lums, t=%lu, rssi %d)\n",
                          Update.progress(), Update.size(), millis() - otaDebutMs, millis(), WiFi.RSSI());
        }
    } else if (upload.status == UPLOAD_FILE_END) {
        // Au END, totalSize est la taille réelle du fichier reçu.
        if ((unsigned long)upload.totalSize != otaOctetsAcceptes) {
            Serial.printf("[ota] image tronquée : %lu acceptés / %u reçus\n",
                          otaOctetsAcceptes, (unsigned)upload.totalSize);
        } else if (!Update.end(true)) {
            Update.printError(Serial);
            Serial.printf("[ota] end() échoue a %lums\n", millis() - otaDebutMs);
        } else {
            otaReussie = true;
            Serial.printf("[ota] terminé : %u octets en %lums\n",
                          (unsigned)upload.totalSize, millis() - otaDebutMs);
        }
        otaEnCours = false;
    } else if (upload.status == UPLOAD_FILE_ABORTED) {
        // Le framework ferme la connexion sans réponse après un abort : le
        // client reçoit une réponse vide (curl code 52). Tracer l'état avant
        // que la connexion ne disparaisse.
        // Elapsed reel depuis le dernier WRITE : < 5s = TCP mort brutalement
        // (chemin !connected()), ~5s = timeout de donnees du parser.
        Serial.printf("[ota] ABORT a %lu octets, wifi %d, rssi %d, dernier WRITE il y a %lums (%lums apres debut, t0=%lu)\n",
                      Update.progress(), WiFi.status(), WiFi.RSSI(), millis() - otaDernierWriteMs,
                      millis() - otaDebutMs, otaDebutMs);
        Serial.printf("[ota] write max %lums (moy %lums sur %lu writes)\n",
                      otaWriteMaxUs / 1000, otaWriteCount ? otaWriteTotalUs / otaWriteCount / 1000 : 0, otaWriteCount);
        otaEnCours = false;
        Update.abort();
    }
    delay(1); // laisse respirer WiFi et watchdog
    yield();
}

// OTA du système de fichiers : l'image LittleFS est écrite en brut dans la
// partition « spiffs ». Démontage obligatoire avant, on écrase la partition.
static bool otaFsReussie = false;
// Réutilise les horodatages d'OTA : un seul upload à la fois (serveur mono-client).

static void handleUpdateFsTermine() {
    if (otaFsReussie) {
        envoyerJson(200, "{\"ok\":true,\"reboot\":true}");
        Serial.println("[ota-fs] filesystem mis à jour, redémarrage…");
        delay(500);
        ESP.restart();
    } else {
        envoyerErreur(500, "écriture OTA du filesystem incomplète");
    }
}

static void handleUpdateFsData() {
    HTTPUpload& upload = server.upload();
    if (upload.status == UPLOAD_FILE_START) {
        otaFsReussie = false;
        otaEnCours = true;
        otaPremierWrite = false;
        otaDernierProg = 0;
        otaDebutMs = millis();
        otaWriteMaxUs = 0;
        otaWriteTotalUs = 0;
        otaWriteCount = 0;
        otaOctetsAcceptes = 0;
        // Libère le radio pour l'upload : coupe le scan ET la connexion BLE
        // (tâche hôte) et élargit le timeout de données du parser (défaut 5 s
        // trop court). La machine à états repartira en backoff après l'upload.
        garland.muteRadioForOta();
        server.client().setTimeout(OTA_UPLOAD_TIMEOUT_MS);
        LittleFS.end(); // démonte avant d'écraser la partition à l'état brut
        bool ok = Update.begin(UPDATE_SIZE_UNKNOWN, U_SPIFFS);
        Serial.printf("[ota-fs] begin() %s en %lums (wifi %d)\n",
                      ok ? "ok" : "ECHEC", millis() - otaDebutMs, WiFi.status());
        if (!ok) Update.printError(Serial);
    } else if (upload.status == UPLOAD_FILE_WRITE) {
        if (!otaPremierWrite) {
            otaPremierWrite = true;
            Serial.printf("[ota-fs] premier WRITE a %lums\n", millis() - otaDebutMs);
        }
        otaDernierWriteMs = millis();
        unsigned long wDebutUs = micros();
        bool wOk = (Update.write(upload.buf, upload.currentSize) == upload.currentSize);
        if (wOk) otaOctetsAcceptes += upload.currentSize;
        unsigned long wUs = micros() - wDebutUs;
        if (!wOk) Update.printError(Serial);
        otaWriteCount++;
        otaWriteTotalUs += wUs;
        if (wUs > otaWriteMaxUs) otaWriteMaxUs = wUs;
        if ((Update.progress() >> 16) != (otaDernierProg >> 16)) {
            otaDernierProg = Update.progress();
            Serial.printf("[ota-fs] %lu/%lu octets (%lums, t=%lu, rssi %d)\n",
                          Update.progress(), Update.size(), millis() - otaDebutMs, millis(), WiFi.RSSI());
        }
    } else if (upload.status == UPLOAD_FILE_END) {
        if ((unsigned long)upload.totalSize != otaOctetsAcceptes) {
            Serial.printf("[ota-fs] image tronquee : %lu acceptes / %u recus\n",
                          otaOctetsAcceptes, (unsigned)upload.totalSize);
        } else if (!Update.end(true)) {
            Update.printError(Serial);
            Serial.printf("[ota-fs] end() echoue a %lums\n", millis() - otaDebutMs);
        } else {
            otaFsReussie = true;
            Serial.printf("[ota-fs] terminé : %u octets en %lums\n",
                          (unsigned)upload.totalSize, millis() - otaDebutMs);
        }
        otaEnCours = false;
    } else if (upload.status == UPLOAD_FILE_ABORTED) {
        Serial.printf("[ota-fs] ABORT a %lu octets, wifi %d, rssi %d, dernier WRITE il y a %lums (%lums apres debut, t0=%lu)\n",
                      Update.progress(), WiFi.status(), WiFi.RSSI(), millis() - otaDernierWriteMs,
                      millis() - otaDebutMs, otaDebutMs);
        Serial.printf("[ota-fs] write max %lums (moy %lums sur %lu writes)\n",
                      otaWriteMaxUs / 1000, otaWriteCount ? otaWriteTotalUs / otaWriteCount / 1000 : 0, otaWriteCount);
        otaEnCours = false;
        Update.abort();
    }
    delay(1); // laisse respirer WiFi et watchdog
    yield();
}

// ---------------------------------------------------------------------
// Interface web
// ---------------------------------------------------------------------

static void handleIndex() {
    File f = LittleFS.open("/index.html", "r");
    if (!f) {
        server.send(404, "text/plain; charset=utf-8",
                    "Interface absente : grave le système de fichiers "
                    "(pio run -t uploadfs)");
        return;
    }
    server.streamFile(f, "text/html; charset=utf-8");
    f.close();
}

// ---------------------------------------------------------------------
// Setup / loop
// ---------------------------------------------------------------------

void setup() {
    Serial.begin(115200);
    delay(300);
    Serial.println("\n[hellofairy] démarrage");

    if (!LittleFS.begin(true)) {
        Serial.println("[fs] échec de montage LittleFS");
    }
    LittleFS.mkdir(BIBLIOTHEQUE_REP);  // dossier de la bibliothèque (déjà créé : sans effet)

    wifiDemarrage();

    // mDNS : http://hellofairy.local sur le réseau domestique.
    if (MDNS.begin(DEVICE_NAME)) {
        MDNS.addService("http", "tcp", 80);
    } else {
        Serial.println("[mdns] indisponible : utilise l'IP affichée ci-dessus");
    }

    // BLE : le scan tourne en tâche de fond, non bloquant.
    garland.begin();

    server.on("/", HTTP_GET, handleIndex);
    server.on("/api/state", HTTP_GET, handleState);
    server.on("/api/info", HTTP_GET, handleInfo);
    server.on("/api/scan", HTTP_GET, handleScanDebug);
    server.on("/api/power", HTTP_GET, handlePower);
    server.on("/api/color", HTTP_GET, handleColor);
    server.on("/api/preset", HTTP_GET, handlePreset);
    server.on("/api/speed", HTTP_GET, handleSpeed);
    server.on("/api/upload", HTTP_POST, handleUpload);
    server.on("/api/anim", HTTP_POST, handleAnimation, fnCorpsBrut);
    server.on("/api/bibliotheque", HTTP_GET, handleBibliothequeListe);
    server.on("/api/bibliotheque/lire", HTTP_GET, handleBibliothequeLire);
    server.on("/api/bibliotheque/sauver", HTTP_POST, handleBibliothequeSauver, fnCorpsBrut);
    server.on("/api/bibliotheque/envoyer", HTTP_POST, handleBibliothequeEnvoyer);
    server.on("/api/bibliotheque/supprimer", HTTP_POST, handleBibliothequeSupprimer);
    server.on("/api/spectacle", HTTP_GET, handleSpectacleGet);
    server.on("/api/spectacle", HTTP_POST, handleSpectacleSauver);
    server.on("/api/spectacle/demarrer", HTTP_POST, handleSpectacleDemarrer);
    server.on("/api/spectacle/arreter", HTTP_POST, handleSpectacleArreter);
    server.on("/api/update", HTTP_POST, handleUpdateTermine, handleUpdateData);
    server.on("/api/updatefs", HTTP_POST, handleUpdateFsTermine, handleUpdateFsData);
    server.onNotFound([]() { envoyerErreur(404, "route inconnue"); });
    server.begin();

    Serial.println("[http] serveur démarré");
}

void loop() {
    wifiPoll();
    // Pendant un upload OTA on laisse tout le radio/CPU au transfert TCP :
    // WiFi et BLE partagent le même radio 2,4 GHz sur l'ESP32.
    if (!otaEnCours) {
        spectaclePoll();
        garland.poll();
    }
    // Un corps de requête trop gros peut épuiser le tas pendant le
    // parsing du framework : exception attrapée ici plutôt que
    // abort() -> std::terminate -> redémarrage de la carte.
    try {
        server.handleClient();
    } catch (const std::exception& e) {
        Serial.printf("[http] exception pendant une requête : %s\n", e.what());
    } catch (...) {
        Serial.println("[http] exception inconnue pendant une requête");
    }
    delay(2);
}