# Liste d'actions — hellofairy

Demande du 2026-12-20 : réédition des animations, outils de dessin, tracé mobile au doigt,
erreur « réseau perdu » à l'enregistrement. Chaque point est traité dans l'ordre, l'avancement
est noté au fur et à mesure. La carte ESP32 est branchée en USB (192.168.0.131, grille 20×20,
400 LED, guirlande connectée).

## 1. Rééditer les animations enregistrées

- [x] Backend : route `GET /api/bibliotheque/lire?nom=` renvoyant le contenu complet
      (type, nom, fit, motion/speed/bri, largeur/hauteur, images hex). Les entrées de la
      bibliothèque portent désormais leur propre géométrie (`largeur:`/`hauteur:` dans le
      fichier), la liste `GET /api/bibliotheque` affiche aussi ces dimensions.
- [x] Frontend : bouton « rééditer » sur chaque carte de la bibliothèque (fixe ET animation).
- [x] Frontend : chargement dans le bon éditeur (animation → éditeur animation ; fixe → mode dessin),
      grille recalée sur les dimensions de l'image chargée ; verrou de géométrie pendant l'édition
      pour que la sonde `/api/info` en arrière-plan ne recalcule pas les dimensions de la carte.
- [x] Test réel : `/tmp/opencode/test_reedit.py` sur 192.168.0.131 — sauvegarde 20×20 2 images →
      liste (dimensions + type + compte) → `lire` (fichier complet, pixels identiques en aller-retour)
      → gardes `../` refusées sur sauver et lire → nom accentué (motion/speed/bri relus) → suppression.
      19/19 vérifications OK. Au passage : bug de garde corrigé — la longueur hex attendue par image
      est `largeur × hauteur × 6`, pas `largeur × 6` (toutes les sauvegardes de l'UI étaient rejetées).
      Le test utilise une entrée de test dédiée plutôt que « Anniversaire » pour ne pas toucher aux
      données de l'utilisateur.

## 2. Outils de dessin (façon logiciel de dessin)

- [x] Taille du pinceau (1 à 4 cases) : sélecteur de taille, pinceau peint une empreinte carrée
      centrée sur la case.
- [x] Formes : cercle et carré/rectangle (tracé avec aperçu avant validation) — aperçu dessiné
      pendant le glissement, validé au relâchement.
- [x] Remplir des zones (remplissage par connexité / flood fill).
- [x] Bonus cohérent : pipette (récupérer une couleur existante).
- [x] Gomme conservée (effacement case par case / au pinceau).
- [x] Test réel sur la carte : série de 16 vérifications pilotée par événements synthétiques sur
      l'UI servie par 192.168.0.131 — 16/16 après grille neuve. Les 2 échecs du premier passage
      étaient des artefacts du test (case enclose par d'autres traits : le remplissage respectait
      bien la barrière, attente de test fausse). Test de bout en bout inclusif : carré + remplissage
      → sauvegarde bibliothèque → effacement → réédition → 25 cases restaurées, géométrie 20×20
      intacte (9/9).

## 3. Dessin mobile au doigt (lignes en déplaçant le doigt)

- [x] Passer des événements tactiles aux pointer events (souris + tactile unifiés).
- [x] `touch-action: none` sur la grille pour bloquer scroll/zoom pendant le tracé.
- [x] Tracé continu en glissant avec interpolation entre deux cases (pas de trous) — interpolation
      de Bresenham entre deux cases échantillonnées.
- [ ] Test réel sur téléphone — implémentation validée sur carte via événements pointeur
      synthétiques ; le tactile réel reste à confirmer par l'utilisateur sur son téléphone.

## 4. Erreur « réseau perdu » à l'enregistrement d'une animation

- [x] Reproduire : curl vers la carte avec corps gros (8 images ≈ 19 Ko), nom avec espace,
      nom long — capture série en parallèle.
- [x] Identifier la cause — deux bugs distincts :
      1. « réseau perdu » = `abort()` sur heap plein pendant la sauvegarde (~19 Ko) : le nom et
         les espaces n'y sont pour rien ; le backtrace décode `operator new` → `std::bad_alloc`
         → `abort()` → redémarrage → connexion TCP tuée sans réponse HTTP.
      2. Rejet « format de pixels » à l'enregistrement (découvert en testant le correctif 1) :
         `pourChaquePieceHex` passait à `fromHex`/`pixelHexToDiy` une pièce pointant en plein
         milieu du buffer, non terminée par NUL — la conversion `char*` → `std::string` lisait
         jusqu'à la virgule séparatrice. `/api/upload` (buffer lu en entier) passait, `/api/anim`
         non.
- [x] Correctif firmware :
      1. Sauvegarde réécrite en batch atomique sans découpage intermédiaire en mémoire
         (plus de copie ~19 Ko dans `decouperHex`).
      2. Surcharge `fromHex(const char*, size_t, ...)` : décodage avec longueur explicite ;
         `pixelHexToDiy` prend une longueur ; les 7 appelants mis à jour ; écriture fichier
         bornée (`f.write` + `println`) au lieu de `f.println(piece)` sans borne.
      3. Test natif ajouté (pièce non terminée par NUL, longueur impaire, caractère invalide).
- [x] Compiler, flasher (USB), revérifier sur la carte réelle — build esp32dev OK, 28/28 natifs,
      flash USB OK. Revérification carte réelle (192.168.0.131) : POST 8 images (~19 Ko) → 200 en
      0,7 s sur `/api/bibliotheque/sauver`, carte toujours en ligne (pas de redémarrage).
- [x] Fil « 409 /api/anim » clos : le 409 « nombre de LED inconnu » n'était qu'un délai de
      détection appareil juste après flash/boot — une fois la détection terminée (400 LED),
      `/api/anim` répond 200 en 0,2 s sur 8 images. Le handler `/api/anim` passe désormais aussi
      en mode corps brut : accumulateur partagé `fnCorpsBrut` avec `/api/bibliotheque/sauver`
      (champs extraits de `corpsBrut`, décodage en place, plus de copie ~19 Ko).

## 5. Export / import des animations et motifs (demande du 2026-12-20)

- [x] Export à l'unité : bouton « exporter » sur chaque carte de la bibliothèque — l'entrée
      seule part dans `hellofairy-<nom>-AAAA-MM-JJ.json`.
- [x] Export en sélection : case à cocher sur chaque carte + bouton « exporter la sélection » —
      une, plusieurs ou toutes les entrées cochées dans un seul fichier.
- [x] « tout exporter » : toutes les entrées de la bibliothèque dans un seul fichier.
      Le tout passe par la même route « lire » que la réédition : exporté = exactement ce qui
      est écrit. Les anciennes entrées sans géométrie sont exportées telles quelles.
- [x] Import multiple : le bouton « importer » accepte un ou plusieurs fichiers à la fois
      (`multiple`), traités séquentiellement (un seul POST volumineux à la fois : contrainte
      heap). Un même nom remplace l'entrée existante. Validation miroir côté navigateur des
      gardes du firmware (type, nom, hex, cohérence dimensions/pixels). Bilan en toast
      (importés / ignorés / refusés, par fichier), détails en console.
- [x] Aucun changement firmware : routes existantes réutilisées (liste + lire + sauver).
- [x] Test réel sur carte (192.168.0.131) : export à l'unité → suppression → ré-import
      (fichier byte pour byte identique) ; export sélection multi-entrées ; tout exporter ;
      import de deux fichiers d'un coup → 3 entrées restaurées ; fichier invalide refusé
      (bibliothèque inchangée, toast « 1 refusé »). 22/26 au premier passage puis 13/13 sur
      revérification ciblée — les 4 échecs initiaux étaient des bugs du harnais de test
      (format du fichier : une ligne `img:` par image ; toast : élément unique `#toast`).

## 6. Régler le tempo de l'animation envoyée (demande du 2026-12-20)

- [x] Protocole : `buildAnimationSequence` et `uploadAnimation` prennent un `speedPct`
      (défaut 100 = valeur capturée de l'app officielle) ; l'octet tempo des trames D0
      n'est plus figé à 100.
- [x] Firmware : `/api/anim` accepte un champ `speed` optionnel (0-100, défaut 100) ;
      la sauvegarde écrit `speed:` dans le fichier des animations ; le renvoi
      bibliothèque applique le tempo stocké.
- [x] UI : slider « tempo » dans l'éditeur d'animation, câblé à l'envoi, la sauvegarde,
      la réédition, l'export et l'import.
- [x] Validation : suite native, build esp32dev, flash, vérification carte réelle.

## 7. Piège « perte d'images » : motif DIY vs édition d'image d'animation (demande du 2026-12-20)

- [x] Analyse de `hellofairy-Sapin2-2026-12-20.json` : l'export est fidèle — l'entrée était
      stockée en image fixe (1 seule ligne `img:` sur la carte), alors que `cdo-coeur` est une
      animation 6 images. Les lumières multicolores n'ont pas été perdues par l'export : l'animation
      en cours d'édition n'avait qu'une seule image.
- [x] Cause du piège : la surface de dessin du motif DIY et l'édition d'image d'une animation se
      ressemblent — un motif DIY tracé pendant l'édition d'une image d'animation se sauvegardait
      par-dessus cette image, donnant l'impression que le projet ne gardait que la dernière image.
- [x] Correction (UI seule, `data/index.html`) : libellés distincts (« enregistrer le motif » /
      « enregistrer l'animation »), garde-fou confirmant avant de sauvegarder un motif pendant
      l'édition d'une image d'animation (refus = rien n'est écrit), bouton « ← motif DIY » pour
      revenir au motif sans perdre les images.
- [x] Vérification carte réelle (192.168.0.131) : libellés OK, garde-fou OK (confirmation /
      refus → bibliothèque inchangée, aucun prompt), retour motif DIY OK (images conservées),
      regression enregistrement animation OK (2 images → `anim:2`, nettoyage). Rappel : le
      firmware exige 2 à 8 images pour une animation (400 en dessous).

## 8. Dépôt GitHub public (demande du 2026-12-20)

- [x] Dépôt public `hellofairy-esp32-controller-autonome` créé sous le compte `iermette`
      (CLI `gh`).
- [x] `.gitignore` complété : `.playwright-mcp/` (captures de tests) et `src/fairy_config.h`
      (config WiFi locale) ajoutés ; `src/fairy_config.h.example` fourni comme modèle — les
      identifiants WiFi ne quittent jamais la machine.
- [x] README réécrit en français : fonctionnement exact (chaîne du signal, couche BLE, protocole
      binaire, DIY, animations natives, WiFi, bibliothèque, UI, OTA), installation, API REST,
      structure du projet, tests, et citation exhaustive des sources (nzrutman/hello_fairy_ble,
      fil HA 818595, app officielle, vfxsoup, NimBLE-Arduino, PlatformIO/espressif32).
- [x] Commit initial poussé sur `main`.

## 9. Spectacle : enchaîner plusieurs animations DIY (demande du 2026-12-20)

- [x] Conception : un « Spectacle » est une playlist d'entrées de la bibliothèque (motifs et
      animations indifféremment), jouée en boucle par l'ESP32 lui-même — le téléphone peut
      s'éteindre sans couper l'éclairage.
- [x] Firmware (`src/main.cpp`) : bloc spectacle — lecture/écriture de `/spectacle.txt` sur
      LittleFS (un pas par ligne « nom;duree »), routes `GET/POST /api/spectacle` (état et
      enregistrement de la liste), `POST /api/spectacle/demarrer` et `POST
      /api/spectacle/arreter`, et `spectaclePoll()` appelé par `loop()` (envoi du pas courant,
      puis pas suivant après sa durée, en boucle). Garde : pas envoyé pendant un OTA ; le
      spectacle reprend tout seul après reconnexion BLE.
- [x] UI (`data/index.html`) : section « Spectacle » entre « Animation » et « Bibliothèque » —
      sélecteur alimenté par la bibliothèque, ajout/retrait de pas, durée éditable par pas
      (1 à 3600 s), remontée/descente, enregistrement, lancer/stop avec état affiché ; la liste
      est rechargée depuis la carte à l'ouverture de la page.
- [x] Validations : suite native 29/29, syntaxe JS OK, build esp32dev vert, firmware + LittleFS
      flashés. Carte 192.168.0.131 : 22/22 (`/tmp/opencode/test_spectacle.py`) — enregistrement
      de 2 pas, lecture, lancement (actif=true), arrêt, durées relues, noms inconnus et durée 0
      refusés (400), liste vide = suppression, UI servie avec `#listeSpectacle` ; capture série
      pendant la lecture : exactement 2 envois (« pas envoyé : spect-a », « pas envoyé :
      spect-b »), rien après l'arrêt. Premier passage du test raté à cause du test lui-même
      (demarrer/arreter envoyés en GET au lieu de POST → 404 « route inconnue » du serveur).
- [x] Vérification navigateur sur carte : select peuplé depuis la bibliothèque, ajout de 2 pas,
      durée éditée (10 → 5), enregistrement (toast + carte), persistance après rechargement,
      lancer (état « en cours », boutons basculés, carte active 4 s après), stop (état « arrêtée »).
- [x] Incident bibliothèque : le flash LittleFS du lot (uploadfs) réécrit toute la partition et
      a effacé les entrées de la carte (Sapinclr, cdo-coeur) — bibliothèque restaurée à
      l'identique depuis l'export de sauvegarde de l'utilisateur (`hellofairy2.json`,
      Téléchargements) via la route « sauver » : pixels vérifiés image par image.
      Règle dorée désormais : avant tout `uploadfs`, exporter la bibliothèque de la carte
      (ou relire chaque entrée via `/api/bibliotheque/lire`) et la restaurer après le flash.

## 10. Tempo du Spectacle : durée paramétrable 0,25 s – 4 s par pas (demande du 2026-12-20)

- [x] Constat : la durée d'un pas était en secondes entières (1–3600, défaut 10) — le quart de
      seconde demandé n'y entrait pas. Le protocole BLE de la guirlande ne porte qu'un octet
      tempo 0-100 sans granularité milliseconde : seul un timing porté par l'ESP32 tient la
      plage 0,25 s – 4 s.
- [x] Firmware (`src/main.cpp`) : durée encodée en centièmes de seconde (25–400 = 0,25–4 s),
      parsing et persistance adaptés, `spectaclePoll` attend `duree × 10 ms` avant le pas
      suivant ; valeurs hors bornes ou non numériques refusées (400) à l'enregistrement.
- [x] UI (`data/index.html`) : champ de durée en secondes (0,25–4, pas 0,25), conversion
      ×100 à l'envoi et ÷100 au rechargement — la saisie reste en secondes.
- [x] Validation : build esp32dev vert, firmware + LittleFS flashés (bibliothèque de la carte
      sauvegardée puis restaurée à l'identique). Carte 192.168.0.131 : 15/15
      (`/tmp/opencode/test-tempo-spectacle.sh`) — bornes 25/400 acceptées, roundtrip, hors
      bornes et valeurs invalides refusées (400, playlist inchangée), 2,5 s → 250 centièmes,
      démarrer/arrêter avec état actif/inactif.

## Avancement

- [x] 2026-12-20 — Liste créée, carte sondée (en ligne, 20×20, 2 animations en bibliothèque).
- [x] 2026-12-20 — Point 4 : double cause racine identifiée et corrigée (heap + pièce hex sans
      NUL). 28/28 tests natifs, build esp32dev OK, flash en cours.
- [x] 2026-12-20 — Point 4 vérifié sur carte réelle : 200 sur les deux routes POST volumineuses,
      pas de redémarrage. Fil 409 `/api/anim` clos (délai de détection, pas un bug) ; accumulateur
      raw partagé `fnCorpsBrut` entre `/api/anim` et `/api/bibliotheque/sauver`.
- [x] 2026-12-20 — Point 1 clos : réédition fonctionnelle de bout en bout sur carte réelle
      (backend `lire` + dimensions par entrée + bouton « rééditer » + recalage/grille verrouillée).
      Bug de garde de longueur d'image trouvé en test réel et corrigé (`largeur × hauteur × 6`).
      Build esp32dev OK, 28/28 natifs, flash firmware + LittleFS OK.
- [x] 2026-12-20 — Points 2 et 3 clos : outils de dessin (pinceau 1-4, cercle, carré, remplir,
      pipette, gomme) + tracé au doigt (pointer events, `touch-action: none`, interpolation
      Bresenham). LittleFS reflashé, vérifiés sur carte réelle : série outils 16/16, test de bout
      en bout dessin → sauvegarde → réédition 9/9. Resté à faire : confirmation du tracé tactile
      réel sur téléphone par l'utilisateur.
- [x] 2026-12-20 — Point 6 clos : tempo de l'animation paramétré de bout en bout — protocole
      (octet tempo des trames D0 plus figé à 100), firmware (`speed` 0-100 sur `/api/anim`,
      sauvegarde avec ligne `speed:` dans le fichier des animations, renvoi avec le tempo
      stocké), UI (slider « tempo » câblé sur envoi, sauvegarde, réédition, export, import).
      Suite native 29/29 (test tempo ajouté), syntaxe JS OK, build esp32dev vert, firmware et
      LittleFS flashés ; carte 192.168.0.131 : 13/13 vérifications (accepté / hors bornes
      refusé / défaut 100, fichier « speed: 42 » et « speed: 100 », renvoi 200, slider servi),
      log série « tempo 30 » jusque dans la trame BLE.
- [x] 2026-12-20 — Point 7 clos : analyse de l'export Sapin2 (aucune perte de données — entrée
      stockée en fixe, 1 image) + piège des deux surfaces de dessin corrigé côté UI (libellés
      distincts, garde-fou de sauvegarde du motif pendant l'édition d'une image, bouton « ← motif
      DIY »). LittleFS reflashé, vérifié sur carte réelle (tout vert).
- [x] 2026-12-20 — Affichage de la valeur du tempo à côté du slider (`#vitesseAnimVal`, pattern
      `span.valeur` existant) : mise à jour à chaque mouvement du slider et synchro à la
      réédition ; LittleFS reflashé, vérifié sur carte réelle (7/7 : initiale 100, suit le
      slider 42 puis 7, réédition d'une entrée « speed: 42 » → affichage 42).

- [x] 2026-12-20 — Dépôt GitHub public `hellofairy-esp32-controller-autonome` créé et premier
      commit poussé (voir point 8).
- [x] 2026-12-20 — Captures d'écran de l'interface web ajoutées au README : dossier `captures/`
      (page complète, contrôles, dessin DIY avec motif peint, édition d'animation sur cdo-coeur,
      bibliothèque) et section « Aperçu de l'interface » après l'introduction.

- [x] 2026-12-20 — Point 9 clos : Spectacle (playlist DIY jouée en boucle par la carte) —
      firmware + UI + routes, carte 22/22 avec preuve série des envois, UI vérifiée au navigateur.
      Au passage : bibliothèque de la carte effacée par l'uploadfs du lot, restaurée à
      l'identique depuis l'export de sauvegarde de l'utilisateur (règle : sauvegarder la
      bibliothèque avant tout uploadfs).

- [x] 2026-12-20 — Point 10 clos : tempo du Spectacle paramétrable de 0,25 s à 4 s par pas —
      durée en centièmes côté firmware (25–400), saisie en secondes côté UI, timing porté par
      l'ESP32. Carte 15/15.

- [x] 2026-12-20 — Croix directionnelle à droite de la matrice de dessin : décale l'ensemble du
      dessin d'une case par clic (haut/bas/gauche/droite), rebouclage des bords en tore, conteneur
      de grille élargi pour garder la croix visible sur mobile 390 px (défilement horizontal pris
      en relais). UI seule (`data/index.html`), aucune route ajoutée. Vérifié : 13/13 cas de
      décalage hors carte (node), puis Playwright sur carte réelle après reflash LittleFS —
      4 directions, wrap, 20 clics = identité, tout effacer, croix collée à la grille (12 px),
      bibliothèque restaurée à l'identique (cmp octet à octet). Captures 05/06 ajoutées, 02 mise
      à jour.

Lot du 2026-12-20 : les 4 points initiaux sont traités. Point 5 (export/import) ajouté, puis
affiné sur demande (export à l'unité / en sélection / tout, import multi-fichiers) et clos le
même jour : testé sur carte réelle. Point 6 (tempo de l'animation) ajouté et clos le même jour.
Point 7 (piège motif DIY / édition d'image) ajouté et clos le même jour.
Dépôt git initialisé le même jour : dépôt public `hellofairy-esp32-controller-autonome`
(GitHub, compte `iermette`), `src/fairy_config.h` (WiFi) ignoré.