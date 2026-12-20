// =====================================================================
// Implémentation de la couche BLE (voir fairy_ble.h pour le contrat).
//
// Les callbacks NimBLE tournent dans la tâche « host » : elles ne font
// que poser des drapeaux ou copier des notifications dans un ring buffer.
// Tout le reste (découverte des services, écritures, backoff, accusés)
// s'exécute dans poll(), appelé depuis loop().
// =====================================================================

#include "fairy_ble.h"

#include <Arduino.h>

#include <cstdio>
#include <cstring>
#include <strings.h>

#include "fairy_config.h"

// Intervalle entre deux commandes standards (ms). La garland encaisse mal
// les rafales ; les séquences DIY passent par leurs délais propres.
static constexpr uint32_t GAP_COMMANDE_MS = 100;

// Délais prescrits avant/après les demandes d'infos appareil (ms).
static constexpr uint32_t DELAI_AVANT_INFOS_LEGACY = 600;
static constexpr uint32_t DELAI_AVANT_INFOS_CAPTUREES = 400;

// ---------------------------------------------------------------------
// Callbacks NimBLE : contexte tâche host, travail minimal uniquement.
// ---------------------------------------------------------------------

class FairyScanCallbacks : public NimBLEScanCallbacks {
    void onResult(const NimBLEAdvertisedDevice* dev) override {
        garland.handleScanResult(dev);
    }
};

class FairyClientCallbacks : public NimBLEClientCallbacks {
    void onConnect(NimBLEClient* pClient) override {
        garland.handleConnected();
    }
    void onConnectFail(NimBLEClient* pClient, int reason) override {
        garland.handleConnectFail(reason);
    }
    void onDisconnect(NimBLEClient* pClient, int reason) override {
        garland.handleDisconnected(reason);
    }
};

static FairyScanCallbacks s_scanCallbacks;
static FairyClientCallbacks s_clientCallbacks;

// Instance unique du contrôleur.
FairyBle garland;

// ---------------------------------------------------------------------
// Cycle de vie
// ---------------------------------------------------------------------

void FairyBle::begin() {
    if (!NimBLEDevice::isInitialized()) {
        NimBLEDevice::init(DEVICE_NAME);
    }
    // Portée TX au maximum (+9 dBm) : la guirlande est souvent loin du contrôleur.
    NimBLEDevice::setPowerLevel(ESP_PWR_LVL_P9);

    if (!m_client) m_client = NimBLEDevice::createClient();
    // deleteCallbacks=false : les callbacks statiques ci-dessus survivent.
    m_client->setClientCallbacks(&s_clientCallbacks, false);
    // Le client survit aux déconnexions : on le réutilise à la reconnexion.
    m_client->setSelfDelete(false, false);

    if (!m_scan) m_scan = NimBLEDevice::getScan();
    m_scan->setScanCallbacks(&s_scanCallbacks, false);
    // Scan actif : récupère aussi les scan responses (souvent là où est
    // le nom, parfois le service UUID).
    m_scan->setActiveScan(true);

    startScan();
}

void FairyBle::poll() {
    switch (m_state) {
        case BleState::Scanning: pollScanning(); break;
        case BleState::Connecting: pollConnecting(); break;
        case BleState::Ready: pollReady(); break;
        case BleState::Backoff: pollBackoff(); break;
        default: break;
    }
}

bool FairyBle::connected() const {
    return m_state == BleState::Ready && m_client && m_client->isConnected();
}

const char* stateName(BleState state) {
    switch (state) {
        case BleState::Idle: return "inactif";
        case BleState::Scanning: return "recherche";
        case BleState::Connecting: return "connexion";
        case BleState::Ready: return "prêt";
        case BleState::Backoff: return "attente";
    }
    return "?";
}

// ---------------------------------------------------------------------
// Callbacks (posent des drapeaux, consommés par poll())
// ---------------------------------------------------------------------

void FairyBle::handleScanResult(const NimBLEAdvertisedDevice* dev) {
    if (m_state != BleState::Scanning || m_scanFound) return;

    const std::string name = dev->getName();
    const NimBLEAddress addr = dev->getAddress();

#if SCAN_DEBUG
    Serial.printf("[scan] %s | %s | %d dBm\n",
                  name.empty() ? "(sans nom)" : name.c_str(),
                  addr.toString().c_str(), dev->getRSSI());
#endif
    recordScan(name.c_str(), addr.toString().c_str(), dev->getRSSI());

    // MAC fixe si configurée, sinon préfixe de nom « Hello Fairy-XXXX »
    // ou service UUID de la guirlande (repli pour les OEM rebrandés).
    if (FAIRY_MAC[0] != '\0') {
        if (strcasecmp(FAIRY_MAC, addr.toString().c_str()) != 0) return;
    } else {
        const std::string prefix(FAIRY_NAME_PREFIX);
        const bool nomOk = name.size() >= prefix.size() &&
            strncasecmp(name.c_str(), prefix.c_str(), prefix.size()) == 0;
        const bool serviceOk =
            dev->isAdvertisingService(NimBLEUUID(fairy::SERVICE_UUID));
        if (!nomOk && !serviceOk) return;
    }

    m_targetAddr = addr;
    m_targetValid = true;
    m_scanFound = true;
    Serial.printf("[fairy] guirlande trouvée : %s (%s)\n",
                  name.empty() ? "(sans nom)" : name.c_str(),
                  addr.toString().c_str());
}

// ---------------------------------------------------------------------
// Debug scan : journal des appareils observés (GET /api/scan)
// ---------------------------------------------------------------------

void FairyBle::recordScan(const char* name, const char* mac, int8_t rssi) {
    ScanEntry& e = m_scanLog[m_scanLogHead % SCAN_LOG_SLOTS];
    strncpy(e.name, name ? name : "", sizeof(e.name) - 1);
    e.name[sizeof(e.name) - 1] = '\0';
    strncpy(e.mac, mac ? mac : "", sizeof(e.mac) - 1);
    e.mac[sizeof(e.mac) - 1] = '\0';
    e.rssi = rssi;
    e.atMs = millis();
    m_scanLogHead++;
    m_scanSeen++;
}

size_t FairyBle::scanLogRecent(ScanEntry* out, size_t max) const {
    if (max > SCAN_LOG_SLOTS) max = SCAN_LOG_SLOTS;
    const uint32_t head = m_scanLogHead;
    size_t n = 0;
    for (uint32_t i = head; i > 0 && n < max; i--) {
        out[n++] = m_scanLog[(i - 1) % SCAN_LOG_SLOTS];
    }
    return n;
}

void FairyBle::handleConnected() { m_connectedFlag = true; }

void FairyBle::handleConnectFail(int reason) {
    m_connectFailReason = reason;
    m_connectFailFlag = true;
}

void FairyBle::handleDisconnected(int reason) {
    m_disconnectReason = reason;
    m_disconnectedFlag = true;
}

// ---------------------------------------------------------------------
// Transitions d'état
// ---------------------------------------------------------------------

void FairyBle::setState(BleState state) {
    if (m_state == state) return;
    m_state = state;
    if (onState) onState(state);
}

void FairyBle::startScan() {
    m_scanCycles++;
    m_scanFound = false;
    m_targetValid = false;
    m_scan->clearResults();
    m_scan->start(BLE_SCAN_SECONDS * 1000);
    setState(BleState::Scanning);
    Serial.printf("[fairy] recherche de « %s » pendant %u s\n",
                  FAIRY_NAME_PREFIX, BLE_SCAN_SECONDS);
}

void FairyBle::stopScan() {
    // Coupe le scan NimBLE en cours : il tourne en tâche hôte et pèse sur le
    // radio 2,4 GHz partagé avec WiFi. pollScanning() détectera l'arrêt et
    // repartira en backoff à la prochaine itération de poll(). Sans effet si
    // aucun scan ne tourne.
    if (m_scan && m_scan->isScanning()) {
        m_scan->stop();
    }
}

void FairyBle::muteRadioForOta() {
    // Stoppe TOUTES les activités radio BLE pendant un upload OTA. Le scan et
    // la connexion NimBLE tournent tous deux en tâche hôte, indépendamment de
    // poll() : stopper poll() ne suffit pas. On coupe le scan, on déconnecte
    // le client (une connexion en cours d'établissement comprise), puis on
    // repasse la machine à états en backoff avec une échéance déjà dépassée :
    // dès que poll() reprendra (fin d'upload), pollBackoff() relancera la
    // découverte immédiatement.
    stopScan();
    if (m_client) {
        m_client->disconnect();
    }
    clearQueue();
    m_writeChar = nullptr;
    m_notifyChar = nullptr;
    m_connectedFlag = false;
    m_connectFailFlag = false;
    m_disconnectedFlag = false;
    m_backoffMs = BLE_RECONNECT_MIN_MS;
    m_backoffDeadlineMs = millis(); // échéance passée → redémarrage immédiat
    setState(BleState::Backoff);
    Serial.println("[fairy] radio muet pendant l'OTA (scan + connexion coupés)");
}

void FairyBle::startConnecting() {
    m_connectedFlag = false;
    m_connectFailFlag = false;
    setState(BleState::Connecting);
    Serial.printf("[fairy] connexion à %s…\n", m_targetAddr.toString().c_str());
    // autoConnect=false, selfDelete=false, exchangeMTU=true : le MTU est
    // négocié ici, indispensable pour les paquets DA > 23 octets.
    if (!m_client->connect(m_targetAddr, false, false, true)) {
        enterBackoff("connexion refusée immédiatement");
    }
}

void FairyBle::setupAfterConnect() {
    NimBLERemoteService* service = m_client->getService(fairy::SERVICE_UUID);
    if (!service) {
        m_client->disconnect();
        enterBackoff("service Fairy introuvable");
        return;
    }
    m_writeChar = service->getCharacteristic(fairy::CHAR_WRITE_UUID);
    m_notifyChar = service->getCharacteristic(fairy::CHAR_NOTIFY_UUID);
    if (!m_writeChar || !m_notifyChar) {
        m_client->disconnect();
        enterBackoff("caractéristiques introuvables");
        return;
    }

    // Abonnement aux notifications : accusés + trames d'état.
    if (!m_notifyChar->subscribe(true,
            [this](NimBLERemoteCharacteristic*, uint8_t* data, size_t len, bool) {
                pushNotify(data, len);
            },
            true)) {
        m_client->disconnect();
        enterBackoff("abonnement notify échoué");
        return;
    }

    const uint16_t mtu = m_client->getMTU();
    // Un cadre DA complet fait DA_FRAME_BYTES (242) ; l'ATT ajoute 3 octets.
    if (mtu > 0 && mtu < (uint16_t)(fairy::DA_FRAME_BYTES + 3)) {
        Serial.printf("[fairy] MTU %u < %u : upload DIY bridé\n",
                      (unsigned)mtu, (unsigned)(fairy::DA_FRAME_BYTES + 3));
    }

    // Réinitialisation de l'état local puis demandes d'infos et d'état.
    m_status = fairy::FairyStatus{};
    m_info = fairy::DeviceInfo{};
    clearQueue();
    m_backoffMs = 0; // une connexion réussie remet le backoff à zéro
    m_ackDeadlineMs = 0;
    m_ackMisses = 0;
    m_lastRefreshMs = millis();
    setState(BleState::Ready);

    enqueue(fairy::buildDeviceInfoRequestLegacy(), DELAI_AVANT_INFOS_LEGACY, false);
    enqueue(fairy::buildDeviceInfoRequestCaptured(), DELAI_AVANT_INFOS_CAPTUREES, false);
    enqueue(fairy::buildStatusRequest(), GAP_COMMANDE_MS, true);

    Serial.printf("[fairy] connecté, MTU %u, découverte terminée\n", (unsigned)mtu);
}

void FairyBle::enterBackoff(const char* reason) {
    clearQueue();
    if (m_backoffMs == 0) {
        m_backoffMs = BLE_RECONNECT_MIN_MS;
    } else {
        m_backoffMs *= 2;
        if (m_backoffMs > BLE_RECONNECT_MAX_MS) m_backoffMs = BLE_RECONNECT_MAX_MS;
    }
    m_backoffDeadlineMs = millis() + m_backoffMs;
    setState(BleState::Backoff);
    Serial.printf("[fairy] %s — nouvel essai dans %u s\n",
                  reason, (unsigned)(m_backoffMs / 1000));
}

// ---------------------------------------------------------------------
// poll() par état
// ---------------------------------------------------------------------

void FairyBle::pollScanning() {
    if (m_scanFound) {
        m_scan->stop();
        if (m_targetValid) {
            startConnecting();
        } else {
            enterBackoff("cible perdue");
        }
        return;
    }
    if (!m_scan->isScanning()) {
        enterBackoff("aucune guirlande trouvée");
    }
}

void FairyBle::pollConnecting() {
    if (m_connectFailFlag) {
        m_connectFailFlag = false;
        char raison[64];
        snprintf(raison, sizeof(raison), "connexion refusée (raison %d)",
                 m_connectFailReason);
        enterBackoff(raison);
        return;
    }
    if (m_connectedFlag) {
        m_connectedFlag = false;
        setupAfterConnect();
    }
}

void FairyBle::pollReady() {
    if (m_disconnectedFlag) {
        m_disconnectedFlag = false;
        char raison[64];
        snprintf(raison, sizeof(raison), "déconnexion (raison %d)",
                 m_disconnectReason);
        clearQueue();
        m_writeChar = nullptr;
        m_notifyChar = nullptr;
        enterBackoff(raison);
        return;
    }
    if (!m_client->isConnected()) {
        // File de secours : l'événement NimBLE n'est pas arrivé.
        clearQueue();
        m_writeChar = nullptr;
        m_notifyChar = nullptr;
        enterBackoff("lien perdu sans événement");
        return;
    }

    drainNotifications();

    // Rafraîchissement périodique de l'état, jamais pendant une séquence.
    if (m_queue.empty() &&
        (int32_t)(millis() - m_lastRefreshMs) >= (int32_t)STATUS_REFRESH_MS) {
        m_lastRefreshMs = millis();
        enqueue(fairy::buildStatusRequest(), GAP_COMMANDE_MS, true);
    }

    // Watchdog des accusés de réception : deux manquants d'affilée = lien mort.
    if (m_ackDeadlineMs != 0 && (int32_t)(millis() - m_ackDeadlineMs) >= 0) {
        m_ackDeadlineMs = 0;
        m_ackMisses++;
        if (m_ackMisses >= 2) {
            m_ackMisses = 0;
            Serial.println("[fairy] 2 accusés manquants : lien suspect, reconnexion");
            m_client->disconnect(); // handleDisconnected prendra le relais
            return;
        }
        Serial.println("[fairy] accusé de réception manquant");
    }

    sendQueue();
}

void FairyBle::pollBackoff() {
    if ((int32_t)(millis() - m_backoffDeadlineMs) >= 0) {
        startScan();
    }
}

// ---------------------------------------------------------------------
// File d'attente
// ---------------------------------------------------------------------

void FairyBle::enqueue(std::vector<uint8_t> frame, uint32_t delayMs, bool expectsAck) {
    if (frame.empty()) return;
    m_queue.push_back(QueueItem{std::move(frame), delayMs, expectsAck});
}

void FairyBle::sendQueue() {
    if (m_queue.empty()) return;
    if ((int32_t)(millis() - m_nextSendMs) < 0) return; // attente avant l'envoi
    if (!m_writeChar) return;

    QueueItem item = std::move(m_queue.front());
    m_queue.pop_front();

    if (!m_writeChar->writeValue(item.frame.data(), item.frame.size(), false)) {
        Serial.println("[fairy] échec d'écriture BLE");
        return; // la surveillance du lien prendra le relais
    }
    Serial.printf("[fairy] TX %s\n", fairy::toHex(item.frame).c_str());
    if (item.expectsAck) {
        m_ackDeadlineMs = millis() + ACK_TIMEOUT_MS;
    }
    m_nextSendMs = millis() + (item.delayMs ? item.delayMs : GAP_COMMANDE_MS);
}

void FairyBle::clearQueue() {
    m_queue.clear();
    m_nextSendMs = 0;
}

// ---------------------------------------------------------------------
// Ring buffer des notifications (SPSC : écrivain = tâche NimBLE,
// lecteur = poll).
// ---------------------------------------------------------------------

void FairyBle::pushNotify(const uint8_t* data, size_t len) {
    const uint32_t tete = m_ringHead;
    if (tete - m_ringTail >= NOTIFY_SLOTS) {
        m_dropped++; // le lecteur ne suit pas : on perd la trame, pas la vie
        return;
    }
    if (len > NOTIFY_SLOT_SIZE) len = NOTIFY_SLOT_SIZE;
    memcpy(m_notifyRing[tete % NOTIFY_SLOTS], data, len);
    m_notifyLens[tete % NOTIFY_SLOTS] = (uint16_t)len;
    m_ringHead = tete + 1;
}

size_t FairyBle::popNotify(uint8_t* out) {
    const uint32_t queue = m_ringTail;
    if (queue == m_ringHead) return 0;
    const size_t len = m_notifyLens[queue % NOTIFY_SLOTS];
    memcpy(out, m_notifyRing[queue % NOTIFY_SLOTS], len);
    m_ringTail = queue + 1;
    return len;
}

void FairyBle::drainNotifications() {
    uint8_t tampon[NOTIFY_SLOT_SIZE];
    size_t len;
    while ((len = popNotify(tampon)) > 0) {
        handleNotifyFrame(tampon, len);
    }
}

void FairyBle::handleNotifyFrame(const uint8_t* data, size_t len) {
    // Trame d'infos appareil : AA 00 … (pas un accusé de réception).
    if (len >= 2 && data[0] == 0xAA && data[1] == 0x00) {
        fairy::DeviceInfo infos;
        if (fairy::parseDeviceInfo(data, len, infos)) {
            m_info = infos;
            m_ackDeadlineMs = 0;
            m_ackMisses = 0;
            Serial.printf("[fairy] appareil : modèle %s, fw %s, %u LED, diy_type %u, %u×%u\n",
                          infos.model.c_str(), infos.firmware.c_str(),
                          (unsigned)infos.ledCount, (unsigned)infos.diyType,
                          (unsigned)infos.rows, (unsigned)infos.columns);
            if (onDeviceInfo) onDeviceInfo(m_info);
        } else {
            Serial.printf("[fairy] trame d'infos illisible : %s\n",
                          fairy::toHex(data, len).c_str());
        }
        return;
    }

    fairy::FairyStatus etat;
    if (fairy::parseNotify(data, len, etat)) {
        // Toute trame valide (accusé ou état) prouve que le lien vit.
        m_ackDeadlineMs = 0;
        m_ackMisses = 0;
        if (etat.isAck) {
            Serial.printf("[fairy] accusé cmd %02X\n", (unsigned)etat.ackCmd);
            if (onAck) onAck(etat.ackCmd);
            return;
        }
        m_status = etat;
        if (!etat.checksumOk) {
            Serial.println("[fairy] avertissement : checksum d'état invalide");
        }
        if (etat.mode == fairy::MODE_COLOR) {
            Serial.printf("[fairy] état : %s couleur h=%u s=%u v=%u\n",
                          etat.power ? "on" : "off", (unsigned)etat.hue,
                          (unsigned)etat.sat, (unsigned)etat.bri);
        } else {
            Serial.printf("[fairy] état : %s preset %u bri=%u\n",
                          etat.power ? "on" : "off", (unsigned)etat.preset,
                          (unsigned)etat.presetBri);
        }
        if (onStatus) onStatus(m_status);
    } else {
        Serial.printf("[fairy] notification illisible : %s\n",
                      fairy::toHex(data, len).c_str());
    }
}

// ---------------------------------------------------------------------
// Commandes publiques (mises en file, ignorées si non connecté)
// ---------------------------------------------------------------------

void FairyBle::power(bool on) {
    if (!connected()) {
        Serial.println("[fairy] commande ignorée : non connecté");
        return;
    }
    enqueue(fairy::buildPower(on), GAP_COMMANDE_MS, true);
}

void FairyBle::color(uint16_t hue, uint16_t sat, uint16_t bri) {
    if (!connected()) {
        Serial.println("[fairy] commande ignorée : non connecté");
        return;
    }
    enqueue(fairy::buildColor(hue, sat, bri), GAP_COMMANDE_MS, true);
}

void FairyBle::preset(uint8_t num, uint16_t bri) {
    if (!connected()) {
        Serial.println("[fairy] commande ignorée : non connecté");
        return;
    }
    enqueue(fairy::buildPreset(num, bri), GAP_COMMANDE_MS, true);
}

void FairyBle::speed(uint8_t value) {
    if (!connected()) {
        Serial.println("[fairy] commande ignorée : non connecté");
        return;
    }
    enqueue(fairy::buildSpeed(value), GAP_COMMANDE_MS, false);
}

void FairyBle::refreshStatus() {
    if (!connected()) return;
    m_lastRefreshMs = millis();
    enqueue(fairy::buildStatusRequest(), GAP_COMMANDE_MS, true);
}

void FairyBle::uploadPattern(const std::vector<uint8_t>& pixels, uint8_t motion,
                             uint8_t speedPct, uint8_t briPct, size_t perPacket) {
    if (!connected()) {
        Serial.println("[fairy] upload ignoré : non connecté");
        return;
    }

    size_t cap = packetCapacity(perPacket);
    if (cap == 0) return;

    auto etapes = fairy::buildUploadSequence(pixels, motion, speedPct, briPct, cap);
    if (etapes.empty()) {
        Serial.println("[fairy] upload ignoré : motif vide ou invalide");
        return;
    }
    // Les paquets DA n'attendent pas d'accusé : leurs délais propres suffisent.
    for (const auto& etape : etapes) {
        enqueue(etape.packet, etape.delayMs, false);
    }
    Serial.printf("[fairy] upload DIY : %u étapes, %u LED (max %u par paquet)\n",
                  (unsigned)etapes.size(), (unsigned)pixels.size(), (unsigned)cap);
}

size_t FairyBle::packetCapacity(size_t wanted) const {
    size_t cap = fairy::MAX_PIXELS_PER_PACKET;
    if (wanted > 0 && wanted < cap) cap = wanted;

    // Bridage par le MTU réellement négocié (5 octets d'en-tête + 3 par pixel).
    const uint16_t mtu = m_client->getMTU();
    if (mtu > 3) {
        size_t tient = fairy::pixelsPerPacket((size_t)mtu - 3);
        if (tient < cap) cap = tient;
    }
    if (cap < fairy::MIN_PIXELS_PER_PACKET) {
        Serial.printf("[fairy] envoi impossible : MTU %u trop petit\n", (unsigned)mtu);
        return 0;
    }
    return cap;
}

void FairyBle::uploadAnimation(const std::vector<std::vector<uint8_t>>& frames, size_t perPacket,
                               uint8_t speedPct) {
    if (!connected()) {
        Serial.println("[fairy] animation ignorée : non connecté");
        return;
    }
    size_t cap = packetCapacity(perPacket);
    if (cap == 0) return;

    auto etapes = fairy::buildAnimationSequence(frames, cap, speedPct);
    if (etapes.empty()) {
        Serial.printf("[fairy] animation ignorée : il faut entre %u et %u images de même taille\n",
                      (unsigned)fairy::MIN_ANIMATION_FRAMES, (unsigned)fairy::MAX_ANIMATION_FRAMES);
        return;
    }
    for (const auto& etape : etapes) {
        enqueue(etape.packet, etape.delayMs, false);
    }
    Serial.printf("[fairy] animation native : %u images, tempo %u, %u étapes\n",
                  (unsigned)frames.size(), (unsigned)speedPct, (unsigned)etapes.size());
}