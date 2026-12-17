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
  strip.ClearTo(RgbColor(0)); strip.Show();
  std::unique_ptr<BearSSL::WiFiClientSecure> tls(new BearSSL::WiFiClientSecure);
  updPrepareTls(*tls, upd.binUrl);
  ESPhttpUpdate.setFollowRedirects(HTTPC_STRICT_FOLLOW_REDIRECTS);
  ESPhttpUpdate.rebootOnUpdate(true);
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

// À appeler dans loop() quand le Wi-Fi est connecté, AVANT de démarrer le
// serveur web et la météo.
//  - Au démarrage : vérifie GitHub et installe si une version plus récente existe.
//  - Toutes les 6 h : vérifie ; si une version est disponible, redémarre pour l'installer.
//  - Chaque nuit vers 4 h : redémarre (mémoire remise à neuf, vérification au démarrage).
// Une version dont l'installation a échoué n'est pas retentée toute seule (pas de
// boucle de redémarrages) : seul le bouton de la web app la retente.
// Les versions compilées à la main (FW_BUILD = 0) ne s'installent que via ce bouton.
#ifndef DEVICE_SELF_UPDATE
#define DEVICE_SELF_UPDATE 0
#endif
void updLoop() {
  // Désactivé par défaut : avec ~23 Ko de mémoire, la connexion HTTPS à GitHub
  // fait planter l'ESP8266. C'est la web app (le téléphone) qui télécharge le
  // firmware sur GitHub et l'envoie à la carte par /update, en HTTP local.
  if (!DEVICE_SELF_UPDATE) {
    static bool cleaned = false;
    if (!cleaned) { cleaned = true; LittleFS.remove("/update.checking"); LittleFS.remove("/update.pending");
                    LittleFS.remove("/update.target"); LittleFS.remove("/update.log"); }
    upd.runRequested = false;
    return;
  }
  if (WiFi.status() != WL_CONNECTED) return;
  static bool bootDone = false;
  static uint32_t connectedAt = 0;
  if (!bootDone) {
    if (!connectedAt) connectedAt = millis();
    if (millis() - connectedAt < 3000) return;     // laisser le Wi-Fi se stabiliser
    bootDone = true;
    updLoadError();
    // Garde-fou : si la vérification précédente a fait planter la carte,
    // on ne la refait pas toute seule (sinon boucle de redémarrages).
    if (LittleFS.exists("/update.checking")) {
      LittleFS.remove("/update.checking");
      LittleFS.remove("/update.pending");
      updSaveError("la vérification au démarrage a fait redémarrer la carte (" + ESP.getResetReason() + ")");
      upd.lastCheck = millis();
      return;
    }
    bool forced = LittleFS.exists("/update.pending");
    if (forced) LittleFS.remove("/update.pending");
    File t = LittleFS.open("/update.target", "r");
    if (t) {
      int target = t.readString().toInt(); t.close();
      if (FW_BUILD >= target) {           // la dernière installation a réussi
        LittleFS.remove("/update.target"); LittleFS.remove("/update.log"); upd.lastError = "";
      } else upd.failedBuild = target;    // elle a échoué
    }
    if (forced || FW_BUILD > 0) {
      File c = LittleFS.open("/update.checking", "w"); if (c) { c.print("1"); c.close(); }
      bool avail = updCheck();
      LittleFS.remove("/update.checking");
      if (avail && (forced || (FW_BUILD > 0 && upd.latestBuild != upd.failedBuild))) {
        updRun();                         // ne revient qu'en cas d'échec
        upd.failedBuild = upd.latestBuild;
      } else if (forced && upd.lastError.length()) {
        updSaveError(upd.lastError);
      }
    }
    return;
  }
  if (upd.runRequested) { upd.runRequested = false; updRebootAndInstall(true); return; }
  // Redémarrage de nuit (une fois par jour au plus)
  if (FW_BUILD > 0 && millis() > 20UL * 3600UL * 1000UL && time(nullptr) > 1700000000) {
    time_t now = time(nullptr); struct tm *tmv = localtime(&now);
    if (tmv->tm_hour == 4 && tmv->tm_min < 10) { updRebootAndInstall(false); return; }
  }
  if (millis() - upd.lastCheck < UPD_PERIOD_MS) return;
  if (updCheck() && FW_BUILD > 0 && upd.latestBuild != upd.failedBuild) updRebootAndInstall(true);
}
