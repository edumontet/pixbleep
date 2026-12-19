// Web app PixBleep (webapp/index.html, compressée dans webapp_gz.h au moment
// de la compilation par tools/embed_webapp.py) + son API JSON.
// À inclure dans main.cpp juste avant startServer().
#pragma once
#include "webapp_gz.h"
#include "gh_update.h"

// Relais Cloudflare pour l'accès par Internet (voir remote.h et worker/)
#ifndef RELAY_HOST
#define RELAY_HOST "pixbleep.edumontet.workers.dev"
#endif
#define RELAY_URL "https://" RELAY_HOST
#define APP_URL   "https://edumontet.github.io/pixbleep/app/"
String remoteErr;
bool remoteOk();

String jsonEscape(const String &s) {
  String o; o.reserve(s.length() + 8);
  for (size_t i = 0; i < s.length(); i++) {
    char c = s[i];
    if (c == '"' || c == '\\') { o += '\\'; o += c; }
    else if ((uint8_t)c < 0x20) o += ' ';
    else o += c;
  }
  return o;
}

// Les mêmes fonctions servent à la web app locale (server.arg) et aux ordres reçus
// par Internet via le relais (remoteArgs, voir remote.h).
JsonObject *remoteArgs = nullptr;
bool   argHas(const char *k) { return remoteArgs ? !(*remoteArgs)[k].isNull() : server.hasArg(k); }
// Par Internet, une valeur peut arriver en nombre (ex. {"abri":1}) : on la remet en texte,
// sinon elle valait "" → 0 (la case « Automatique » se décochait toute seule).
String argGet(const char *k) {
  if (!remoteArgs) return server.arg(k);
  JsonVariant v = (*remoteArgs)[k];
  if (v.isNull()) return "";
  if (v.is<const char *>()) return String(v.as<const char *>());
  if (v.is<bool>()) return v.as<bool>() ? "1" : "0";
  String o; serializeJson(v, o); return o;
}
void sendJsonOk() { if (!remoteArgs) server.send(200, "application/json", "{\"ok\":true}"); }

void handleAppIndex() {
  server.sendHeader("Content-Encoding", "gzip");
  server.sendHeader("Cache-Control", "no-cache");
  server.send_P(200, "text/html; charset=utf-8", (PGM_P)WEBAPP_GZ, WEBAPP_GZ_LEN);
}

void handleAppIcon() {
  server.sendHeader("Cache-Control", "max-age=604800");
  server.send_P(200, "image/png", (PGM_P)ICON_PNG, ICON_PNG_LEN);
}

String frameHex();
String appInfoJson(bool withFrame = false) {
  JsonDocument d;
  d["name"]    = cfg.hostname;
  d["host"]    = cfg.hostname + ".local";
  d["ip"]      = WiFi.localIP().toString();
  d["ssid"]    = WiFi.SSID();
  d["rssi"]    = WiFi.RSSI();
  d["version"] = FW_VERSION;
  d["build"]   = FW_BUILD;
  d["manifest"] = UPDATE_MANIFEST_URL;
  d["clock"]   = clockString();
  d["city"]    = cfg.city;
  if (isnan(wxTemp)) d["temp"] = nullptr; else d["temp"] = wxTemp;
  d["wcode"]   = wxCode;
  d["bri"]     = cfg.brightness;
  {
    JsonObject l = d["light"].to<JsonObject>();   // luminosité automatique (photorésistance sur A0)
    l["auto"] = cfg.autoBri; l["raw"] = ldrRaw; l["avg"] = (int)lroundf(ldrAvg < 0 ? 0 : ldrAvg);
    l["pct"] = lightPercent(); l["now"] = currentBrightness(); l["tgt"] = autoTarget();
    l["min"] = cfg.briMin; l["max"] = cfg.briMax; l["dark"] = cfg.ldrDark; l["lt"] = cfg.ldrLight; l["spd"] = cfg.ldrSpeed;
  }
  d["spd"]     = cfg.scrollMs;
  d["rbow"]    = cfg.rainbow;
  d["h24"]     = cfg.h24;
  char col[8]; snprintf(col, sizeof(col), "#%02x%02x%02x", cfg.r, cfg.g, cfg.b);
  d["color"]   = col;
  d["mode"]  = cfg.mode;
  d["kh"] = rgbToHex(cfg.bigH); d["km"] = rgbToHex(cfg.bigM); d["ks"] = rgbToHex(cfg.bigS); d["bsec"] = cfg.bigSec;
  d["info"]  = cfg.info;
  d["every"] = cfg.every;
  d["psec"]  = cfg.pageSec;
  d["tcode"] = tCode;
  d["w20"]   = w20Code;
  if (!isnan(w20Rain)) d["w20rain"] = w20Rain;
  d["multi"] = cfg.multi;
  d["port"]  = cfg.port;
  if (timeReady()) { d["moon"] = moonPercent(); d["moonp"] = moonPhase(); }
  if (!isnan(tYmax)) { d["ty"][0] = tYmax; d["ty"][1] = tYmin; }
  if (!isnan(tTmax)) { d["tt"][0] = tTmax; d["tt"][1] = tTmin; }
  {
    const TideEv *pm = nextTide(true), *bm = nextTide(false);
    if (pm) { d["pm"] = hhmm(pm->t); d["coef"] = pm->coef; }
    if (bm) d["bm"] = hhmm(bm->t);
    if (tideError.length()) d["tideErr"] = tideError;
  }
  JsonArray m = d["messages"].to<JsonArray>();
  for (auto &s : messages) m.add(s);
  JsonObject u = d["update"].to<JsonObject>();
  u["checked"]   = upd.checkedOnce;
  u["latest"]    = upd.latestVersion;
  u["available"] = upd.latestBuild > FW_BUILD;
  u["failed"]    = upd.failedBuild > FW_BUILD;
  u["error"]     = upd.lastError;
  d["heap"]    = ESP.getFreeHeap();
  d["block"]   = ESP.getMaxFreeBlockSize();
  d["reset"]   = ESP.getResetReason();
  JsonObject rm = d["remote"].to<JsonObject>();
  rm["on"] = cfg.remote; rm["id"] = cfg.hostname; rm["key"] = cfg.rkey; rm["relay"] = RELAY_URL; rm["app"] = APP_URL;
  rm["ok"] = remoteOk(); rm["err"] = remoteErr;
  if (withFrame) d["frame"] = frameHex();   // aperçu en direct pour l'appli par Internet
  String out; serializeJson(d, out);
  return out;
}
void handleAppInfo() { server.send(200, "application/json", appInfoJson()); }

void handleAppMessage() {
  String t = argGet("t"); t.trim();
  if (!t.length()) { if (!remoteArgs) server.send(400, "application/json", "{\"ok\":false}"); return; }
  if (t.length() > 120) t = t.substring(0, 120);
  messages.push_back(t);
  if (messages.size() > 16) messages.erase(messages.begin());
  saveMessages(); startInfo();
  sendJsonOk();
}

void handleAppDelete() {
  int i = argGet("i").toInt();
  if (i >= 0 && i < (int)messages.size()) { messages.erase(messages.begin() + i); saveMessages(); buildMarquee(); }
  sendJsonOk();
}

void handleAppClear() { messages.clear(); saveMessages(); buildMarquee(); sendJsonOk(); }

void handleAppSettings() {
  if (argHas("bri"))  cfg.brightness = constrain(argGet("bri").toInt(), 1, 220);
  if (argHas("abri")) { cfg.autoBri = argGet("abri").toInt() != 0; autoLevel = -1; }
  if (argHas("bmin")) cfg.briMin  = constrain(argGet("bmin").toInt(), 1, 220);
  if (argHas("bmax")) cfg.briMax  = constrain(argGet("bmax").toInt(), 1, 220);
  if (argHas("ldk"))  cfg.ldrDark = constrain(argGet("ldk").toInt(), 0, 1023);
  if (argHas("llt"))  cfg.ldrLight = constrain(argGet("llt").toInt(), 0, 1023);
  if (argHas("lspd")) cfg.ldrSpeed = constrain(argGet("lspd").toInt(), 1, 10);
  if (argHas("ldk") && argGet("ldk") == "now")  cfg.ldrDark  = (uint16_t)lroundf(ldrAvg < 0 ? ldrRaw : ldrAvg);   // « il fait noir maintenant »
  if (argHas("llt") && argGet("llt") == "now")  cfg.ldrLight = (uint16_t)lroundf(ldrAvg < 0 ? ldrRaw : ldrAvg);   // « pleine lumière maintenant »
  if (argHas("spd"))  cfg.scrollMs   = constrain(argGet("spd").toInt(), 1, 300);
  if (argHas("rbow")) cfg.rainbow    = argGet("rbow").toInt() != 0;
  if (argHas("h24"))  cfg.h24        = argGet("h24").toInt() != 0;
  if (argHas("color")) {
    String c = argGet("color"); c.replace("#", "");
    if (c.length() == 6) {
      long v = strtol(c.c_str(), nullptr, 16);
      cfg.r = (v >> 16) & 0xFF; cfg.g = (v >> 8) & 0xFF; cfg.b = v & 0xFF;
    }
  }
  if (argHas("city")) {
    String c = argGet("city"); c.trim();
    if (c.length() && c != cfg.city) { cfg.city = c; wxGeocoded = false; wxLastFetch = 0; wxTemp = NAN; }
  }
  if (argHas("kh")) hexToRgb(argGet("kh").c_str(), cfg.bigH);
  if (argHas("km")) hexToRgb(argGet("km").c_str(), cfg.bigM);
  if (argHas("ks")) hexToRgb(argGet("ks").c_str(), cfg.bigS);
  if (argHas("bsec")) { cfg.bigSec = constrain(argGet("bsec").toInt(), 0, 30); bigT0 = millis(); }
  if (argHas("mode"))  { cfg.mode = constrain(argGet("mode").toInt(), 0, 4); bigT0 = millis(); infoActive = false; pagePos = 0; pageScroll = false; pageStart = millis(); }
  if (argHas("psec"))  cfg.pageSec = constrain(argGet("psec").toInt(), 2, 60);
  if (argHas("info"))  cfg.info  = argGet("info").toInt() & INF_ALL;
  if (argHas("every")) cfg.every = constrain(argGet("every").toInt(), 1, 60);
  if (argHas("remote") && !remoteArgs) cfg.remote = argGet("remote").toInt() != 0;   // seulement en local
  if (argHas("multi")) cfg.multi = argGet("multi").toInt() != 0;
  if (argHas("port")) {
    String p = argGet("port"); p.trim();
    if (p.length() && p != cfg.port) { cfg.port = p; portGeoPending = true; tideLastFetch = 0; tides.clear(); tideError = ""; }
  }
  saveConfig(); buildMarquee(); scrollPos = 0;
  sendJsonOk();
}

void handleAppUpdateCheck() {   // la vérification se fait au démarrage (mémoire libre)
  handleAppInfo();
}

void handleAppUpdateRun() {
  // sans mot de passe : on ne peut installer que la version officielle publiée
  upd.runRequested = true;   // lancé depuis loop(), après avoir répondu
  sendJsonOk();
}

// ---------------------------------------------------------------------------
// Test des LED : une seule LED allumée à la fois, dans l'ordre physique du ruban
// (1re, 2e, 3e…), pour vérifier le câblage et repérer une LED morte.
// ---------------------------------------------------------------------------
int      testIdx = -1, testLoops = 0, testCount = 100;
uint32_t testLast = 0;
uint16_t testMs = 120;   // 0 = au plus vite (≈3 ms : durée d'envoi de 100 LED)

// Test des rangées : d'abord les 7 rangées allumées ensemble (une couleur par
// rangée), puis rangée par rangée, de la 1re (en haut) à la dernière, sur toute
// la ligne. Passe par xyToIndex : vérifie aussi le serpentin et les inversions.
int      rowStep = -1, rowLoops = 0;
uint32_t rowLast = 0;
uint16_t rowMs = 1000;
static const uint8_t ROW_COL[7][3] = {{255,0,0},{255,110,0},{255,220,0},{0,255,0},{0,220,255},{0,60,255},{220,0,255}};

// Test « toutes les LED » : tout le ruban (100 LED, y compris celles hors grille) pendant N s.
uint32_t allStart = 0, allMs = 0;

// Tous les tests passent par le tampon fb + fbFlush : la luminosité réglée (et la
// limite de courant) s'appliquent, en direct, et l'aperçu de l'appli les montre.
uint32_t testFlushAt = 0;

void rowPaint(int only) {          // only = -1 : toutes les rangées
  fbClear();
  for (int y = 0; y < cfg.h; y++) {
    if (only >= 0 && y != only) continue;
    const uint8_t *c = ROW_COL[y % 7];
    for (int x = 0; x < cfg.w; x++) fbSet(x, y, c[0], c[1], c[2]);
  }
}

void testOff() { allMs = 0; testIdx = -1; rowStep = -1; fbClear(); fbFlush(); }

bool testLoop() {
  uint32_t now = millis();
  if (allMs) {
    if (now - allStart >= allMs) { testOff(); return false; }
    if (now - testFlushAt >= 100) {   // re-envoi régulier : la luminosité suit le curseur
      testFlushAt = now;
      for (int i = 0; i < cfg.leds; i++) { fb[i*3] = fb[i*3+1] = fb[i*3+2] = 255; }
      fbFlush();
    }
    return true;
  }
  if (rowStep >= 0) {
    uint32_t wait = rowStep == 0 ? (uint32_t)rowMs * 2 : rowMs;   // la vue « toutes » reste plus longtemps
    if (rowLast && now - rowLast >= wait) {
      rowLast = now;
      if (++rowStep > cfg.h) { rowStep = 0; if (++rowLoops >= 2) { testOff(); return false; } }
      testFlushAt = 0;
    }
    if (!rowLast) rowLast = now;
    if (now - testFlushAt >= 100) { testFlushAt = now; rowPaint(rowStep == 0 ? -1 : rowStep - 1); fbFlush(); }
    return true;
  }
  if (testIdx < 0) return false;
  bool step = now - testLast >= testMs;
  if (!step && now - testFlushAt < 100) return true;
  testFlushAt = now;
  fbClear();
  fb[testIdx*3] = fb[testIdx*3+1] = fb[testIdx*3+2] = 255;   // index du ruban, sans passer par la grille
  fbFlush();
  if (step) {
    testLast = now;
    if (++testIdx >= testCount) {
      testIdx = 0;
      if (++testLoops >= 3) testOff();
    }
  }
  return true;
}

// live=1 : on change seulement la vitesse/durée du test en cours, sans le relancer.
void handleAppTest() {
  bool live = argHas("live");
  String type = argGet("type");
  bool running = type == "all" ? allMs > 0 : type == "rows" ? rowStep >= 0 : testIdx >= 0;
  if (live && !running) { sendJsonOk(); return; }   // test déjà fini : on ne le relance pas
  if (argHas("stop")) testOff();
  else if (type == "all") {
    allMs = constrain(argHas("ms") ? argGet("ms").toInt() : 3000, 1000, 60000);
    if (!live) allStart = millis();
    testIdx = -1; rowStep = -1; testFlushAt = 0;
  }
  else if (type == "rows") {
    rowMs = constrain(argHas("ms") ? argGet("ms").toInt() : 1000, 100, 10000);
    if (!live) { rowStep = 0; rowLoops = 0; rowLast = 0; }
    testIdx = -1; allMs = 0; testFlushAt = 0;
  } else {
    testMs = constrain(argHas("ms") ? argGet("ms").toInt() : 120, 0, 2000);
    if (!live) {
      testCount = constrain(argHas("n") ? argGet("n").toInt() : 100, 1, MAXLEDS);
      testIdx = 0; testLoops = 0; testLast = 0;
    }
    rowStep = -1; allMs = 0;
  }
  sendJsonOk();
}

// Image actuelle de la grille (ce qu'affichent les LED, avant luminosité) :
// w×h pixels « rrggbb » ligne par ligne, pour l'aperçu en direct de l'appli.
String frameHex() {
  String o; o.reserve(cfg.w * cfg.h * 6 + 1);
  static const char *H = "0123456789abcdef";
  for (int y = 0; y < cfg.h; y++) for (int x = 0; x < cfg.w; x++) {
    int i = xyToIndex(x, y);
    uint8_t c[3] = {0, 0, 0};
    if (i >= 0 && i < MAXLEDS) {
      uint8_t v[3] = {fb[i*3], fb[i*3+1], fb[i*3+2]}, rgb[3], o2[3];
      // l'ordre des couleurs est une permutation : on cherche celle qui redonne v
      for (int k = 0; k < 3; k++) rgb[k] = 0;
      orderRGB(1, 2, 3, o2);            // o2[j] = n° (1..3) du canal logique placé en j
      for (int j = 0; j < 3; j++) rgb[o2[j] - 1] = v[j];
      memcpy(c, rgb, 3);
    }
    for (int k = 0; k < 3; k++) { o += H[c[k] >> 4]; o += H[c[k] & 15]; }
  }
  return o;
}
void handleAppFrame() {
  // lumière mesurée en direct (photorésistance) : lecture brute, %, luminosité envoyée
  char lx[32]; snprintf(lx, sizeof(lx), "%d,%d,%d", (int)lroundf(ldrAvg < 0 ? 0 : ldrAvg), lightPercent(), currentBrightness());
  server.sendHeader("X-Light", lx);
  server.sendHeader("Cache-Control", "no-store"); server.sendHeader("Connection", "close"); server.send(200, "text/plain", frameHex()); }

void registerAppRoutes() {
  server.on("/api/test",          HTTP_POST, handleAppTest);
  server.on("/api/frame",         HTTP_GET,  handleAppFrame);
  server.on("/",                  HTTP_GET,  handleAppIndex);
  server.on("/apple-touch-icon.png", HTTP_GET, handleAppIcon);
  server.on("/icon.png",           HTTP_GET, handleAppIcon);
  server.on("/favicon.ico",        HTTP_GET, handleAppIcon);
  server.on("/simple",            HTTP_GET,  handleRoot);   // ancienne page, sans JavaScript
  server.on("/api/info",          HTTP_GET,  handleAppInfo);
  server.on("/api/message",       HTTP_POST, handleAppMessage);
  server.on("/api/message/delete",HTTP_POST, handleAppDelete);
  server.on("/api/message/clear", HTTP_POST, handleAppClear);
  server.on("/api/settings",      HTTP_POST, handleAppSettings);
  server.on("/api/update/check",  HTTP_POST, handleAppUpdateCheck);
  server.on("/api/update/run",    HTTP_POST, handleAppUpdateRun);
}
