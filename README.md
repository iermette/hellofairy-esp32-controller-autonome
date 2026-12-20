# Hello Fairy — contrôleur ESP32 autonome

Pilote une guirlande ou un rideau de LEDs **Hello Fairy** (BLE) **sans application officielle** :
un ESP32 WROOM fait le lien entre le réseau WiFi domestique et la guirlande, héberge sa propre
interface web (téléphone, tablette, PC) et fonctionne de façon autonome — une fois flashé, plus
besoin de téléphone pour l'usage courant.

Fonctionne avec les appareils OEM diffusant un nom BLE du type `Hello Fairy-XXXX`
(référence modèle vue : AX5-999195, et produits rebadgés — voir « Sources »).

## Aperçu de l'interface

L'ESP32 sert lui-même une page web unique (tactile sur mobile, aucune app à installer) :

![Page complète](captures/page-complete.png)

| | |
|---|---|
| ![Contrôles principaux](captures/01-controles.png) | ![Dessin DIY](captures/02-dessin-diy.png) |
| Marche/arrêt, couleur HSV, 130 effets de la télécommande, vitesse | Dessin DIY sur grille 20×20 : outils, mouvement, luminosité |
| ![Édition d'animation](captures/03-edition-animation.png) | ![Bibliothèque](captures/04-bibliotheque.png) |
| Édition d'animation : 2 à 8 images, tempo, envoi | Bibliothèque : rééditer, renvoyer, exporter, importer |
| ![Croix directionnelle](captures/05-croix-decalage.png) | ![Croix en mobile](captures/06-croix-mobile.png) |
| Croix directionnelle à droite de la matrice : décaler le dessin d'une case | En mobile, la croix reste à droite de la grille, qui défile |

## À quoi ça sert

L'application officielle « Hello Fairy » verrouille la connexion BLE en exclusivité : soit
l'app, soit notre ESP32. Une fois l'ESP32 en place :

- **Marche / arrêt** de la guirlande, **couleur** libre (HSV), **130 effets** de la télécommande
  IR + vitesse.
- **Dessin DIY** : on peint un motif LED par LED sur une grille (20×20 pour un rideau 400 LED),
  avec outils (pinceau 1–4, cercle, rectangle, remplissage, pipette, gomme), tracé au doigt sur
  mobile, puis choix du mouvement (immobile, arrière, avant, clignote, respire), de la vitesse
  et de la luminosité. Une **croix directionnelle** (haut/bas/gauche/droite) à droite de la
  matrice décale l'ensemble du dessin d'une case par clic, avec rebouclage des bords.
- **Animations** : de 2 à 8 images par animation, avec mouvement, vitesse, luminosité et
  **tempo réglable** (0–100) porté jusqu'à la trame BLE.
- **Bibliothèque** : les motifs et animations sont enregistrés dans l'ESP32 (LittleFS), avec
  réédition, suppression, **export/import JSON** (à l'unité, par sélection ou tout)d'un coup,
  multi-fichiers à l'import.
- **Spectacle** : on enchaîne des motifs et des animations en une playlist (durée réglable par
  pas, de 0,25 s à 4 s), que **l'ESP32 rejoue en boucle seul** — le téléphone peut s'éteindre
  sans couper l'éclairage.
- **Mise à jour OTA** : firmware et interface web par le réseau, partitions à deux slots —
  une écriture ratée ne brick jamais la carte.
- **Robustesse** : reconnexion BLE avec backoff exponentiel, watchdog d'accusés de réception,
  rafraîchissement périodique de l'état, point d'accès de secours si le WiFi tombe.

## Matériel

- ESP32 WROOM (toute carte ESP32 avec USB, 4 Mo de flash), alimentée par USB.
- La guirlande/le rideau Hello Fairy, **application officielle fermée** (connexion BLE exclusive).
- Profils testés sur matériel réel :
  - guirlande 1 rangée, DIY type 1, firmware 3.0.2 (300 LED) ;
  - rideau modèle 25025, firmware 4.7.2, 400 LED, grille 20×20, DIY type 3 — **l'unité du
    projet**.

## Fonctionnement (en détail)

### Chaîne du signal

```
Navigateur (UI web)  ──HTTP/REST──▶  ESP32  ──BLE (NimBLE)──▶  Guirlande Hello Fairy
        ▲                                │
        └──── interface servie depuis LittleFS ◀── bibliothèque d'animations (LittleFS)
```

L'interface web est servie par l'ESP32 lui-même depuis sa flash (partition LittleFS) : aucune
dépendance Internet, aucun CDN. L'API REST expose le même contrat qu'utilise l'UI.

### Couche BLE (`src/fairy_ble.*`)

- Scan des appareils diffusant `Hello Fairy-*` (ou connexion directe à une MAC fixée dans la
  config), connexion, **négociation du MTU** : un paquet DA plein fait 242 octets et exige un
  MTU ATT ≥ 245 ; sinon l'upload est bridé au nombre de pixels que le MTU permet.
- Les commandes sont **écrites sans réponse** sur la caractéristique décriture ; la guirlande
  **accuse réception** sur la caractéristique notify (trame courte `len = 0` du même type de
  commande), envoie son état (AA 01) et ses infos appareil (AA 00 : modèle, firmware, nombre de
  LED, géométrie, type DIY).
- File de commandes avec **watchdog d'accusés** (5 s), **reconnexion avec backoff exponentiel**
  (2 s → 30 s), **rafraîchissement de l'état** périodique (15 s).

### Protocole binaire (`src/fairy_protocol.*`)

Toutes les trames — commandes comme paquets de pixels — utilisent le cadre :

```
aa <cmd> <len> <données…> <checksum>     checksum = somme de tous les octets mod 256
```

| Cmd | Rôle |
|---|---|
| `0x00` | demande d'infos appareil (deux variantes observées : `aa 00 00 aa` puis `bb`) |
| `0x01` | demande d'état (réponse AA 01 en notify) |
| `0x02` | allumer / éteindre (`aa 02 01 01/00`) |
| `0x03` | couleur HSV (`<mode 01> <h 2B> <s 2B> <v 2B>`) ou preset (`<mode 02> <n°> <bri 2B>`) |
| `0x0C` | vitesse 0–100 (sans accusé) |
| `0xD0` | contrôle DIY : effacement (03), début (00), commit (04), affichage (01), init animation (07), lecture (02), nombre d'images |
| `0xDA` | paquet de pixels : `aa da <plen> <slot> <données> <checksum>`, plen plein = 0xEE (238) pour 79 pixels → 242 octets au total (en-tête observé `AA DA EE 01`) |
| `0xD7` | ouverture/fermeture d'un slot d'animation (`D7 <slot> <0\|2>`) |
| `0xDC` | clôture d'une animation (`DC 00`), capturé de l'app officielle |

Le premier octet du payload de la commande 0x03 **est** le mode (couleur=1, preset=2) ; le même
octet revient dans la trame d'état.

### Motif DIY (guirlande 1 rangée)

1. La grille peinte dans l'UI est convertie : RGB par pixel → **byte couleur DIY** (teinte/2,
   OFF si très sombre, WHITE si très désaturé — le protocole ne transporte pas saturation ni
   luminosité par pixel).
2. Le motif unitaire est étendu au nombre de LED détecté : **repeat** (tuilage, coupé) ou
   **stretch** (échelle une seule couverture, proportions conservées).
3. Les pixels sont découpés en paquets DA selon le MTU négocié (79 pixels max par paquet).
4. Séquence d'upload (délais repris de l'implémentation de référence, testée matériellement) :
   effacement du canvas (`D0 03`, 20 ms) → début (`D0 00`, 250 ms) → paquets DA (300 ms
   d'intervalle, 1200 ms après le dernier) → commit (`D0 04`, 20 ms) → affichage (`D0 01` avec
   le mouvement, 200 ms).
5. Mouvements DIY : immobile (0), arrière (3), avant (4), clignote (5), respire (6).

### Animation native (2 à 8 images)

Chaque image occupe un **slot** ; les pixels suivent le chemin DA déjà validé. Séquence (délais
capturés de l'implémentation de référence) :

`D0 <nombre d'images>` (300 ms) → `D0 07` initialisation (25 ms) → pour chaque image : `D7`
ouverture du slot, paquets DA, `D7` fermeture (25 ms) → `D0 02` lecture (25 ms) → `DC 00`
clôture (200 ms).

Les trames `D0` portent le mouvement, la luminosité (0–100) et le **tempo** (0–100) : 100 est la
valeur capturée de l'app officielle, mais l'UI le rend réglable et la valeur voyage de l'UI
jusqu'à la trame BLE (envoi, sauvegarde, réédition, export, import).

### WiFi et réseau (`src/main.cpp`)

- Connexion au réseau domestique défini dans `src/fairy_config.h` ; si elle échoue, bascule
  (après 60 s) en **point d'accès de secours** `HelloFairy-ESP32` (192.168.4.1).
- **mDNS** : `http://hellofairy.local`.
- Serveur HTTP (WebServer ESP32) : sert l'interface web depuis LittleFS et l'API REST ci-dessous.
- Les POST volumineux (images de pixels, jusqu'à plusieurs Ko encodés en hex) sont lus en
  **mode raw** tranche par tranche : le parsing standard du framework reconstruit le corps par
  réallocations successives qui épuisent la heap et tronquent silencieusement le champ `images`.

### Bibliothèque d'animations (LittleFS)

Une entrée = un fichier texte :

```
type: still|anim
nom: <nom>
fit: repeat|stretch
largeur: <cols>
hauteur: <lignes>
motion: <0-10>
speed: <0-100>
bri: <0-100>
img: <hex RGB à plat>     ← une ligne PAR image (2 à 8 pour une animation)
```

- `speed` absent = tempo 100 (pas de migration des entrées existantes).
- Chaque entrée porte **sa propre géométrie** (`largeur`/`hauteur`) pour permettre la réédition
  et le recalage, même si la matrice de la carte change.
- L'UI verrouille la géométrie pendant l'édition d'une animation (la sonde `/api/info`
  repasse en arrière-plan et recalcule les dimensions depuis la carte).
- **Export/import** : fichiers JSON `hellofairy-<nom>-<date>.json` générés et relus côté UI
  (export à l'unité, par sélection ou tout ; import multi-fichiers, chaque entrée validée
  indépendamment — format, géométrie, nom, hex des pixels).

### Spectacle : playlist jouée par la carte

Un « Spectacle » est une liste de pas — chacun pointant vers une entrée de la bibliothèque
(motif fixe ou animation, indifféremment) avec une durée — persistée dans `/spectacle.txt`
(une ligne « nom;duree » par pas, durée en **centièmes de seconde** : 25 à 400, soit 0,25 s à
4 s). La playlist est **jouée par l'ESP32 lui-même**, pas par le navigateur : une fois lancée,
la carte envoie le pas courant, attend sa durée, envoie le pas suivant, et boucle — le téléphone
peut s'éteindre ou quitter la page sans couper l'éclairage. Le tempo est dosé par l'ESP32 :
l'octet tempo de la guirlande (0-100) ne porte pas de granularité milliseconde. Des garde-fous
l'entourent : pas d'envoi pendant une mise à jour OTA (la lecture reprend toute seule après),
relecture du fichier à chaque lancement, noms inconnus ou durée hors bornes refusés à
l'enregistrement. L'état d'exécution (actif / arrêté) est exposé par l'API et affiché dans
l'UI.

### Interface web (`data/index.html`)

Français, **hors ligne, aucune dépendance externe** (pas de CDN, pas de framework). Deux
surfaces de dessin explicitement distinctes :

- **motif DIY** : grille interactive, outils (pinceau 1–4, cercle, rectangle, remplissage,
  pipette, gomme), tracé au doigt (événements pointer unifiés, `touch-action: none`,
  interpolation de Bresenham sans trous) ;
- **édition d'image d'animation** : frames, mouvement, vitesse, luminosité, tempo, compteur
  d'images (2–8 exigé par la carte).

Un garde-fou empêche de sauvegarder un motif par-dessus l'image d'une animation en cours
d'édition (confirmation demandée), et un bouton « ← motif DIY » permet de revenir au motif sans
perdre ses images.

L'UI comprend aussi une section « Spectacle » : on ajoute des pas depuis la bibliothèque (nom +
durée éditable par pas en secondes, de 0,25 à 4, conversion en centièmes à l'envoi, remontée/
descente, retrait), on enregistre la playlist, puis on la lance ou on l'arrête — l'état affiché
reflète ce que fait la carte.

### Mise à jour OTA

- `partitions.csv` : otadata + **ota_0/ota_1** (2 × 1,75 Mo) + LittleFS 448 Ko.
- `POST /api/update` : firmware (multipart) ; `POST /api/updatefs` : interface web.
- L'OTA écrit toujours le slot **inactif** ; le bootloader démarre sur le slot valide.

## API REST

| Route | Description |
|---|---|
| `GET /` | interface web (LittleFS) |
| `GET /api/state` | état BLE + guirlande + infos appareil (JSON) |
| `GET /api/info` | infos appareil détectées (modèle, firmware, LED, diy_type) |
| `GET /api/scan` | diagnostic : appareils BLE vus pendant le scan |
| `GET /api/power?on=0\|1` | allumer / éteindre |
| `GET /api/color?h=&s=&v=` | couleur HSV (h 0–359, s/v 0–1000) |
| `GET /api/preset?n=&b=` | effet 1–130, luminosité 0–1000 |
| `GET /api/speed?v=` | vitesse d'animation 0–100 |
| `POST /api/upload` | motif DIY : `pixels` (hex RGB à plat), `motion`, `speed`, `bri`, `fit` |
| `POST /api/anim` | envoi d'une animation : `nom` + corps brut urlencoded (`images`, `motion`, `speed`, `bri`, `fit`, `largeur`, `hauteur`) |
| `GET /api/bibliotheque` | liste des entrées de la bibliothèque |
| `GET /api/bibliotheque/lire?nom=` | lecture d'une entrée (texte brut) |
| `POST /api/bibliotheque/sauver` | sauvegarde d'une image fixe ou d'une animation (corps brut) |
| `POST /api/bibliotheque/envoyer` | renvoi d'une entrée vers la guirlande (`nom`, tempo stocké) |
| `POST /api/bibliotheque/supprimer` | suppression d'une entrée |
| `GET /api/spectacle` | pas du spectacle enregistrés + état d'exécution (JSON) |
| `POST /api/spectacle` | enregistre la playlist (`etapes=nom;duree\|nom;duree`) ; liste vide = suppression |
| `POST /api/spectacle/demarrer` | lance l'enchaînement (la carte joue seule, en boucle) |
| `POST /api/spectacle/arreter` | coupe l'enchaînement |
| `POST /api/update` | OTA firmware (multipart `update=@firmware.bin`) |
| `POST /api/updatefs` | OTA interface web (multipart `update=@littlefs.bin`) |

## Installation

1. Installe [PlatformIO](https://platformio.org/) (CLI ou VS Code).
2. Copie la config et renseigne le WiFi :

   ```sh
   cp src/fairy_config.h.example src/fairy_config.h
   ```

   ```c
   #define WIFI_SSID     "ton_reseau"
   #define WIFI_PASSWORD "ton_mot_de_passe"
   ```

   Optionnel : fixe la MAC de la guirlande dans `FAIRY_MAC` pour n'en piloter qu'une (laisse
   vide pour la première `Hello Fairy-*` trouvée).
   > `src/fairy_config.h` est ignoré par git : tes identifiants WiFi ne partent jamais sur le
   > dépôt.
3. Grave le firmware puis l'interface web :

   ```sh
   pio run -e esp32dev             # compile
   pio run -t upload -e esp32dev   # flash l'ESP32 (carte branchée en USB)
   pio run -t uploadfs -e esp32dev # grave l'interface web (data/)
   ```

   > Carte déjà flashée avec l'ancien schéma « factory unique » ? Inutile de faire quoi que ce
   > soit : PlatformIO écrit `boot_app0.bin` (l'image d'otadata initiale) en 0xE000 à chaque
   > upload, ce qui initialise la nouvelle table de partitions d'un coup.
4. Ouvre l'interface :
   - `http://hellofairy.local` (mDNS),
   - l'IP affichée dans le moniteur série (`pio device monitor`, 115200 bauds),
   - ou `http://192.168.4.1` après connexion au point d'accès de secours `HelloFairy-ESP32`
     (mot de passe `fairyfairy`) si le WiFi échoue.

## Structure du projet

| Fichier | Rôle |
|---|---|
| `src/fairy_protocol.h/.cpp` | trames du protocole (encodeurs, séquences DIY et animation, décodeurs, découpage des paquets DA) — module pur, testable sans matériel |
| `src/fairy_ble.h/.cpp` | couche BLE NimBLE : scan, connexion, file de commandes, accusés, ring buffer de notifications |
| `src/main.cpp` | WiFi + AP de secours, serveur HTTP, API REST, bibliothèque LittleFS, OTA |
| `src/fairy_config.h.example` | modèle de configuration (WiFi, MAC, délais) — à copier en `fairy_config.h` (ignoré par git) |
| `data/index.html` | interface web (français, hors ligne, aucune dépendance) |
| `lib/fairy_protocol/` | première version du module protocole (historique, non compilée — la version courante vit dans `src/`) |
| `scripts/dessiner.py` | script PC : envoie un dessin ASCII 20×20 sur la carte (indice column-major) |
| `test/test_protocol.cpp` | suite de tests native (PC, sans carte) — 29 cas |
| `partitions.csv` | table de partitions 4 Mo OTA : otadata + ota_0/ota_1 (2 × 1,75 Mo) + LittleFS 448 Ko |
| `platformio.ini` | environnements `esp32dev` (carte) et `native` (tests PC) |

## Tests (sans carte)

Le module protocole est pur : il se teste sur le PC.

```sh
pio test -e native
```

29 cas : encodage des commandes, trames DA (cadre standard `aa da ee …`, 242 octets pour 79
pixels), découpage des paquets selon le MTU, séquences d'upload DIY et d'animation native (dont
le tempo), décodage des états/accusés/infos appareil, conversion RGB → byte couleur DIY,
aller-retour hexadécimal.

## Dépannage

- **La carte ne trouve pas le WiFi** : elle bascule en point d'accès `HelloFairy-ESP32`
  (192.168.4.1) — connecte-y-toi pour changer la configuration.
- **L'app officielle ne se reconnecte plus** : c'est normal, l'ESP32 a pris la connexion BLE
  (exclusive). Ferme l'app et passe par l'interface web.
- **Les couleurs paraissent décalées / le motif ne s'étend pas** : vérifie le `diy_type` (1 =
  guirlande 1 rangée) et la géométrie dans `/api/info` ; le découpage des paquets suit le MTU
  négocié.
- **Échec d'OTA / carte qui ne démarre plus** : refluze le firmware complet par USB — la
  procédure « upload » réinitialise l'otadata (voir Installation).

## Protocole (résumé)

Les commandes suivent le cadre `aa <cmd> <len> <payload…> <checksum>`, checksum = somme de tous
les octets mod 256 (voir « Protocole binaire » plus haut) :

| Cmd | Rôle |
|---|---|
| `0x00` | demande d'infos (deux variantes) |
| `0x01` | demande d'état |
| `0x02` | allumer / éteindre |
| `0x03` | couleur HSV (mode 1) ou preset (mode 2) |
| `0x0C` | vitesse (0–100) |
| `0xD0` | contrôle DIY (effacement, début, commit, affichage, animation) |
| `0xDA` | paquet de pixels (cadre standard `aa da ee …`, 242 octets max) |
| `0xD7` | ouverture / fermeture de slot |
| `0xDC` | clôture d'animation (`DC 00`) |

## Sources

Ce projet est une réimplémentation autonome en C++ du protocole décrit par ces sources ; la
seule dépendance externe est NimBLE-Arduino.

- **[nzrutman/hello_fairy_ble](https://github.com/nzrutman/hello_fairy_ble)** — intégration
  « Hello Fairy BLE » pour Home Assistant : **source de vérité du protocole** utilisée par ce
  projet (`PROTOCOL_STRING.md`, `PROTOCOL_CURTAIN.md`, `VALIDATION.md`, `NATIVE_EVIDENCE.md`,
  `CHANGELOG.md`) et de ses modules Python repris pour les séquences et délais :
  `string_protocol.py` (séquence d'upload DIY), `pixel_protocol.py` (indexation column-major des
  pixels : `index = colonne × lignes + ligne`), `animation_protocol.py` (animation native :
  slots, `D0 07`/`D0 02`, `DC 00`, délais), `const.py`/`api.py` (modes couleur/preset).
  Profil rideau vérifié : modèle 25025, firmware 4.7.2, 400 LED, 20×20, DIY type 3.
  Fournie « as-is for personal use » ; respecter les conditions du fabricant de l'appareil.
- **Fil Home Assistant [« Control Hello Fairy BLE string lights with ESPHome » (topic 818595)](https://community.home-assistant.io/t/818595)** — source citée par la première version du module
  protocole (`lib/fairy_protocol/`), conservée pour historique.
- **Application officielle « Hello Fairy »** (fermée — [hellofairy.com/pages/application](https://hellofairy.com/pages/application)) — captures de trames : slot du canvas DIY (`0x01`),
  79 pixels par paquet DA (valeur GATT 242 octets), en-tête observé `AA DA EE 01`, clôture
  d'animation `DC 00`, tempo par défaut 100.
- **vfxsoup** — tests communautaires des valeurs de mouvement DIY (guirlande 1 rangée) sur
  firmware 3.0.2.
- **[NimBLE-Arduino](https://github.com/h2zero/NimBLE-Arduino)** (h2zero, v2.x) — pile BLE
  NimBLE pour ESP32/Arduino.
- **[PlatformIO](https://platformio.org/)** + plateforme **espressif32** + core
  **[arduino-esp32](https://github.com/espressif/arduino-esp32)** (Espressif) — toolchain,
  WebServer, LittleFS, ArduinoOTA, ESPmDNS ; les tests natifs tournent sur **Unity** (runner de
  tests natifs de PlatformIO).
- **Famille matériel OEM** — guirlandes/rideaux diffusant `Hello Fairy-XXXX` (référence modèle
  vue : AX5-999195 et produits rebadgés, ex. Minetom d'après l'intégration HA ci-dessus).