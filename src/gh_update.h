// Mise à jour automatique depuis GitHub (GitHub Pages).
// Le CI publie <site>/firmware/manifest.json : {"version":"1.1.42","build":42,"bin":"pixbleep-d1mini.bin"}
// Le PixBleep le lit au démarrage puis toutes les 6 h. Si "build" est plus grand que
// le sien, il télécharge le .bin et redémarre (l'ancienne version reste intacte
// tant que le téléchargement n'est pas complet et vérifié).
//
// À inclure dans main.cpp APRÈS la définition de strip / cfg.
#pragma once
#include <ESP8266httpUpdate.h>

#ifndef UPDATE_MANIFEST_URL
#define UPDATE_MANIFEST_URL ""
#endif

struct UpdState {
  int      latestBuild = -1;
  String   latestVersion;
  String   binUrl;
  String   lastError;
  uint32_t lastCheck = 0;
  bool     checkedOnce = false;
  bool     runRequested = false;
  int      failedBuild = -1;     // version dont l'installation a déjà échoué
} upd;

static const uint32_t UPD_PERIOD_MS = 6UL * 3600UL * 1000UL;

// Client HTTPS : petits tampons si le serveur accepte MFLN, sinon tampon complet
// (16 Ko, cas de GitHub Pages). Il faut donc beaucoup de mémoire d'un seul bloc :
// c'est pour ça que vérification et installation se font au démarrage.
String updHost(const String &url) {
  String h = url.substring(url.indexOf("//") + 2);
  return h.substring(0, h.indexOf('/'));
}
void updPrepareTls(BearSSL::WiFiClientSecure &tls, const String &url) {
  tls.setInsecure();          // pas de magasin de certificats sur l'ESP8266
}
String memInfo() {
  return " (mémoire " + String(ESP.getFreeHeap()) + ", bloc " + String(ESP.getMaxFreeBlockSize()) + ")";
}

// ---- Pendant le démarrage : quelque chose bouge sur les LED ----
// Une comète cyan traverse la matrice tant qu'on attend le Wi-Fi / GitHub ;
// pendant le téléchargement d'une mise à jour, la matrice se remplit en vert.
uint32_t bootFrame = 0, bootLast = 0;
void bootTick() {
  if (millis() - bootLast < 60) return;
  bootLast = millis();
  fbClear();
  int n = cfg.w + 6, p = bootFrame++ % n;
  for (int k = 0; k < 5; k++) {
    int x = p - k; if (x < 0 || x >= cfg.w) continue;
    uint8_t v = 255 >> k;
    for (int y = cfg.h / 2 - 1; y <= cfg.h / 2 + 1; y++) fbSet(x, y, 0, (uint16_t)v * 190 / 255, v);
  }
  fbFlush();
}
void bootProgress(int pct) {
  fbClear();
  int n = cfg.w * cfg.h * constrain(pct, 0, 100) / 100;
  for (int i = 0; i < n; i++) fbSet(i % cfg.w, i / cfg.w, 40, 220, 90);
  fbFlush();
}

bool updHttpsGet(const String &url, String &out) {
  std::unique_ptr<BearSSL::WiFiClientSecure> tls(new BearSSL::WiFiClientSecure);
  updPrepareTls(*tls, url);
  HTTPClient https;
  https.setFollowRedirects(HTTPC_STRICT_FOLLOW_REDIRECTS);
  https.setTimeout(10000);
  if (!https.begin(*tls, url)) return false;
  int code = https.GET();
  bool ok = (code == 200);
  if (ok) out = https.getString();
  else upd.lastError = "vérification impossible : " + (code < 0 ? https.errorToString(code) : "HTTP " + String(code)) + memInfo();
  https.end();
  return ok;
}

// Journal persistant : la dernière erreur survit au redémarrage.
void updSaveError(const String &e) {
  upd.lastError = e;
  File f = LittleFS.open("/update.log", "w");
  if (f) { f.print(e); f.close(); }
}
void updLoadError() {
  File f = LittleFS.open("/update.log", "r");
  if (f) { upd.lastError = f.readString(); f.close(); }
}

// Lit le manifeste. Renvoie true si une version plus récente est disponible.
bool updCheck() {
  upd.lastCheck = millis();
  upd.checkedOnce = true;
  if (!strlen(UPDATE_MANIFEST_URL)) { upd.lastError = "aucune adresse de mise à jour"; return false; }
  if (WiFi.status() != WL_CONNECTED) { upd.lastError = "pas de Wi-Fi"; return false; }
  String body;
  if (!updHttpsGet(UPDATE_MANIFEST_URL, body)) return false;
  JsonDocument d;
  if (deserializeJson(d, body)) { upd.lastError = "manifeste illisible"; return false; }
  upd.latestBuild   = d["build"] | -1;
  upd.latestVersion = (const char *)(d["version"] | "");
  String bin = (const char *)(d["bin"] | "");
  if (bin.length() && !bin.startsWith("http")) {
    String base = UPDATE_MANIFEST_URL;
    base = base.substring(0, base.lastIndexOf('/') + 1);
    bin = base + bin;
  }
  upd.binUrl = bin;
  if (upd.lastError.startsWith("vérification")) upd.lastError = "";
  return upd.latestBuild > FW_BUILD && upd.binUrl.length();
}

// Télécharge et installe. Ne revient qu'en cas d'échec (sinon redémarrage).
bool updRun() {
  Serial.printf("Mise à jour %s -> %s\n", FW_VERSION, upd.latestVersion.c_str());
  File f = LittleFS.open("/update.target", "w");
  if (f) { f.print(upd.latestBuild); f.close(); }
  updSaveError("installation interrompue" + memInfo());
  std::unique_ptr<BearSSL::WiFiClientSecure> tls(new BearSSL::WiFiClientSecure);
  updPrepareTls(*tls, upd.binUrl);
  ESPhttpUpdate.setFollowRedirects(HTTPC_STRICT_FOLLOW_REDIRECTS);
  ESPhttpUpdate.rebootOnUpdate(true);
  ESPhttpUpdate.onProgress([](int cur, int total) { bootProgress(total > 0 ? (int)((int64_t)cur * 100 / total) : 0); });
  t_httpUpdate_return r = ESPhttpUpdate.update(*tls, upd.binUrl);
  if (r == HTTP_UPDATE_FAILED) { updSaveError("échec de l'installation : " + ESPhttpUpdate.getLastErrorString() + memInfo()); return false; }
  if (r == HTTP_UPDATE_NO_UPDATES) { updSaveError("aucun fichier reçu"); return false; }
  return r == HTTP_UPDATE_OK;
}

// Redémarre pour vérifier / installer au démarrage, mémoire encore libre.
void updRebootAndInstall(bool force) {
  if (force) { File f = LittleFS.open("/update.pending", "w"); if (f) { f.print("1"); f.close(); } }
  delay(300);
  ESP.restart();
}

#ifndef DEVICE_SELF_UPDATE
#define DEVICE_SELF_UPDATE 1
#endif

// Mise à jour « à froid » : appelée tout au début de setup(), AVANT le ruban,
// le portail et le serveur web, quand la mémoire est encore d'un seul bloc
// (la connexion HTTPS à GitHub Pages a besoin d'environ 17 Ko contigus).
// Le Wi-Fi est relancé avec les identifiants déjà enregistrés.
// Garde-fou : si la tentative précédente a fait planter la carte, on saute
// une fois (pas de boucle de redémarrages).
void updBoot() {
  updLoadError();
  bool forced = LittleFS.exists("/update.pending");
  LittleFS.remove("/update.pending");
  File t = LittleFS.open("/update.target", "r");
  if (t) {
    int target = t.readString().toInt(); t.close();
    if (FW_BUILD >= target) { LittleFS.remove("/update.target"); LittleFS.remove("/update.log"); upd.lastError = ""; }
    else upd.failedBuild = target;
  }
  if (!DEVICE_SELF_UPDATE || !strlen(UPDATE_MANIFEST_URL)) return;
  if (!forced && FW_BUILD == 0) return;            // version compilée à la main
  if (LittleFS.exists("/update.checking")) {
    LittleFS.remove("/update.checking");
    updSaveError("la vérification précédente a fait redémarrer la carte (" + ESP.getResetReason() + ")");
    return;
  }
  WiFi.persistent(false);
  WiFi.mode(WIFI_STA);
  WiFi.begin();                                     // identifiants enregistrés
  uint32_t t0 = millis();
  while (WiFi.status() != WL_CONNECTED && millis() - t0 < 12000) { bootTick(); delay(20); }
  if (WiFi.status() != WL_CONNECTED) return;
  File c = LittleFS.open("/update.checking", "w"); if (c) { c.print("1"); c.close(); }
  Serial.printf("Vérification des mises à jour%s\n", memInfo().c_str());
  bootTick();
  bool avail = updCheck();
  if (avail && (forced || upd.latestBuild != upd.failedBuild)) {
    LittleFS.remove("/update.checking");
    updRun();                                       // ne revient qu'en cas d'échec
    upd.failedBuild = upd.latestBuild;
  } else if (upd.lastError.length()) updSaveError(upd.lastError);
  LittleFS.remove("/update.checking");
}

// Dans loop() : installation demandée par l'appli, et redémarrage de nuit
// (vers 4 h) qui sert aussi à aller chercher la nouvelle version.
void updLoop() {
  if (upd.runRequested) { upd.runRequested = false; updRebootAndInstall(true); return; }
  if (!DEVICE_SELF_UPDATE || FW_BUILD == 0) return;
  if (millis() > 3600UL * 1000UL && time(nullptr) > 1700000000) {
    time_t now = time(nullptr); struct tm *tmv = localtime(&now);
    if (tmv->tm_hour == 4 && tmv->tm_min < 5) updRebootAndInstall(false);
  }
}
