#pragma once
// =====================================================================
// Couche BLE — ESP32 central NimBLE vers la guirlande Hello Fairy.
//
// Rôle : scanner, se connecter, découvrir le service, s'abonner aux
// notifications, mettre les commandes en file et les écrire une par une.
// Tout le traitement (file, backoff, accusés de réception) se fait dans
// poll(), appelé depuis loop() ; les callbacks NimBLE (contexte tâche
// host) ne font que poser des drapeaux.
//
// Signatures vérifiées sur NimBLE-Arduino 2.4.0 (clone local, tag 2.4.0).
// =====================================================================

#include <NimBLEDevice.h>

#include <cstdint>
#include <deque>
#include <functional>
#include <vector>

#include "fairy_protocol.h"

// États de la machine à états BLE.
enum class BleState {
    Idle,       // pas encore démarré
    Scanning,   // recherche de la guirlande
    Connecting, // connexion BLE en cours
    Ready,      // connecté, service découvert, commandes possibles
    Backoff,    // attente avant la prochaine recherche (exponentiel)
};

// Nom lisible d'un état (journaux + API web).
const char* stateName(BleState state);

// Une commande en file : trame à écrire + attente après envoi (ms).
struct QueueItem {
    std::vector<uint8_t> frame;
    uint32_t delayMs = 0;
    bool expectsAck = false; // true → watchdog d'accusé de réception armé
};

// Un appareil observé pendant un cycle de scan (debug : GET /api/scan).
struct ScanEntry {
    char name[40];
    char mac[18];
    int8_t rssi;
    uint32_t atMs;
};

class FairyBle {
public:
    void begin(); // setup() : init NimBLE + premier scan
    void poll();  // loop()  : machine à états + file + notifications
    // Arrête le scan de découverte en cours sans toucher à la connexion
    // établie. Libère le radio 2,4 GHz partagé avec WiFi pendant un upload
    // OTA : le scan NimBLE tourne en tâche hôte, indépendamment de poll().
    // Sans effet si aucun scan ne tourne ; poll() repartira en backoff.
    void stopScan();
    // Coupe TOUTE activité radio BLE pendant un upload OTA : scan ET connexion
    // (toutes deux en tâche hôte, indépendantes de poll()). La machine à états
    // repasse en backoff : la découverte redémarrera dès que poll() reprendra
    // (fin d'upload). À appeler au START de chaque upload OTA.
    void muteRadioForOta();

    BleState state() const { return m_state; }
    bool connected() const;
    // File de commande vide : le spectacle n'entrelace pas deux envois.
    bool queueVide() const { return m_queue.empty(); }

    // --- Commandes (mises en file, envoyées une par une si connecté) ---
    void power(bool on);
    void color(uint16_t hue, uint16_t sat, uint16_t bri);
    void preset(uint8_t num, uint16_t bri);
    void speed(uint8_t value); // 0-100, sans accusé de réception
    void refreshStatus();      // demande immédiate de la trame d'état
    void uploadPattern(const std::vector<uint8_t>& pixels, uint8_t motion,
                       uint8_t speedPct, uint8_t briPct, size_t perPacket);
    // Animation native : 2..MAX_ANIMATION_FRAMES images de même taille.
    // `speedPct` : tempo 0-100 porté par les trames D0 (100 = valeur capturée).
    void uploadAnimation(const std::vector<std::vector<uint8_t>>& frames, size_t perPacket,
                         uint8_t speedPct = 100);

    // --- Dernier état connu (caché localement, rafraîchi par notify) ---
    const fairy::FairyStatus& status() const { return m_status; }
    const fairy::DeviceInfo& deviceInfo() const { return m_info; }
    uint32_t droppedNotifications() const { return m_dropped; }

    // --- Debug scan : journal des appareils vus (GET /api/scan) ---
    static constexpr size_t SCAN_LOG_SLOTS = 24;
    uint32_t scanSeen() const { return m_scanSeen; }
    uint32_t scanCycles() const { return m_scanCycles; }
    size_t scanLogRecent(ScanEntry* out, size_t max) const;
    std::string targetAddr() const {
        return m_targetValid ? m_targetAddr.toString() : std::string();
    }

    // --- Callbacks (appelés depuis poll(), donc contexte loop) ---
    std::function<void(BleState)> onState;
    std::function<void(const fairy::FairyStatus&)> onStatus;
    std::function<void(const fairy::DeviceInfo&)> onDeviceInfo;
    std::function<void(uint8_t ackCmd)> onAck;

private:
    friend class FairyScanCallbacks;
    friend class FairyClientCallbacks;

    // Callbacks NimBLE (contexte tâche host) : posent des drapeaux seulement.
    void handleScanResult(const NimBLEAdvertisedDevice* dev);
    void handleConnected();
    void handleConnectFail(int reason);
    void handleDisconnected(int reason);

    // Transitions d'état.
    void startScan();
    void startConnecting();
    void setupAfterConnect(); // bloquant : découverte des services + abonnement
    void enterBackoff(const char* reason);

    // poll() réparti par état.
    void pollScanning();
    void pollConnecting();
    void pollReady();
    void pollBackoff();

    // Nombre de pixels par paquet DA selon le MTU négocié ; 0 si trop petit.
    size_t packetCapacity(size_t wanted) const;

    // File d'attente.
    void enqueue(std::vector<uint8_t> frame, uint32_t delayMs, bool expectsAck);
    void sendQueue();
    void clearQueue();

    // Ring buffer SPSC des notifications (écrivain : tâche NimBLE,
    // lecteur : poll). Les trames font au plus 320 octets.
    void pushNotify(const uint8_t* data, size_t len);
    size_t popNotify(uint8_t* out);
    void drainNotifications();
    void handleNotifyFrame(const uint8_t* data, size_t len);

    void setState(BleState state);

    NimBLEClient* m_client = nullptr;
    NimBLEScan* m_scan = nullptr;
    NimBLERemoteCharacteristic* m_writeChar = nullptr;
    NimBLERemoteCharacteristic* m_notifyChar = nullptr;

    BleState m_state = BleState::Idle;

    // Drapeaux posés par la tâche NimBLE, consommés par poll().
    volatile bool m_scanFound = false;
    volatile bool m_connectedFlag = false;
    volatile bool m_connectFailFlag = false;
    volatile bool m_disconnectedFlag = false;
    int m_connectFailReason = 0;
    int m_disconnectReason = 0;

    NimBLEAddress m_targetAddr;
    bool m_targetValid = false;

    std::deque<QueueItem> m_queue;
    uint32_t m_nextSendMs = 0;

    // Backoff exponentiel de reconnexion.
    uint32_t m_backoffMs = 0;
    uint32_t m_backoffDeadlineMs = 0;

    // Cache d'état de la guirlande.
    fairy::FairyStatus m_status;
    fairy::DeviceInfo m_info;
    uint32_t m_dropped = 0;

    // Watchdog des accusés de réception.
    uint32_t m_ackDeadlineMs = 0;
    uint8_t m_ackMisses = 0;
    uint32_t m_lastRefreshMs = 0;

    static constexpr size_t NOTIFY_SLOTS = 12;
    static constexpr size_t NOTIFY_SLOT_SIZE = 320;
    uint8_t m_notifyRing[NOTIFY_SLOTS][NOTIFY_SLOT_SIZE];
    uint16_t m_notifyLens[NOTIFY_SLOTS];
    volatile uint32_t m_ringHead = 0; // écrit par la tâche NimBLE
    volatile uint32_t m_ringTail = 0; // écrit par poll()

    // Debug scan : ring buffer d'appareils observés (écrivain : tâche
    // NimBLE, lecteur : loop() via /api/scan). Slots fixes : pas
    // d'allocation, au pire une lecture déchirée en debug.
    void recordScan(const char* name, const char* mac, int8_t rssi);
    ScanEntry m_scanLog[SCAN_LOG_SLOTS];
    volatile uint32_t m_scanLogHead = 0; // écrit par la tâche NimBLE
    volatile uint32_t m_scanSeen = 0;
    volatile uint32_t m_scanCycles = 0;
};

// Instance unique : le contrôleur ne gère qu'une guirlande.
extern FairyBle garland;