/*
 * PixBleep — firmware maison pour une matrice de LED adressables (WS2811)
 * récupérée d'une guirlande, montée en panneau (par défaut 14 x 7 = 98 LED).
 * Cible : Wemos D1 mini (ESP8266).
 *
 *  - Portail captif au premier démarrage (point d'accès PixBleep-XXXXXX), en français
 *  - Après la connexion : le point d'accès reste ~3 min et indique l'adresse
 *    de l'appareil (http://<nom>.local et http://<IP>) ; l'IP défile aussi sur la matrice
 *  - Mises à jour par le Wi-Fi (OTA) : PlatformIO/espota et page web /update
 *  - Horloge (NTP), date, température et météo (Open-Meteo, sans clé)
 *  - Messages envoyés depuis le téléphone (page web), texte défilant
 *  - Dimensions, sens du serpentin, ordre des couleurs réglables depuis /config
 *
 * CÂBLAGE (D1 mini) :
 *   ruban DATA  -> broche RX (GPIO3), via une résistance ~330 Ω
 *   ruban GND   -> GND (masse commune avec l'alimentation 5 V)
 *   ruban +5V   -> 5 V de la guirlande (et 5V du D1 mini pour l'alimenter)
 *   Le pilotage se fait en DMA sur RX : affichage stable même avec le Wi-Fi.
 *
 * LUMINOSITÉ AUTOMATIQUE (facultatif) : photorésistance (LDR) sur A0
 *   3V3 -> LDR -> A0 (2 fils suffisent : le D1 mini a déjà 220 k + 100 k entre A0 et GND)
 *   Facultatif : résistance 22–100 kΩ entre A0 et GND pour plus de précision dans le noir.
 *   N'utiliser que le 3V3 (jamais le 5 V) : le D1 mini mesure 0 à 3,2 V sur A0.
 */
#include <Arduino.h>
#include <ESP8266WiFi.h>
#include <ESP8266WebServer.h>
#include <ESP8266mDNS.h>
#include <ArduinoOTA.h>
#include <WiFiManager.h>
#include <ESP8266HTTPClient.h>
#include <WiFiClientSecureBearSSL.h>
#include <ArduinoJson.h>
#include <LittleFS.h>
#include <NeoPixelBus.h>
#include <time.h>
#include <vector>
#include "font5x7.h"

#ifndef DEFAULT_MATRIX_W
#define DEFAULT_MATRIX_W 14
#endif
#ifndef DEFAULT_MATRIX_H
#define DEFAULT_MATRIX_H 7
#endif
#ifndef DEFAULT_SERPENTINE
#define DEFAULT_SERPENTINE 1
#endif
#ifndef LAUNCHER_URL
#define LAUNCHER_URL "https://edumontet.github.io/pixbleep/"
#endif
#ifndef DEFAULT_OTA_PASS
#define DEFAULT_OTA_PASS "pixbleep"
#endif

// FW_BUILD est fourni par le CI GitHub (numéro de build). 0 = compilé à la main.
#ifndef FW_BUILD
#define FW_BUILD 0
#endif
#define PB_STR2(x) #x
#define PB_STR(x) PB_STR2(x)
static const char *FW_VERSION = "1.1." PB_STR(FW_BUILD);
static const int MAXLEDS = 200;

// Pilotage DMA : la broche de données est forcément RX/GPIO3 sur l'ESP8266.
NeoPixelBus<NeoRgbFeature, NeoEsp8266Dma800KbpsMethod> strip(MAXLEDS);
uint8_t fb[MAXLEDS * 3];   // tampon image (R,G,B par LED) avant luminosité/limite

String urlEncode(const String &s);

// ---------------------------------------------------------------------------
struct Config {
  uint8_t w, h;
  bool    serpentine, flipX, flipY;
  bool    fromEnd;      // true : A1 (en haut à gauche) = DERNIÈRE LED du ruban
  uint8_t leds;         // nombre total de LED sur le ruban (≥ w×h)
  uint8_t first;        // n° de la 1re LED de la grille (les précédentes sont hors grille)
  uint8_t colorOrder;   // 0=RGB 1=RBG 2=GRB 3=GBR 4=BRG 5=BGR
  uint8_t brightness;   // 0..255
  uint16_t maxMa;       // plafond de courant estimé (mA)
  bool    autoBri;      // luminosité réglée par la photorésistance (A0)
  uint8_t briMin, briMax;     // luminosité dans le noir / en pleine lumière
  uint16_t ldrDark, ldrLight; // lecture A0 (0..1023) considérée comme « noir » / « pleine lumière »
  uint8_t ldrSpeed;     // réactivité 1 (très lente) .. 10 (immédiate)
  uint8_t r, g, b;
  uint16_t scrollMs;    // ms par colonne (1 à 300)
  bool    h24, rainbow;
  String  tz, city, hostname, otaPass;
  String  rkey;         // code secret de l'accès par Internet
  bool    remote;       // accès par Internet activé
  uint8_t mode;         // 0 = défilement, 1 = heure fixe, 2 = heure fixe + infos, 3 = écrans fixes, 4 = heure en grand
  uint8_t bigH[3], bigM[3], bigS[3];   // mode 4 : couleurs heures / minutes / secondes
  uint8_t bigSec;       // mode 4 : les secondes passent toutes les N s (0 = jamais)
  uint8_t pageSec;      // mode 3 : durée de chaque écran (s)
  uint8_t info;         // infos affichées (bits INF_*)
  uint8_t every;        // mode 2 : infos toutes les N minutes
  bool    multi;        // une couleur par info
  String  port;         // port pour la marée
  float   portLat, portLon;
} cfg;

// WiFiManager dont on rend accessible la page d'accueil du portail
class PixWM : public WiFiManager {
public:
  void rootPage() { handleRoot(); }
};
PixWM wm;
ESP8266WebServer server(80);
bool serverStarted = false, otaStarted = false, portalActive = false;
char apName[32];

// Phase « Connecté ! » : le point d'accès reste ouvert un moment après la connexion
const uint32_t AP_LINGER_MS = 180000UL;   // 3 minutes maximum
uint32_t portalConnectedAt = 0;           // 0 = pas (encore) connecté via le portail
uint32_t apLastStation = 0;
bool     finishPortalNow = false;

// Message temporaire en tête du texte défilant (ex. adresse IP)
String   notice;
uint32_t noticeUntil = 0;

float   wxTemp = NAN;
int     wxCode = -1;
double  wxLat = NAN, wxLon = NAN;
uint32_t wxLastFetch = 0;
bool    wxGeocoded = false;

std::vector<String> messages;
std::vector<uint8_t> colBuf;   // colonnes du texte (bit0 = ligne du haut)
std::vector<uint8_t> colCol;   // couleur de chaque colonne (index PALETTE)
uint8_t curCol = 0;            // couleur en cours pour pushText/pushIcon
bool infoActive = true;        // modes fixes : un passage des infos est en cours
int    scrollPos = 0;
uint32_t lastStep = 0, marqueeBuiltAt = 0;

// ---------------------------------------------------------------------------
// Configuration & messages en LittleFS (JSON)
// ---------------------------------------------------------------------------
// « #38bdf8 » <-> {0x38,0xbd,0xf8}
bool hexToRgb(const char *s, uint8_t o[3]) {
  if (*s == '#') s++;
  if (strlen(s) != 6) return false;
  long v = strtol(s, nullptr, 16);
  o[0] = (v >> 16) & 0xFF; o[1] = (v >> 8) & 0xFF; o[2] = v & 0xFF;
  return true;
}
String rgbToHex(const uint8_t c[3]) { char b[8]; snprintf(b, sizeof(b), "#%02x%02x%02x", c[0], c[1], c[2]); return b; }

void setDefaults() {
  cfg.w = DEFAULT_MATRIX_W; cfg.h = DEFAULT_MATRIX_H;
  cfg.serpentine = DEFAULT_SERPENTINE; cfg.flipY = false;
  // Câblage d'Eric (photo du 19 déc.) : LED 0-1 hors grille près de la carte, puis A1→A14 (LED 2 à 15),
  // B14→B1 (16 à 29)… en serpentin, jusqu'à G14 (LED 99).
  cfg.fromEnd = false; cfg.leds = 100; cfg.first = 2; cfg.flipX = false;
  cfg.colorOrder = 0; cfg.brightness = 40; cfg.maxMa = 1500;
  cfg.autoBri = false; cfg.briMin = 4; cfg.briMax = 120; cfg.ldrDark = 100; cfg.ldrLight = 950; cfg.ldrSpeed = 5;
  cfg.r = 0; cfg.g = 160; cfg.b = 255; cfg.scrollMs = 45;
  cfg.h24 = true; cfg.rainbow = false;
  cfg.tz = "CET-1CEST,M3.5.0,M10.5.0/3"; cfg.city = "Rennes";
  char hn[24]; snprintf(hn, sizeof(hn), "pixbleep-%06x", ESP.getChipId()); cfg.hostname = hn;
  cfg.otaPass = DEFAULT_OTA_PASS;
  cfg.rkey = ""; cfg.remote = true;
  cfg.bigH[0] = 0x38; cfg.bigH[1] = 0xbd; cfg.bigH[2] = 0xf8;   // cyan
  cfg.bigM[0] = 0xfb; cfg.bigM[1] = 0xbf; cfg.bigM[2] = 0x24;   // jaune
  cfg.bigS[0] = 0xf4; cfg.bigS[1] = 0x72; cfg.bigS[2] = 0xb6;   // rose
  cfg.bigSec = 15;
  cfg.mode = 2; cfg.pageSec = 5; cfg.info = 0x7F; cfg.every = 1; cfg.multi = true;
  cfg.port = "Saint-Malo"; cfg.portLat = 48.6493f; cfg.portLon = -2.0257f;
}

void loadConfig() {
  setDefaults();
  File f = LittleFS.open("/config.json", "r");
  if (!f) return;
  JsonDocument d;
  if (!deserializeJson(d, f)) {
    cfg.w = d["w"] | cfg.w; cfg.h = d["h"] | cfg.h;
    cfg.serpentine = d["serp"] | cfg.serpentine;
    cfg.flipX = d["flipx"] | cfg.flipX; cfg.flipY = d["flipy"] | cfg.flipY;
    cfg.fromEnd = d["fend"] | cfg.fromEnd; cfg.leds = d["leds"] | cfg.leds; cfg.first = d["first"] | cfg.first;
    cfg.colorOrder = d["ord"] | cfg.colorOrder;
    cfg.brightness = d["bri"] | cfg.brightness;
    cfg.maxMa = d["mA"] | cfg.maxMa;
    cfg.autoBri = d["abri"] | cfg.autoBri;
    cfg.briMin = d["bmin"] | cfg.briMin; cfg.briMax = d["bmax"] | cfg.briMax;
    cfg.ldrDark = d["ldk"] | cfg.ldrDark; cfg.ldrLight = d["llt"] | cfg.ldrLight;
    cfg.ldrSpeed = d["lspd"] | cfg.ldrSpeed;
    if ((d["cv"] | 0) < 6 && cfg.ldrDark == 40 && cfg.ldrLight == 800) { cfg.ldrDark = 100; cfg.ldrLight = 950; }   // LDR seule sur A0
    cfg.r = d["r"] | cfg.r; cfg.g = d["g"] | cfg.g; cfg.b = d["b"] | cfg.b;
    cfg.scrollMs = d["spd"] | cfg.scrollMs;
    cfg.h24 = d["h24"] | cfg.h24; cfg.rainbow = d["rbow"] | cfg.rainbow;
    cfg.tz = (const char*)(d["tz"] | cfg.tz.c_str());
    cfg.city = (const char*)(d["city"] | cfg.city.c_str());
    cfg.hostname = (const char*)(d["host"] | cfg.hostname.c_str());
    cfg.otaPass = (const char*)(d["ota"] | cfg.otaPass.c_str());
    cfg.rkey = (const char*)(d["rkey"] | ""); cfg.remote = d["remote"] | cfg.remote;
    hexToRgb(d["kh"] | "", cfg.bigH); hexToRgb(d["km"] | "", cfg.bigM); hexToRgb(d["ks"] | "", cfg.bigS);
    cfg.bigSec = d["bsec"] | cfg.bigSec;
    cfg.mode = d["mode"] | cfg.mode; cfg.info = d["info"] | cfg.info; cfg.pageSec = d["psec"] | cfg.pageSec;
    if ((d["cv"] | 0) < 2) { cfg.h24 = true; cfg.info |= 0x40; }   // passage en 24 h, nouvelle info « dans 20 min »
    if ((d["cv"] | 0) < 5) {   // câblage d'Eric vérifié sur photo (19 déc. 2026)
      cfg.serpentine = true; cfg.flipX = false; cfg.flipY = false; cfg.fromEnd = false; cfg.leds = 100; cfg.first = 2;
    }
    cfg.every = d["every"] | cfg.every; cfg.multi = d["multi"] | cfg.multi;
    cfg.port = (const char*)(d["port"] | cfg.port.c_str());
    cfg.portLat = d["plat"] | cfg.portLat; cfg.portLon = d["plon"] | cfg.portLon;
  }
  f.close();
  if (cfg.w < 1 || cfg.w > 60) cfg.w = DEFAULT_MATRIX_W;
  if (cfg.h < 1 || cfg.h > 20) cfg.h = DEFAULT_MATRIX_H;
  if ((int)cfg.w * cfg.h > MAXLEDS) { cfg.w = DEFAULT_MATRIX_W; cfg.h = DEFAULT_MATRIX_H; }
  if (cfg.first > 50) cfg.first = 0;
  if (cfg.leds < cfg.first + cfg.w * cfg.h || cfg.leds > MAXLEDS) cfg.leds = (cfg.first + cfg.w * cfg.h > 100) ? cfg.first + cfg.w * cfg.h : 100;
  if (cfg.scrollMs < 1 || cfg.scrollMs > 300) cfg.scrollMs = 45;
  if (cfg.mode > 4) cfg.mode = 2;
  if (cfg.bigSec > 30) cfg.bigSec = 15;
  if (cfg.pageSec < 2 || cfg.pageSec > 60) cfg.pageSec = 5;
  if (cfg.every < 1 || cfg.every > 60) cfg.every = 1;
  cfg.briMin = constrain(cfg.briMin, 1, 220); cfg.briMax = constrain(cfg.briMax, 1, 220);
  if (cfg.ldrDark > 1023) cfg.ldrDark = 100;
  if (cfg.ldrLight > 1023) cfg.ldrLight = 950;
  if (cfg.ldrSpeed < 1 || cfg.ldrSpeed > 10) cfg.ldrSpeed = 5;
}

void saveConfig() {
  JsonDocument d;
  d["w"] = cfg.w; d["h"] = cfg.h; d["serp"] = cfg.serpentine;
  d["flipx"] = cfg.flipX; d["flipy"] = cfg.flipY; d["ord"] = cfg.colorOrder;
  d["bri"] = cfg.brightness; d["mA"] = cfg.maxMa;
  d["abri"] = cfg.autoBri; d["bmin"] = cfg.briMin; d["bmax"] = cfg.briMax;
  d["ldk"] = cfg.ldrDark; d["llt"] = cfg.ldrLight; d["lspd"] = cfg.ldrSpeed;
  d["r"] = cfg.r; d["g"] = cfg.g; d["b"] = cfg.b; d["spd"] = cfg.scrollMs;
  d["h24"] = cfg.h24; d["rbow"] = cfg.rainbow;
  d["tz"] = cfg.tz; d["city"] = cfg.city; d["host"] = cfg.hostname; d["ota"] = cfg.otaPass;
  d["rkey"] = cfg.rkey; d["remote"] = cfg.remote;
  d["fend"] = cfg.fromEnd; d["leds"] = cfg.leds; d["first"] = cfg.first;
  d["cv"] = 6; d["psec"] = cfg.pageSec;
  d["kh"] = rgbToHex(cfg.bigH); d["km"] = rgbToHex(cfg.bigM); d["ks"] = rgbToHex(cfg.bigS); d["bsec"] = cfg.bigSec;
  d["mode"] = cfg.mode; d["info"] = cfg.info; d["every"] = cfg.every; d["multi"] = cfg.multi;
  d["port"] = cfg.port; d["plat"] = cfg.portLat; d["plon"] = cfg.portLon;
  File f = LittleFS.open("/config.json", "w");
  if (f) { serializeJson(d, f); f.close(); }
}

void loadMessages() {
  messages.clear();
  File f = LittleFS.open("/messages.json", "r");
  if (!f) return;
  JsonDocument d;
  if (!deserializeJson(d, f))
    for (JsonVariant v : d.as<JsonArray>()) messages.push_back(String((const char*)v));
  f.close();
}
void saveMessages() {
  JsonDocument d;
  JsonArray a = d.to<JsonArray>();
  for (auto &m : messages) a.add(m);
  File f = LittleFS.open("/messages.json", "w");
  if (f) { serializeJson(d, f); f.close(); }
}

// ---------------------------------------------------------------------------
// Matrice
// ---------------------------------------------------------------------------
int xyToIndex(int x, int y) {
  if (cfg.flipX) x = cfg.w - 1 - x;
  if (cfg.flipY) y = cfg.h - 1 - y;
  if (x < 0 || x >= cfg.w || y < 0 || y >= cfg.h) return -1;
  int i = (cfg.serpentine && (y & 1)) ? y * cfg.w + (cfg.w - 1 - x) : y * cfg.w + x;
  // Câblage d'Eric : A1..A14 = LED 2..15, B14..B1 = 16..29, …, G1..G14 = 86..99.
  // Les LED 0 et 1 (hors grille, près de la carte) restent toujours éteintes.
  return cfg.fromEnd ? cfg.leds - 1 - i : cfg.first + i;
}

void orderRGB(uint8_t r, uint8_t g, uint8_t b, uint8_t o[3]) {
  switch (cfg.colorOrder) {
    case 1: o[0]=r; o[1]=b; o[2]=g; break; // RBG
    case 2: o[0]=g; o[1]=r; o[2]=b; break; // GRB
    case 3: o[0]=g; o[1]=b; o[2]=r; break; // GBR
    case 4: o[0]=b; o[1]=r; o[2]=g; break; // BRG
    case 5: o[0]=b; o[1]=g; o[2]=r; break; // BGR
    default: o[0]=r; o[1]=g; o[2]=b;       // RGB
  }
}

void fbClear() { memset(fb, 0, sizeof(fb)); }

void fbSet(int x, int y, uint8_t r, uint8_t g, uint8_t b) {
  int i = xyToIndex(x, y);
  if (i < 0 || i >= MAXLEDS) return;
  uint8_t o[3]; orderRGB(r, g, b, o);
  fb[i*3] = o[0]; fb[i*3+1] = o[1]; fb[i*3+2] = o[2];
}

// ---------------------------------------------------------------------------
// Luminosité automatique : photorésistance sur A0 (seule entrée analogique du D1 mini)
// ---------------------------------------------------------------------------
float    ldrAvg = -1;        // lecture lissée 0..1023
uint16_t ldrRaw = 0;         // dernière lecture brute
float    autoLevel = -1;     // luminosité automatique en cours (lissée)
uint32_t ldrLast = 0;
uint8_t  shownBri = 0;       // luminosité réellement envoyée au dernier affichage

// 0 = noir, 100 = pleine lumière, d'après les deux points de réglage
int lightPercent() {
  if (ldrAvg < 0) return 0;
  int lo = cfg.ldrDark, hi = cfg.ldrLight;
  if (hi == lo) hi = lo + 1;
  float p = (ldrAvg - lo) * 100.0f / (hi - lo);
  return constrain((int)lroundf(p), 0, 100);
}
uint8_t autoTarget() { return cfg.briMin + (int)(cfg.briMax - cfg.briMin) * lightPercent() / 100; }
uint8_t currentBrightness() {
  if (!cfg.autoBri || autoLevel < 0) return cfg.brightness;
  return constrain((int)lroundf(autoLevel), 1, 220);
}

void fbFlush();
// Toutes les 100 ms (pas plus : des lectures A0 trop rapprochées gênent le Wi-Fi de l'ESP8266)
void ldrLoop() {
  uint32_t now = millis();
  if (now - ldrLast < 100) return;
  ldrLast = now;
  ldrRaw = analogRead(A0);
  ldrAvg = ldrAvg < 0 ? ldrRaw : ldrAvg + (ldrRaw - ldrAvg) * 0.25f;   // anti-parasites
  static uint32_t logAt = 0;   // diagnostic au moniteur série (115200 bauds), toutes les 2 s
  if (now - logAt > 2000) { logAt = now;
    Serial.printf("LDR A0=%u moy=%d lumiere=%d%% auto=%d led=%u\n", ldrRaw, (int)ldrAvg, lightPercent(), cfg.autoBri, currentBrightness()); }
  if (!cfg.autoBri) { autoLevel = -1; return; }
  // réactivité 1..10 : de ~30 s à ~0,3 s pour suivre un changement de lumière
  static const float K[11] = {0, 0.003f, 0.006f, 0.012f, 0.02f, 0.035f, 0.06f, 0.1f, 0.18f, 0.35f, 1.0f};
  float tgt = autoTarget();
  autoLevel = autoLevel < 0 ? tgt : autoLevel + (tgt - autoLevel) * K[cfg.ldrSpeed];
  if (currentBrightness() != shownBri) fbFlush();   // même une image fixe suit la lumière
}

// Applique luminosité + limite de courant, puis envoie au ruban.
void fbFlush() {
  uint8_t bri = shownBri = currentBrightness();
  int n = cfg.leds;   // tout le ruban : les LED hors grille sont envoyées éteintes
  // luminosité
  uint32_t est = 0; // courant estimé en unités (somme des canaux * bri)
  for (int i = 0; i < n*3; i++) est += (uint32_t)fb[i] * bri / 255;
  // 1 LED pleine blanche (3x255) ~ 60 mA => 1 unité canal ~ 60/765 mA
  uint32_t estMa = est * 60 / 765;
  uint16_t num = bri, den = 255;
  if (estMa > cfg.maxMa && estMa > 0) { num = num * cfg.maxMa / estMa; }
  for (int i = 0; i < n; i++) {
    uint8_t r = (uint16_t)fb[i*3]   * num / den;
    uint8_t g = (uint16_t)fb[i*3+1] * num / den;
    uint8_t b = (uint16_t)fb[i*3+2] * num / den;
    strip.SetPixelColor(i, RgbColor(r, g, b));
  }
  strip.Show();
}

// ---------------------------------------------------------------------------
// Icônes météo (colonnes, bit0 = haut, hauteur 7)
// ---------------------------------------------------------------------------
struct Icon { uint8_t w; uint8_t col[8]; };
static const Icon IC_SUN   = {7, {0x08,0x2A,0x1C,0x77,0x1C,0x2A,0x08}};
static const Icon IC_CLOUD = {7, {0x18,0x24,0x22,0x21,0x22,0x3C,0x00}};
static const Icon IC_RAIN  = {7, {0x18,0x64,0x62,0x61,0x62,0x7C,0x00}};
static const Icon IC_SNOW  = {7, {0x18,0x24,0x2A,0x61,0x2A,0x3C,0x00}};
static const Icon IC_STORM = {7, {0x18,0x24,0x72,0x29,0x12,0x3C,0x00}};
static const Icon IC_FOG   = {7, {0x2A,0x00,0x2A,0x00,0x2A,0x00,0x2A}};
const Icon* wxIcon(int c) {
  if (c < 0) return nullptr;
  if (c <= 1) return &IC_SUN;
  if (c <= 3) return &IC_CLOUD;
  if (c == 45 || c == 48) return &IC_FOG;
  if (c >= 71 && c <= 77) return &IC_SNOW;
  if (c >= 95) return &IC_STORM;
  if ((c >= 51 && c <= 67) || (c >= 80 && c <= 82)) return &IC_RAIN;
  return &IC_CLOUD;
}

// ---------------------------------------------------------------------------
// Construction du texte défilant
// ---------------------------------------------------------------------------
void pushCol(uint8_t bits) { colBuf.push_back(bits); colCol.push_back(curCol); }
void pushBlank(int n) { while (n-- > 0) pushCol(0); }
// Lit le caractère suivant (UTF-8) et le ramène à la police 5x7 :
// lettres accentuées -> lettre simple (é -> E), ° -> symbole degré, le reste -> espace.
char nextGlyph(const String &s, size_t &i) {
  uint8_t c = s[i];
  if (c < 0x80) return c;
  if (c == 0xC2 && i + 1 < s.length()) { uint8_t d = s[++i]; return d == 0xB0 ? 0x7F : ' '; }
  if (c == 0xC3 && i + 1 < s.length()) {
    uint16_t cp = 0xC0 + ((uint8_t)s[++i] - 0x80);
    if (cp < 0xE0) cp += 0x20;                       // majuscule -> minuscule
    if (cp >= 0xE0 && cp <= 0xE6) return 'A';
    if (cp == 0xE7) return 'C';
    if (cp >= 0xE8 && cp <= 0xEB) return 'E';
    if (cp >= 0xEC && cp <= 0xEF) return 'I';
    if (cp == 0xF1) return 'N';
    if (cp >= 0xF2 && cp <= 0xF6) return 'O';
    if (cp >= 0xF9 && cp <= 0xFC) return 'U';
    if (cp == 0xFD || cp == 0xFF) return 'Y';
    return ' ';
  }
  if (c == 0xC5 && i + 1 < s.length()) { uint8_t d = s[++i]; return (d == 0x92 || d == 0x93) ? 'O' : ' '; }
  while (i + 1 < s.length() && ((uint8_t)s[i + 1] & 0xC0) == 0x80) i++;   // emoji, etc.
  return ' ';
}

void pushText(const String &s) {
  uint8_t g[5];
  for (size_t i = 0; i < s.length(); i++) {
    fontColumns(nextGlyph(s, i), g);
    for (int c = 0; c < 5; c++) pushCol(g[c]);
    pushCol(0);
  }
}
void pushIcon(const Icon *ic) { if (!ic) return; for (int c = 0; c < ic->w; c++) pushCol(ic->col[c]); pushBlank(1); }

bool timeReady() { return time(nullptr) > 1700000000; }

String clockString() {
  if (!timeReady()) return "--:--";
  time_t now = time(nullptr); struct tm *t = localtime(&now);
  char b[8];
  if (cfg.h24) snprintf(b, sizeof(b), "%02d:%02d", t->tm_hour, t->tm_min);
  else { int h = t->tm_hour % 12; if (!h) h = 12; snprintf(b, sizeof(b), "%d:%02d", h, t->tm_min); }
  return String(b);
}
String dateString() {
  if (!timeReady()) return "";
  static const char *J[] = {"DIM","LUN","MAR","MER","JEU","VEN","SAM"};
  time_t now = time(nullptr); struct tm *t = localtime(&now);
  char b[16]; snprintf(b, sizeof(b), "%s %02d/%02d", J[t->tm_wday % 7], t->tm_mday, t->tm_mon + 1);
  return String(b);
}

void setNotice(const String &t, uint32_t ms) { notice = t; noticeUntil = millis() + ms; }

#include "infos.h"

// ---------------------------------------------------------------------------
// Météo via Open-Meteo (HTTPS, sans clé)
// ---------------------------------------------------------------------------
bool httpsGet(const String &url, String &out) {
  std::unique_ptr<BearSSL::WiFiClientSecure> tls(new BearSSL::WiFiClientSecure);
  tls->setInsecure();
  tls->setBufferSizes(2048, 512);
  HTTPClient https;
  if (!https.begin(*tls, url)) return false;
  int code = https.GET();
  bool ok = (code == 200);
  if (ok) out = https.getString();
  https.end();
  return ok;
}

void geocodeCity() {
  if (cfg.city.length() == 0 || WiFi.status() != WL_CONNECTED) return;
  String body;
  if (httpsGet("https://geocoding-api.open-meteo.com/v1/search?count=1&language=fr&name=" + urlEncode(cfg.city), body)) {
    JsonDocument d;
    if (!deserializeJson(d, body) && d["results"][0]) {
      wxLat = d["results"][0]["latitude"].as<double>();
      wxLon = d["results"][0]["longitude"].as<double>();
      wxGeocoded = true;
    }
  }
}

void fetchWeather() {
  if (WiFi.status() != WL_CONNECTED) return;
  if (!wxGeocoded) { geocodeCity(); if (!wxGeocoded) { wxLastFetch = millis(); return; } }
  char url[300];
  snprintf(url, sizeof(url),
    "https://api.open-meteo.com/v1/forecast?latitude=%.4f&longitude=%.4f&current=temperature_2m,weather_code"
    "&daily=temperature_2m_max,temperature_2m_min,weather_code&past_days=1&forecast_days=2&timezone=auto"
    "&minutely_15=weather_code,precipitation&forecast_minutely_15=4&timeformat=unixtime",
    wxLat, wxLon);
  String body;
  if (httpsGet(url, body)) {
    JsonDocument d;
    if (!deserializeJson(d, body)) {
      wxTemp = d["current"]["temperature_2m"].as<float>();
      wxCode = d["current"]["weather_code"].as<int>();
      JsonArray mx = d["daily"]["temperature_2m_max"], mn = d["daily"]["temperature_2m_min"];
      if (mx.size() >= 3 && mn.size() >= 3) {
        tYmax = mx[0] | NAN; tYmin = mn[0] | NAN; tTmax = mx[2] | NAN; tTmin = mn[2] | NAN;
      }
      tCode = d["daily"]["weather_code"][2] | -1;
      // créneau de 15 min le plus proche de « maintenant + 20 min »
      JsonArray qt = d["minutely_15"]["time"], qc = d["minutely_15"]["weather_code"], qp = d["minutely_15"]["precipitation"];
      long target = (long)time(nullptr) + 1200, best = 1L << 30;
      for (size_t i = 0; i < qt.size(); i++) {
        long dt = labs(qt[i].as<long>() + 450 - target);
        if (dt < best && !qc[i].isNull()) { best = dt; w20Code = qc[i]; w20Rain = qp[i] | NAN; }
      }
    }
  }
  wxLastFetch = millis();
}

// ---------------------------------------------------------------------------
// Serveur web
// ---------------------------------------------------------------------------
static const char HTML_HEAD[] PROGMEM = R"H(<!DOCTYPE html><html lang="fr"><head>
<meta charset="utf-8"><meta name="viewport" content="width=device-width,initial-scale=1">
<title>PixBleep</title><style>
body{font-family:system-ui,sans-serif;max-width:560px;margin:auto;padding:12px;background:#111;color:#eee}
a{color:#6cf}h1{font-size:1.4em}fieldset{border:1px solid #444;border-radius:8px;margin:10px 0}
button,input,select{font-size:1em;padding:7px;margin:3px;border-radius:6px;border:1px solid #555;background:#222;color:#eee}
button{cursor:pointer;background:#2a2a2a}input[type=range]{width:95%}.ok{color:#7d7}.warn{color:#f96}
input[type=text]{width:95%}.addr{background:#1b2b1b;border-radius:8px;padding:8px;font-size:.95em}
.nav{font-size:.95em}details{margin:10px 0}summary{cursor:pointer;color:#aaa}
</style></head><body>)H";
static const char HTML_NAV[] PROGMEM =
  "<p class='nav'><a href='/'>Accueil</a> · <a href='/config'>Réglages</a> · <a href='/update'>Mise à jour</a></p>";

String ipStr() { return WiFi.localIP().toString(); }
String addrBlock() {
  return "<p class='addr'>Adresse de cet afficheur : <a href='http://" + cfg.hostname + ".local/'>" + cfg.hostname +
         ".local</a> ou <a href='http://" + ipStr() + "/'>" + ipStr() + "</a></p>";
}
String hexColor() { char b[8]; snprintf(b, sizeof(b), "#%02x%02x%02x", cfg.r, cfg.g, cfg.b); return String(b); }

String page(const String &b) { String s = FPSTR(HTML_HEAD); s += FPSTR(HTML_NAV); s += b; s += "</body></html>"; return s; }

bool authOk() {
  if (cfg.otaPass.length() == 0) return true;
  if (server.authenticate("admin", cfg.otaPass.c_str())) return true;
  server.requestAuthentication(BASIC_AUTH, "PixBleep", "Authentification requise");
  return false;
}

void handleRoot() {
  String msgs;
  for (size_t i = 0; i < messages.size(); i++)
    msgs += "<li>" + messages[i] + " <a href='/api/delmsg?i=" + i + "'>✕</a></li>";
  String b = "<h1>PixBleep</h1>" + addrBlock() +
    "<fieldset><legend>Envoyer un message</legend>"
    "<form method='post' action='/api/msg'>"
    "<input type='text' name='t' maxlength='120' placeholder='Votre message…' autofocus>"
    "<button type='submit'>Afficher</button></form>"
    "<p>Messages affichés :</p><ul>" + (msgs.length() ? msgs : String("<li><i>aucun</i></li>")) + "</ul>"
    "<form method='post' action='/api/clear'><button>Tout effacer</button></form></fieldset>"
    "<fieldset><legend>Affichage</legend>"
    "Luminosité<br><input type=range min=2 max=180 value='" + String(cfg.brightness) +
      "' onchange=\"fetch('/api/set?bri='+this.value)\"><br>"
    "Vitesse (ms par colonne)<br><input type=range min=1 max=300 value='" + String(cfg.scrollMs) +
      "' onchange=\"fetch('/api/set?spd='+this.value)\"><br>"
    "Couleur du texte <input type=color value='" + hexColor() +
      "' onchange=\"fetch('/api/set?col='+this.value.substring(1))\"><br>"
    "<label><input type=checkbox " + (cfg.rainbow ? "checked" : "") +
      " onchange=\"fetch('/api/set?rbow='+(this.checked?1:0))\"> Arc-en-ciel</label></fieldset>"
    "<p><small>Version " + FW_VERSION + " · Météo " + cfg.city + " : " +
      (isnan(wxTemp) ? String("—") : String((int)lroundf(wxTemp)) + " °C") + "</small></p>";
  server.send(200, "text/html; charset=utf-8", page(b));
}

void handleMsg() {
  String t = server.arg("t"); t.trim();
  if (t.length()) { messages.push_back(t); if (messages.size() > 16) messages.erase(messages.begin()); saveMessages(); buildMarquee(); scrollPos = 0; }
  server.sendHeader("Location", "/"); server.send(303);
}
void handleDelMsg() {
  int i = server.arg("i").toInt();
  if (i >= 0 && i < (int)messages.size()) { messages.erase(messages.begin() + i); saveMessages(); buildMarquee(); }
  server.sendHeader("Location", "/"); server.send(303);
}
void handleClear() { messages.clear(); saveMessages(); buildMarquee(); server.sendHeader("Location", "/"); server.send(303); }

void handleApiSet() {
  if (server.hasArg("bri")) cfg.brightness = constrain(server.arg("bri").toInt(), 1, 220);
  if (server.hasArg("spd")) cfg.scrollMs = constrain(server.arg("spd").toInt(), 1, 300);
  if (server.hasArg("rbow")) cfg.rainbow = server.arg("rbow").toInt() != 0;
  if (server.hasArg("col")) {   // couleur du texte, hexadécimal RRGGBB
    uint32_t c = strtoul(server.arg("col").c_str(), nullptr, 16);
    cfg.r = c >> 16; cfg.g = (c >> 8) & 0xFF; cfg.b = c & 0xFF;
  }
  saveConfig();
  server.send(200, "application/json", "{\"ok\":true}");
}

String opt(int v, int cur, const char *label) {
  return "<option value='" + String(v) + "'" + (v == cur ? " selected" : "") + ">" + label + "</option>";
}

void handleConfigGet() {
  if (!authOk()) return;
  String ord; const char *names[] = {"RGB","RBG","GRB","GBR","BRG","BGR"};
  for (int i = 0; i < 6; i++) ord += opt(i, cfg.colorOrder, names[i]);
  String b = "<h1>Réglages</h1>" + addrBlock() + "<form method='post' action='/config'>"
    "<fieldset><legend>Heure et météo</legend>"
    "Ville pour la météo <input name='city' type=text value='" + cfg.city + "'><br>"
    "<label><input type=checkbox name='h24' " + (cfg.h24 ? "checked" : "") + "> Heure sur 24 h</label></fieldset>"
    "<details><summary>Réglages avancés (à ne modifier que si besoin)</summary>"
    "<fieldset><legend>Afficheur</legend>"
    "Largeur <input name='w' type=number min=1 max=60 value='" + String(cfg.w) + "'> "
    "Hauteur <input name='h' type=number min=1 max=20 value='" + String(cfg.h) + "'><br>"
    "<small>Le fil DATA du ruban va sur la broche RX (fixe sur cette carte).</small><br>"
    "Ordre couleurs <select name='ord'>" + ord + "</select><br>"
    "Courant max (mA) <input name='mA' type=number min=100 max=3000 value='" + String(cfg.maxMa) + "'><br>"
    "N° de la 1re LED de la grille (celles d'avant restent éteintes) <input name='first' type=number min=0 max=50 value='" + String(cfg.first) + "'><br>"
    "Nombre total de LED du ruban <input name='leds' type=number min=1 max=200 value='" + String(cfg.leds) + "'><br>"
    "<label><input type=checkbox name='fend' " + (cfg.fromEnd ? "checked" : "") + "> La case A1 (en haut à gauche) est la dernière LED du ruban</label><br>"
    "<label><input type=checkbox name='serp' " + (cfg.serpentine ? "checked" : "") + "> Serpentin (zigzag)</label><br>"
    "<label><input type=checkbox name='flipx' " + (cfg.flipX ? "checked" : "") + "> Miroir horizontal</label> "
    "<label><input type=checkbox name='flipy' " + (cfg.flipY ? "checked" : "") + "> Miroir vertical</label>"
    "</fieldset>"
    "<fieldset><legend>Heure</legend>"
    "Fuseau horaire (format POSIX) <input name='tz' type=text value='" + cfg.tz + "'></fieldset>"
    "<fieldset><legend>Réseau</legend>"
    "Nom sur le réseau <input name='host' type=text value='" + cfg.hostname + "'><br>"
    "Mot de passe des réglages (utilisateur admin) <input name='ota' type=password placeholder='inchangé'></fieldset>"
    "</details>"
    "<button type=submit>Enregistrer (l'afficheur redémarre)</button></form>"
    "<p><small>Changer de box ou de Wi-Fi :</small></p>"
    "<form method='post' action='/reset-wifi' onsubmit=\"return confirm('Oublier le Wi-Fi ? Il faudra se reconnecter au réseau " + String(apName) + "')\">"
    "<button>Oublier le Wi-Fi</button></form>";
  server.send(200, "text/html; charset=utf-8", page(b));
}

void handleConfigPost() {
  if (!authOk()) return;
  cfg.w = constrain(server.arg("w").toInt(), 1, 60);
  cfg.h = constrain(server.arg("h").toInt(), 1, 20);
  cfg.colorOrder = constrain(server.arg("ord").toInt(), 0, 5);
  cfg.maxMa = constrain(server.arg("mA").toInt(), 100, 3000);
  cfg.serpentine = server.hasArg("serp");
  cfg.fromEnd = server.hasArg("fend");
  cfg.first = constrain((int)server.arg("first").toInt(), 0, 50);
  cfg.leds = constrain((int)server.arg("leds").toInt(), (int)(cfg.first + cfg.w * cfg.h), (int)MAXLEDS);
  cfg.flipX = server.hasArg("flipx"); cfg.flipY = server.hasArg("flipy");
  cfg.h24 = server.hasArg("h24");
  String tz = server.arg("tz"); tz.trim(); if (tz.length()) cfg.tz = tz;
  cfg.city = server.arg("city"); cfg.city.trim();
  String h = server.arg("host"); h.trim(); if (h.length() && h.length() < 32) cfg.hostname = h;
  if (server.arg("ota").length()) cfg.otaPass = server.arg("ota");
  saveConfig();
  server.send(200, "text/html; charset=utf-8",
    page("<p class='ok'>Enregistré. Redémarrage…</p><script>setTimeout(()=>location='/',6000)</script>"));
  delay(400); ESP.restart();
}

void handleUpdatePage() {
  if (!authOk()) return;
  server.send(200, "text/html; charset=utf-8", page(
    "<h1>Mise à jour</h1><p>Version actuelle : " + String(FW_VERSION) + "</p>"
    "<p>1. Choisissez le fichier <b>.bin</b> du nouveau firmware<br>2. Appuyez sur « Installer »<br>"
    "3. Patientez environ 30 secondes, l'afficheur redémarre tout seul.</p>"
    "<form method='post' action='/update' enctype='multipart/form-data'>"
    "<input type=file name=fw accept='.bin'><button>Installer</button></form>"));
}

#include "app_api.h"
#include "remote.h"

void startServer() {
  if (serverStarted) return;
  registerAppRoutes();   // web app sur "/", API JSON, mises à jour
  server.on("/api/msg", HTTP_POST, handleMsg);
  server.on("/api/delmsg", HTTP_GET, handleDelMsg);
  server.on("/api/clear", HTTP_POST, handleClear);
  server.on("/api/set", HTTP_GET, handleApiSet);
  server.on("/api/state", HTTP_GET, [] {
    String j = "{\"version\":\"" + String(FW_VERSION) + "\",\"temp\":" +
      (isnan(wxTemp) ? "null" : String(wxTemp, 1)) + ",\"code\":" + String(wxCode) +
      ",\"messages\":" + String(messages.size()) + ",\"rssi\":" + String(WiFi.RSSI()) + "}";
    server.send(200, "application/json", j);
  });
  server.on("/config", HTTP_GET, handleConfigGet);
  server.on("/config", HTTP_POST, handleConfigPost);
  server.on("/reset-wifi", HTTP_POST, [] {
    if (!authOk()) return;
    server.send(200, "text/html; charset=utf-8", page(String("<p>Wi-Fi oublié. Connectez votre téléphone au réseau <b>") + apName + "</b> pour en choisir un autre.</p>"));
    delay(400); wm.resetSettings(); ESP.restart();
  });
  server.on("/update", HTTP_GET, handleUpdatePage);
  server.on("/update", HTTP_POST,
    [] {
      if (!authOk()) return;
      bool ok = !Update.hasError();
      server.send(200, "text/html; charset=utf-8", page(ok
        ? "<p class='ok'>Mise à jour réussie, redémarrage…</p><script>setTimeout(()=>location='/',9000)</script>"
        : String("<p class='warn'>Échec : ") + Update.getErrorString() + "</p>"));
      if (ok) { delay(400); ESP.restart(); }
    },
    [] {
      HTTPUpload &up = server.upload();
      if (up.status == UPLOAD_FILE_START) {
        if (cfg.otaPass.length() && !server.authenticate("admin", cfg.otaPass.c_str())) return;
        strip.ClearTo(RgbColor(0)); strip.Show();
        uint32_t maxS = (ESP.getFreeSketchSpace() - 0x1000) & 0xFFFFF000;
        Update.begin(maxS);
      } else if (up.status == UPLOAD_FILE_WRITE) {
        Update.write(up.buf, up.currentSize);
      } else if (up.status == UPLOAD_FILE_END) {
        Update.end(true);
      } else if (up.status == UPLOAD_FILE_ABORTED) { Update.end(); }
      yield();
    });
  server.onNotFound([] { server.send(404, "text/plain", "Introuvable"); });
  server.begin();
  serverStarted = true;
}

void startOta() {
  if (otaStarted) return;
  ArduinoOTA.setHostname(cfg.hostname.c_str());
  if (cfg.otaPass.length()) ArduinoOTA.setPassword(cfg.otaPass.c_str());
  ArduinoOTA.onStart([] { strip.ClearTo(RgbColor(0)); strip.Show(); });
  ArduinoOTA.begin();
  otaStarted = true;
}

// ---------------------------------------------------------------------------
// Portail Wi-Fi : pages ajoutées au serveur de WiFiManager
// ---------------------------------------------------------------------------
static const char PORTAL_HEAD[] PROGMEM = "<!DOCTYPE html><html lang='fr'><head><meta charset='utf-8'>"
  "<meta name='viewport' content='width=device-width,initial-scale=1'><title>PixBleep</title><style>"
  "body{font-family:system-ui,sans-serif;max-width:480px;margin:auto;padding:16px;text-align:center}"
  "h1{font-size:2em}.big{font-size:1.5em;word-break:break-all}a{color:#1677c8;font-weight:bold}"
  ".box{border:2px solid #5cb85c;border-radius:10px;padding:14px;margin:14px 0}"
  "button{font-size:1.2em;padding:10px 18px;border:0;border-radius:6px;background:#1fa3ec;color:#fff}"
  "</style>";

bool fromAp() { return wm.server->client().localIP() == WiFi.softAPIP(); }

void sendPortalPage(const String &head, const String &body) {
  wm.server->sendHeader("Cache-Control", "no-cache, no-store, must-revalidate");
  wm.server->send(200, "text/html; charset=utf-8", FPSTR(PORTAL_HEAD) + head + "</head><body>" + body + "</body></html>");
}

void handlePortalDone() {
  wl_status_t st = WiFi.status();
  if (st == WL_CONNECTED) {
    String host = "http://" + cfg.hostname + ".local", ip = "http://" + ipStr();
    sendPortalPage("", "<h1>Connecté !</h1>"
      "<div class='box'>Votre PixBleep est maintenant ici :<br><br>"
      "<span class='big'><a href='" + host + "/'>" + host + "</a></span><br><br>ou<br><br>"
      "<span class='big'><a href='" + ip + "/'>" + ip + "</a></span></div>"
      "<p><b>Maintenant :</b> reconnectez votre téléphone à votre Wi-Fi habituel (<b>" + WiFi.SSID() +
      "</b>), puis ouvrez ce lien.</p>"
      "<p><small>Pour le retrouver plus tard, gardez en favori : <a href='" LAUNCHER_URL "?name=" + cfg.hostname +
      "&host=" + cfg.hostname + ".local&ip=" + ipStr() + "'>" LAUNCHER_URL "</a></small></p>"
      "<p><small>L'adresse défile aussi sur l'afficheur. Ce réseau « " + String(apName) +
      " » va disparaître dans quelques minutes.</small></p>");
    return;
  }
  bool failed = (st == WL_WRONG_PASSWORD || st == WL_NO_SSID_AVAIL || st == WL_CONNECT_FAILED);
  if (failed) {
    sendPortalPage("", String("<h1>Connexion impossible</h1><p>") +
      (st == WL_WRONG_PASSWORD ? "Le mot de passe semble incorrect." :
       st == WL_NO_SSID_AVAIL  ? "Le réseau est introuvable." : "La connexion a échoué.") +
      "</p><p><a href='/wifi'><button>Réessayer</button></a></p>");
    return;
  }
  sendPortalPage("<meta http-equiv='refresh' content='3'>",
    "<h1>Connexion en cours…</h1><p>Patientez, cette page se met à jour toute seule.</p>");
}

void portalServerSetup() {
  // Accueil : après la connexion, on montre directement l'adresse
  wm.server->on("/", [] {
    if (WiFi.status() == WL_CONNECTED) {
      if (!fromAp()) {   // quelqu'un arrive déjà par le réseau de la maison : on ferme le portail
        finishPortalNow = true;
        wm.server->send(200, "text/html; charset=utf-8",
          FPSTR(PORTAL_HEAD) + String("<meta http-equiv='refresh' content='5'></head><body><h1>Un instant…</h1>"
          "<p>PixBleep termine sa configuration.</p></body></html>"));
        return;
      }
      handlePortalDone();
      return;
    }
    wm.rootPage();
  });
  wm.server->on("/fini", handlePortalDone);
  // Pages techniques du portail désactivées : retour à l'accueil
  for (const char *u : {"/info", "/update", "/u", "/erase", "/param", "/0wifi"})
    wm.server->on(u, [] { wm.server->sendHeader("Location", "/"); wm.server->send(302); });
}

// Appelée une fois que le Wi-Fi est connecté et que le portail est fermé
void onlineStart() {
  startServer();
}

// ---------------------------------------------------------------------------
void setup() {
  Serial.begin(115200);
  delay(150);
  Serial.printf("\nPixBleep %s (ESP8266)\n", FW_VERSION);
  LittleFS.begin();
  loadConfig();
  if (cfg.rkey.length() < 16) {   // 1er démarrage : code secret pour l'accès par Internet
    char k[25]; snprintf(k, sizeof(k), "%08x%08x%08x", ESP.random(), ESP.random(), ESP.random());
    cfg.rkey = k; saveConfig();
  }
  strip.Begin();   // tout de suite : animation d'attente pendant le démarrage (petit tampon)
  strip.ClearTo(RgbColor(0));
  strip.Show();
  bootTick();
  updBoot();      // mise à jour GitHub, tant que la mémoire est libre
  loadMessages();

  WiFi.hostname(cfg.hostname.c_str());
  WiFi.mode(WIFI_STA);
  snprintf(apName, sizeof(apName), "PixBleep-%06x", ESP.getChipId());
  wm.setDebugOutput(false);
  wm.setTitle("PixBleep");
  std::vector<const char *> menu = {"wifi", "restart"};
  wm.setMenu(menu);
  wm.setShowInfoUpdate(false);
  wm.setShowInfoErase(false);
  wm.setDisableConfigPortal(false);   // garder le point d'accès après la connexion (page « Connecté ! »)
  wm.setWebServerCallback(portalServerSetup);
  wm.setConfigPortalBlocking(false);
  wm.setConnectTimeout(20);
  wm.setAPCallback([](WiFiManager *) { portalActive = true; buildMarquee(); scrollPos = 0; });
  bool online = wm.autoConnect(apName);

  configTime(cfg.tz.c_str(), "pool.ntp.org", "time.nist.gov");
  if (online) setNotice("IP " + ipStr(), 120000UL);   // au démarrage : l'adresse défile 2 min
  buildMarquee();
}

void loop() {
  wm.process();
  ldrLoop();
  if (WiFi.status() == WL_CONNECTED) {
    if (!otaStarted) { startOta(); MDNS.begin(cfg.hostname.c_str()); MDNS.addService("http", "tcp", 80); }
    if (wm.getConfigPortalActive()) {
      // Connecté depuis le portail : on laisse le point d'accès ouvert pour afficher l'adresse
      uint32_t now = millis();
      if (!portalConnectedAt) {
        portalConnectedAt = apLastStation = now;
        setNotice("IP " + ipStr(), 600000UL);   // l'adresse défile 10 min
        buildMarquee(); scrollPos = 0;
      }
      if (WiFi.softAPgetStationNum() > 0) apLastStation = now;
      bool timeUp   = now - portalConnectedAt > AP_LINGER_MS;
      bool everyoneLeft = (now - portalConnectedAt > 30000UL) && (now - apLastStation > 20000UL);
      if (timeUp || everyoneLeft || finishPortalNow) {
        wm.stopConfigPortal();
        portalActive = false;
      }
    } else {
      portalActive = false;
      updLoop();        // en premier : une installation en attente passe avant tout le reste
      onlineStart();
      remoteLoop();     // ordres envoyés depuis Internet (relais Cloudflare)
      // la connexion au relais est fermée le temps de la météo/marée (mémoire)
      if (wxLastFetch == 0 || millis() - wxLastFetch > 600000UL) { remoteDrop(); fetchWeather(); }
      else if (tideLastFetch == 0 || millis() - tideLastFetch > 10800000UL) { remoteDrop(); fetchTide(); }
    }
  }
  if (otaStarted) { ArduinoOTA.handle(); MDNS.update(); }
  if (serverStarted) server.handleClient();

  if (millis() - marqueeBuiltAt > 60000UL) { int keep = scrollPos; buildMarquee(); if (keep < (int)colBuf.size()) scrollPos = keep; }

  if (testLoop()) return;   // test des LED en cours (web app)

  uint32_t now = millis();
  if (!scrollingNow()) {
    if (cfg.mode == 3) { pageLoop(); return; }
    if (cfg.mode == 2 && infoDue()) { startInfo(); return; }
    if (cfg.mode == 4) { if (now - lastStep >= 40) { lastStep = now; renderBig(); } return; }
    if (now - lastStep >= 100) { lastStep = now; renderClock(); }
    return;
  }
  if (now - lastStep >= cfg.scrollMs) {
    lastStep = now;
    render();
    scrollPos++;
    if (scrollPos >= (int)colBuf.size()) {
      scrollPos = 0;
      if (cfg.mode == 3 && timeReady() && !(portalActive && WiFi.status() != WL_CONNECTED)) { nextPage(); return; }
      if (infoActive) { infoActive = false; if (cfg.mode != 0) { lastStep = 0; return; } }
      buildMarquee();
    }
  }
}

String urlEncode(const String &s) {
  String o; char c;
  for (size_t i = 0; i < s.length(); i++) {
    c = s[i];
    if (isalnum((unsigned char)c)) o += c;
    else { char b[4]; snprintf(b, sizeof(b), "%%%02X", (uint8_t)c); o += b; }
  }
  return o;
}
