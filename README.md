# Libretita — firmware du boîtier (v1.0.0)

Le boîtier se branche sur la prise RS232 d'une balance Kretz Novel Eco 2. À chaque vente clôturée (double appui sur TOTAL), il envoie la vente à la webapp.

## Contenu

| Fichier | Rôle |
|---|---|
| `libretita/libretita.ino` | Programme principal : capture, file d'attente, envoi, heartbeat, portail WiFi |
| `libretita/decodeur.h` | Décodage du résumé de vente de la balance |
| `libretita/certificats.h` | Certificats racines HTTPS : GTS Root R1, ISRG Root X1 et X2 |
| `outils/provisionner.py` | Charge la `cle` et le `secret` d'un boîtier depuis le CSV de la webapp |
| `tests/test_decodeur.cpp` | Test du décodeur sur ordinateur |
| `platformio.ini` | Compilation avec PlatformIO, en option |

## 1. Installer le programme sur l'ESP32 (Arduino IDE)

1. Dans **Gestionnaire de cartes**, installer **esp32** (Espressif), version 3.x.
2. Dans **Gestionnaire de bibliothèques**, installer **ArduinoJson** (Benoit Blanchon), version 7.
3. Ouvrir `libretita/libretita.ino`. Les deux fichiers `.h` doivent rester dans le même dossier.
4. Choisir la carte **ESP32 Dev Module** et le bon port, puis **Téléverser**.

Si l'ordinateur ne voit pas l'ESP32, essayer un autre câble USB qui transmet les données, ou installer le pilote CH340 ou CP2102 selon la puce de la carte.

## 2. Charger la cle et le secret (une fois par boîtier)

```
npm run device:create -- 20          # côté webapp, produit boitiers.csv
pip install pyserial
python outils/provisionner.py boitiers.csv
```

- Le script prend la prochaine cle libre, l'envoie au boîtier et vérifie sa réponse.
- Il ajoute la ligne de l'étiquette (cle, code d'activation, lien du QR code) dans `etiquettes.csv`. **Le secret n'est jamais sur l'étiquette.**
- Gardez `boitiers.csv` en lieu sûr : les secrets ne peuvent pas être retrouvés.

Sans le script, on peut aussi taper dans le moniteur série (115200 bauds) : `PROVISION <cle> <secret>`. Les autres commandes sont `INFO`, `URL <adresse>` et `REDEMARRER`.

## 3. Installation au magasin

1. Régler la balance : **Impresor = TM_T58**, et **COMUNI** en mode « A pedido ».
2. Brancher dans cet ordre : balance → adaptateur null modem → module MAX3232 → 4 fils Dupont → ESP32 → chargeur USB.
3. Avec le téléphone, se connecter au WiFi **Libretita-XXXX** (mot de passe `libretita2026`). La page de configuration s'ouvre toute seule ; sinon, aller sur http://192.168.4.1.
4. Choisir le WiFi du magasin (2,4 GHz) et faire saisir le mot de passe par le commerçant. Le réseau Libretita disparaît une minute après la connexion.
5. Le commerçant scanne le QR de l'étiquette, ou saisit la cle et le code dans *Configuración → Equipos de balanza*.
6. Faire une vente test, puis vérifier qu'elle apparaît dans *Ventas*. L'état du boîtier est visible sur http://libretita.local depuis le WiFi du magasin.

Pour changer de WiFi : maintenir le bouton **BOOT** 3 s au démarrage, ou ouvrir http://libretita.local/config.

## Comportement (conforme à la fiche de la webapp)

- **Envoi :** `POST <URL>/api/devices/sales`, avec les en-têtes `X-Cle-Boitier` et `Authorization: Bearer <secret>`.
- **Réponses :**
  - 2xx : la vente est effacée de la mémoire ;
  - 400 : la vente est effacée (refus définitif) ;
  - tout autre code ou aucune réponse : la vente est gardée et renvoyée plus tard, avec un délai qui double de 5 s jusqu'à 60 s au maximum.
- **Délai d'attente HTTP :** 20 s.
- **`id_evenement` :** `<cle>-<session>-<compteur>`. Le compteur est gardé en NVS. La session est un nombre aléatoire recréé si la mémoire est effacée, donc un id ne se répète jamais.
- **Mémoire :** jusqu'à 800 ventes gardées dans la flash. Elles survivent aux coupures de courant et de WiFi.
- **Heure :** synchronisée par NTP (fuseau America/Buenos_Aires). Si NTP échoue, le boîtier prend l'`heure_serveur` du heartbeat. `horodatage_boitier` vaut `null` tant que l'heure est inconnue.
- **Heartbeat :** `POST <URL>/api/devices/heartbeat`, à l'intervalle `intervalle_s` renvoyé par le serveur (par défaut 300 s, limité entre 60 et 3600 s).
- **Champs inconnus :** ceux des réponses sont ignorés (`reglages` et `mise_a_jour` sont prévus plus tard).
- **Résumé non reconnu :** si le texte reçu n'est pas une vente (rapport de totaux, texte inconnu), il est envoyé avec les champs de `vente` à `null` et `ticket_brut` rempli.
- **Données pendant un envoi :** un tampon série de 8 Ko garde ce que la balance envoie pendant que le boîtier attend la réponse du serveur.

## Test du décodeur sur ordinateur

```
cd tests && g++ -std=c++17 -I<dossier contenant ArduinoJson.h> test_decodeur.cpp -o t && ./t
```
