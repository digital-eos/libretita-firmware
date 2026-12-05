/*
 * LIBRETITA — boîtier WiFi pour balance Kretz Novel Eco 2
 * Firmware 1.0.0
 *
 * Quand le commerçant clôture une vente (double appui sur TOTAL), la balance
 * envoie le résumé de la vente sur sa prise RS232. Le boîtier le capte, le
 * décode, le garde en mémoire, puis l'envoie à la webapp :
 *     POST <URL>/api/devices/sales        (une requête par vente)
 *     POST <URL>/api/devices/heartbeat    (signe de vie, toutes les 5 min)
 * avec les en-têtes  X-Cle-Boitier: <cle>  et  Authorization: Bearer <secret>
 *
 * Matériel : ESP32 DevKit + module MAX3232 (HW-044) + adaptateur null modem DB9 M-M
 *   MAX3232 VCC -> 3V3   GND -> GND   TXD -> GPIO16 (RX2)   RXD -> GPIO17 (TX2)
 * Balance : menu Impresor = TM_T58 ; COMUNI en mode "A pedido". 9600 bauds 8N2.
 *
 * Bibliothèque à installer : ArduinoJson (Benoit Blanchon), version 7.
 *
 * Mise en service d'un boîtier :
 *   1. Téléverser ce programme.
 *   2. Charger sa cle + son secret avec  outils/provisionner.py  (ou la commande
 *      série  PROVISION <cle> <secret>  dans le moniteur série à 115200).
 *   3. Au magasin : se connecter au WiFi "Libretita-XXXX" avec le téléphone,
 *      la page de configuration s'ouvre ; choisir le WiFi du magasin.
 */

#include <WiFi.h>
#include <WiFiClientSecure.h>
#include <HTTPClient.h>
#include <WebServer.h>
#include <DNSServer.h>
#include <ESPmDNS.h>
#include <LittleFS.h>
#include <Preferences.h>
#include <ArduinoJson.h>
#include <sys/time.h>
#include <time.h>
#include "decodeur.h"
#include "certificats.h"

// ====================== RÉGLAGES ======================
#define FIRMWARE        "1.0.0"
#define MODELE_BALANCE  "Kretz Novel Eco 2"
#define URL_DEFAUT      "https://verduleria-saas-ten.vercel.app"
#define MDP_PORTAIL     "libretita2026"   // mot de passe du WiFi de configuration (8 car. min.) : à changer
#define PIN_RX          16
#define PIN_TX          17
#define PIN_BOUTON      0                 // bouton BOOT
#define BAUD_BALANCE    9600
#define FIN_TICKET_MS   500               // silence qui marque la fin du résumé de vente
#define MAX_TICKET      4000
#define TIMEOUT_HTTP_MS 20000             // >= 15 s demandé par la webapp
#define ESSAI_MIN_MS    5000              // délai entre essais : 5 s ...
#define ESSAI_MAX_MS    60000             // ... doublé à chaque échec, jusqu'à 60 s
#define MAX_EN_ATTENTE  800               // ventes gardées en mémoire au maximum
// ======================================================

Preferences prefs;
WebServer server(80);
DNSServer dns;

String cle, secret, wifiSsid, wifiPass, urlBase, session;
uint32_t compteur = 0;
bool modePortail = false;

String ticket;
unsigned long dernierOctet = 0;
String dernierTicket = "(aucune vente reçue depuis le démarrage)";
String dernierStatut = "-";
bool rattache = false;
int nbAttente = 0;

unsigned long prochainEssai = 0, delaiEssai = ESSAI_MIN_MS;
unsigned long prochainHeartbeat = 0, intervalleHeartbeat = 300000;
String ligneSerie;

// ------------------------------------------------------------------ heure
bool heureValide() { return time(nullptr) > 1700000000; }

String horodatage() {
  time_t t = time(nullptr);
  struct tm lt;
  localtime_r(&t, &lt);
  char buf[32];
  strftime(buf, sizeof(buf), "%Y-%m-%dT%H:%M:%S-03:00", &lt);
  return String(buf);
}

// "2026-11-15T20:28:00.123Z" ou "...+00:00" -> secondes depuis 1970
long long jourCivil(int y, unsigned m, unsigned d) {
  y -= m <= 2;
  const long long era = (y >= 0 ? y : y - 399) / 400;
  const unsigned yoe = (unsigned)(y - era * 400);
  const unsigned doy = (153 * (m + (m > 2 ? -3 : 9)) + 2) / 5 + d - 1;
  const unsigned doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
  return era * 146097 + (long long)doe - 719468;
}

bool lireIso(const char* s, time_t& out) {
  int Y, M, D, h, m, sec;
  if (!s || sscanf(s, "%d-%d-%dT%d:%d:%d", &Y, &M, &D, &h, &m, &sec) != 6) return false;
  long long e = jourCivil(Y, M, D) * 86400LL + h * 3600 + m * 60 + sec;
  const char* z = s + 19;
  while (*z == '.' || isdigit((unsigned char)*z)) z++;
  if (*z == '+' || *z == '-') {
    int oh = 0, om = 0;
    sscanf(z + 1, "%d:%d", &oh, &om);
    long off = oh * 3600 + om * 60;
    e += (*z == '+') ? -off : off;
  }
  out = (time_t)e;
  return true;
}

// ------------------------------------------------------------------ file d'attente
String nomFichier(uint32_t n) {
  char b[24];
  snprintf(b, sizeof(b), "/q/%010lu.json", (unsigned long)n);
  return String(b);
}

int compterAttente() {
  int n = 0;
  File d = LittleFS.open("/q");
  if (!d) return 0;
  for (File f = d.openNextFile(); f; f = d.openNextFile()) n++;
  return n;
}

String plusAncien() {             // nom le plus petit = vente la plus ancienne
  String min = "";
  File d = LittleFS.open("/q");
  if (!d) return "";
  for (File f = d.openNextFile(); f; f = d.openNextFile()) {
    String n = f.name();
    if (min == "" || n < min) min = n;
  }
  return min == "" ? "" : "/q/" + min;
}

void supprimerPlusAncien() {
  String p = plusAncien();
  if (p != "") { LittleFS.remove(p); nbAttente--; }
}

// ------------------------------------------------------------------ capture de la vente
void venteTerminee() {
  std::string texte = libretita::nettoyer(std::string(ticket.c_str()));
  ticket = "";
  if (texte.size() < 5) return;

  libretita::Vente v = libretita::decoder(texte);

  // id unique, jamais répété : cle + session (aléatoire, recréée si la mémoire est effacée) + compteur
  compteur++;
  prefs.putUInt("ctr", compteur);
  String id = cle + "-" + session + "-" + String(compteur);

  JsonDocument doc;
  doc["version"] = 1;
  doc["evenement"] = "vente_cloturee";
  doc["id_evenement"] = id;
  JsonObject b = doc["boitier"].to<JsonObject>();
  b["cle"] = cle;
  b["firmware"] = FIRMWARE;
  b["modele_balance"] = MODELE_BALANCE;
  if (heureValide()) doc["horodatage_boitier"] = horodatage();
  else doc["horodatage_boitier"] = nullptr;
  libretita::remplirJson(doc["vente"].to<JsonObject>(), v);
  doc["ticket_brut"] = texte;

  if (nbAttente >= MAX_EN_ATTENTE) supprimerPlusAncien();   // mémoire pleine : on sacrifie la plus ancienne
  File f = LittleFS.open(nomFichier(compteur), FILE_WRITE, true);
  if (f) { serializeJson(doc, f); f.close(); nbAttente++; }

  dernierTicket = String(texte.c_str());
  Serial.printf("=== VENTE %s (reconnue=%d, total=%.2f) ===\n%s\n", id.c_str(), v.reconnue, v.total, texte.c_str());
  prochainEssai = 0;   // envoyer tout de suite
}

// ------------------------------------------------------------------ HTTP
// Renvoie le code HTTP (ou <0 si pas de réponse). Remplit "reponse".
int post(const String& chemin, const String& corps, String& reponse) {
  if (WiFi.status() != WL_CONNECTED || cle == "" || secret == "") return -1;
  String url = urlBase + chemin;
  HTTPClient http;
  WiFiClientSecure sec;
  WiFiClient clair;
  bool ok;
  if (url.startsWith("https://")) { sec.setCACert(CERTIFICATS_RACINES); ok = http.begin(sec, url); }
  else ok = http.begin(clair, url);   // http:// seulement pour les tests en local
  if (!ok) return -2;
  http.setTimeout(TIMEOUT_HTTP_MS);
  http.setConnectTimeout(TIMEOUT_HTTP_MS);
  http.addHeader("Content-Type", "application/json");
  http.addHeader("X-Cle-Boitier", cle);
  http.addHeader("Authorization", "Bearer " + secret);
  int code = http.POST(corps);
  reponse = code > 0 ? http.getString() : "";
  http.end();
  return code;
}

void envoyerVentes() {
  if (nbAttente <= 0 || millis() < prochainEssai) return;
  String chemin = plusAncien();
  if (chemin == "") { nbAttente = 0; return; }
  File f = LittleFS.open(chemin, FILE_READ);
  String corps = f.readString();
  f.close();

  String rep;
  int code = post("/api/devices/sales", corps, rep);
  JsonDocument r;
  deserializeJson(r, rep);                         // champs inconnus ignorés
  if (code >= 200 && code < 300) {
    LittleFS.remove(chemin); nbAttente--;
    dernierStatut = String("envoyée (") + (r["statut"] | "ok") + ")";
    if (!r["boitier_rattache"].isNull()) rattache = r["boitier_rattache"].as<bool>();
    if (!r["avertissement"].isNull()) Serial.println("Avertissement serveur : " + rep);
    delaiEssai = ESSAI_MIN_MS;
    prochainEssai = millis() + 200;                // vente suivante presque tout de suite
  } else if (code == 400) {
    LittleFS.remove(chemin); nbAttente--;          // refus définitif
    dernierStatut = "refusée (400) : " + rep;
    prochainEssai = millis() + 200;
  } else {
    dernierStatut = code == 401 ? String("non autorisée (401) : vérifier cle/secret")
                                : "échec (" + String(code) + "), nouvel essai dans " + String(delaiEssai / 1000) + " s";
    prochainEssai = millis() + delaiEssai;
    delaiEssai = min((unsigned long)ESSAI_MAX_MS, delaiEssai * 2);
  }
  Serial.println("Envoi " + chemin + " -> " + String(code) + " " + rep);
}

void heartbeat() {
  if (millis() < prochainHeartbeat) return;
  prochainHeartbeat = millis() + intervalleHeartbeat;
  if (WiFi.status() != WL_CONNECTED || secret == "") return;

  JsonDocument doc;
  doc["version"] = 1;
  JsonObject b = doc["boitier"].to<JsonObject>();
  b["cle"] = cle; b["firmware"] = FIRMWARE; b["modele_balance"] = MODELE_BALANCE;
  doc["rssi"] = WiFi.RSSI();
  doc["ip_locale"] = WiFi.localIP().toString();
  doc["ventes_en_attente"] = nbAttente;
  doc["uptime_s"] = millis() / 1000;
  String corps, rep;
  serializeJson(doc, corps);
  int code = post("/api/devices/heartbeat", corps, rep);
  Serial.println("Heartbeat -> " + String(code) + " " + rep);
  if (code < 200 || code >= 300) return;

  JsonDocument r;
  if (deserializeJson(r, rep)) return;
  if (!r["boitier_rattache"].isNull()) rattache = r["boitier_rattache"].as<bool>();
  long iv = r["intervalle_s"] | 300;
  intervalleHeartbeat = (unsigned long)constrain(iv, 60L, 3600L) * 1000UL;
  prochainHeartbeat = millis() + intervalleHeartbeat;
  time_t t;
  if (!heureValide() && lireIso(r["heure_serveur"] | "", t)) {   // NTP pas encore là : on prend l'heure du serveur
    struct timeval tv = { t, 0 };
    settimeofday(&tv, nullptr);
    Serial.println("Heure réglée par le serveur : " + horodatage());
  }
  // futurs champs "reglages" / "mise_a_jour" : ignorés pour l'instant
}

// ------------------------------------------------------------------ pages web locales
String echapper(String s) { s.replace("&", "&amp;"); s.replace("<", "&lt;"); s.replace("'", "&#39;"); return s; }

const char* STYLE =
  "<meta charset='utf-8'><meta name='viewport' content='width=device-width,initial-scale=1'>"
  "<style>body{font-family:sans-serif;max-width:480px;margin:auto;padding:16px;color:#222}"
  "input,select{width:100%;padding:10px;margin:4px 0 14px;box-sizing:border-box;font-size:16px}"
  "button{width:100%;padding:12px;font-size:16px;background:#2e7d32;color:#fff;border:0;border-radius:6px}"
  ".cle{font-size:26px;font-weight:bold;letter-spacing:3px;background:#eee;padding:10px;text-align:center}"
  ".ok{color:#2e7d32}.ko{color:#c62828}pre{background:#f2f2f2;padding:8px;font-size:12px;overflow:auto}</style>";

void pageConfig() {
  int n = WiFi.scanNetworks();
  String options;
  for (int i = 0; i < n; i++) {
    String s = WiFi.SSID(i);
    if (s == "" || options.indexOf("value='" + echapper(s) + "'") >= 0) continue;
    options += "<option value='" + echapper(s) + "'>";
  }
  String h = String("<!DOCTYPE html><html><head>") + STYLE + "<title>Libretita</title></head><body>"
    "<h2>Libretita — configuration</h2>"
    "<p>Boîtier :</p><div class='cle'>" + (cle == "" ? String("NON PROVISIONNÉ") : cle) + "</div>"
    + (secret == "" ? "<p class='ko'>Ce boîtier n'a pas encore reçu sa cle et son secret.</p>" : "") +
    "<form method='POST' action='/enregistrer'>"
    "<label>WiFi du magasin (2,4 GHz)</label><input name='ssid' list='reseaux' value='" + echapper(wifiSsid) + "' required>"
    "<datalist id='reseaux'>" + options + "</datalist>"
    "<label>Mot de passe du WiFi</label><input name='pass' type='password' placeholder='(inchangé si vide)'>"
    "<label>Adresse de la webapp</label><input name='url' value='" + echapper(urlBase) + "'>"
    "<button>Enregistrer</button></form></body></html>";
  server.send(200, "text/html", h);
}

void enregistrer() {
  String s = server.arg("ssid"), p = server.arg("pass"), u = server.arg("url");
  s.trim(); u.trim();
  while (u.endsWith("/")) u.remove(u.length() - 1);
  if (s.length()) { wifiSsid = s; prefs.putString("ssid", s); }
  if (p.length()) { wifiPass = p; prefs.putString("pass", p); }
  if (u.startsWith("http")) { urlBase = u; prefs.putString("url", u); }
  server.send(200, "text/html", String("<html><head>") + STYLE + "</head><body>"
    "<h3>Enregistré.</h3><p>Le boîtier se connecte à « " + echapper(wifiSsid) + " ». "
    "Si la connexion réussit, ce réseau de configuration disparaîtra dans une minute.</p></body></html>");
  delay(500);
  WiFi.begin(wifiSsid.c_str(), wifiPass.c_str());
}

void pageEtat() {
  if (modePortail) { pageConfig(); return; }
  String h = String("<!DOCTYPE html><html><head>") + STYLE +
    "<meta http-equiv='refresh' content='10'><title>Libretita</title></head><body>"
    "<h2>Libretita</h2><div class='cle'>" + cle + "</div><p>"
    "WiFi : " + echapper(wifiSsid) + " (" + String(WiFi.RSSI()) + " dBm)<br>"
    "Webapp : " + echapper(urlBase) + "<br>"
    "Rattaché à un commerçant : " + (rattache ? "<b class='ok'>oui</b>" : "<b class='ko'>pas encore</b>") + "<br>"
    "Ventes en attente d'envoi : " + String(nbAttente) + "<br>"
    "Dernier envoi : " + echapper(dernierStatut) + "<br>"
    "Heure : " + (heureValide() ? horodatage() : String("pas encore synchronisée")) + "<br>"
    "Firmware : " FIRMWARE "</p>"
    "<h3>Dernière vente reçue de la balance</h3><pre>" + echapper(dernierTicket) + "</pre>"
    "<p><a href='/config'>Changer le WiFi</a></p></body></html>";
  server.send(200, "text/html", h);
}

void pasTrouve() {          // portail captif : toute adresse ramène à la configuration
  if (modePortail) {
    server.sendHeader("Location", "http://192.168.4.1/");
    server.send(302, "text/plain", "");
  } else server.send(404, "text/plain", "introuvable");
}

void ouvrirPortail() {
  modePortail = true;
  WiFi.mode(WIFI_AP_STA);
  String nom = "Libretita-" + (cle.length() >= 4 ? cle.substring(0, 4) : String((uint32_t)ESP.getEfuseMac(), HEX).substring(0, 4));
  WiFi.softAP(nom.c_str(), MDP_PORTAIL);
  dns.start(53, "*", WiFi.softAPIP());
  if (wifiSsid.length()) WiFi.begin(wifiSsid.c_str(), wifiPass.c_str());   // continue d'essayer en fond
  Serial.println("Portail de configuration : WiFi " + nom + " / " MDP_PORTAIL " -> http://192.168.4.1");
}

void fermerPortail() {
  dns.stop();
  WiFi.softAPdisconnect(true);
  WiFi.mode(WIFI_STA);
  modePortail = false;
  Serial.println("Portail fermé, connecté à " + wifiSsid);
}

// ------------------------------------------------------------------ commandes par le câble USB
void commandeSerie(String l) {
  l.trim();
  if (l.startsWith("PROVISION ")) {
    int sp = l.indexOf(' ', 10);
    String c = l.substring(10, sp), s = sp > 0 ? l.substring(sp + 1) : "";
    c.trim(); s.trim(); c.toUpperCase(); s.toLowerCase();
    bool okC = c.length() >= 4 && c.length() <= 32, okS = s.length() == 64;
    for (char ch : c) okC &= isalnum((unsigned char)ch);
    for (char ch : s) okS &= isxdigit((unsigned char)ch);
    if (!okC || !okS) { Serial.println("ERREUR format : PROVISION <cle> <secret 64 hexa>"); return; }
    prefs.putString("cle", c); prefs.putString("secret", s);
    cle = c; secret = s;
    Serial.println("OK PROVISION " + cle);
  } else if (l.startsWith("URL ")) {
    String u = l.substring(4); u.trim();
    while (u.endsWith("/")) u.remove(u.length() - 1);
    urlBase = u; prefs.putString("url", u);
    Serial.println("OK URL " + u);
  } else if (l == "INFO") {
    Serial.printf("INFO cle=%s secret=%s wifi=%s connecte=%d url=%s attente=%d firmware=%s\n",
      cle.c_str(), secret == "" ? "absent" : "present", wifiSsid.c_str(), WiFi.status() == WL_CONNECTED,
      urlBase.c_str(), nbAttente, FIRMWARE);
  } else if (l == "REDEMARRER") {
    ESP.restart();
  } else if (l.length()) {
    Serial.println("Commandes : PROVISION <cle> <secret> | URL <adresse> | INFO | REDEMARRER");
  }
}

// ------------------------------------------------------------------ démarrage
void setup() {
  Serial.begin(115200);
  Serial2.setRxBufferSize(8192);             // la balance peut parler pendant un envoi HTTP
  Serial2.begin(BAUD_BALANCE, SERIAL_8N2, PIN_RX, PIN_TX);
  pinMode(PIN_BOUTON, INPUT_PULLUP);
  LittleFS.begin(true);
  LittleFS.mkdir("/q");
  nbAttente = compterAttente();

  prefs.begin("libretita", false);
  cle = prefs.getString("cle", "");
  secret = prefs.getString("secret", "");
  wifiSsid = prefs.getString("ssid", "");
  wifiPass = prefs.getString("pass", "");
  urlBase = prefs.getString("url", URL_DEFAUT);
  compteur = prefs.getUInt("ctr", 0);
  session = prefs.getString("sess", "");
  if (session == "") {
    char b[9];
    snprintf(b, sizeof(b), "%08lx", (unsigned long)esp_random());
    session = b;
    prefs.putString("sess", session);
  }
  Serial.printf("\nLibretita %s  cle=%s  ventes en attente=%d\n", FIRMWARE, cle.c_str(), nbAttente);

  configTzTime("<-03>3", "pool.ntp.org", "time.google.com");

  unsigned long t0 = millis();
  bool forcer = false;
  while (digitalRead(PIN_BOUTON) == LOW) { if (millis() - t0 > 3000) { forcer = true; break; } delay(10); }

  if (!forcer && wifiSsid.length()) {
    WiFi.mode(WIFI_STA);
    WiFi.setAutoReconnect(true);
    WiFi.begin(wifiSsid.c_str(), wifiPass.c_str());
    t0 = millis();
    while (WiFi.status() != WL_CONNECTED && millis() - t0 < 20000) delay(250);
  }
  if (WiFi.status() == WL_CONNECTED) {
    Serial.println("WiFi OK : " + WiFi.localIP().toString() + "  -> http://libretita.local");
    MDNS.begin("libretita");
  } else {
    ouvrirPortail();   // les ventes continuent d'être captées et gardées en mémoire
  }

  server.on("/", pageEtat);
  server.on("/config", pageConfig);
  server.on("/enregistrer", HTTP_POST, enregistrer);
  server.onNotFound(pasTrouve);
  server.begin();
  prochainHeartbeat = millis() + 3000;
}

void loop() {
  if (modePortail) dns.processNextRequest();
  server.handleClient();

  // 1) Lecture de la balance
  while (Serial2.available()) {
    char c = Serial2.read();
    dernierOctet = millis();
    if (ticket.length() < MAX_TICKET) ticket += c;
  }
  // 2) Silence après des données = fin du résumé de vente -> on l'enregistre
  if (ticket.length() && millis() - dernierOctet > FIN_TICKET_MS) venteTerminee();

  // 3) Commandes reçues par le câble USB (provisionnement)
  while (Serial.available()) {
    char c = Serial.read();
    if (c == '\n' || c == '\r') { commandeSerie(ligneSerie); ligneSerie = ""; }
    else if (ligneSerie.length() < 200) ligneSerie += c;
  }

  // 4) Portail ouvert mais WiFi du magasin retrouvé et personne sur le portail : on le ferme
  static unsigned long connecteDepuis = 0;
  if (modePortail) {
    if (WiFi.status() == WL_CONNECTED && WiFi.softAPgetStationNum() == 0) {
      if (!connecteDepuis) connecteDepuis = millis();
      if (millis() - connecteDepuis > 60000) { fermerPortail(); MDNS.begin("libretita"); }
    } else connecteDepuis = 0;
    if (WiFi.status() != WL_CONNECTED) return;   // pas d'envoi tant qu'on n'est pas connecté
  }

  // 5) Envoi des ventes et signe de vie
  envoyerVentes();
  heartbeat();
}
