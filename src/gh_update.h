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

bool updHttpsGet(const String &url, String &out) {
  std::unique_ptr<BearSSL::WiFiClientSecure> tls(new BearSSL::WiFiClientSecure);
  tls->setInsecure();          // pas de magasin de certificats sur l'ESP8266
  HTTPClient https;
  https.setFollowRedirects(HTTPC_STRICT_FOLLOW_REDIRECTS);
  https.setTimeout(10000);
  if (!https.begin(*tls, url)) return false;
  int code = https.GET();
  bool ok = (code == 200);
  if (ok) out = https.getString();
  else upd.lastError = "HTTP " + String(code);
  https.end();
  return ok;
}

// Renvoie true si une version plus récente est disponible.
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
  return upd.latestBuild > FW_BUILD && upd.binUrl.length();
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

// Télécharge et installe. Ne revient qu'en cas d'échec (sinon redémarrage).
// Appelée au démarrage, AVANT le serveur web et la météo, pour avoir le
// maximum de mémoire libre (la connexion HTTPS en demande beaucoup).
bool updRun() {
  if (!upd.binUrl.length() && !updCheck()) { updSaveError("vérification impossible : " + upd.lastError); return false; }
  Serial.printf("Mise à jour %s -> %s\n", FW_VERSION, upd.latestVersion.c_str());
  strip.ClearTo(RgbColor(0)); strip.Show();
  BearSSL::WiFiClientSecure tls;
  tls.setInsecure();
  // Moins de mémoire si le serveur accepte des fragments TLS plus petits
  String host = upd.binUrl.substring(upd.binUrl.indexOf("//") + 2);
  host = host.substring(0, host.indexOf('/'));
  bool mfln = tls.probeMaxFragmentLength(host.c_str(), 443, 1024);
  if (mfln) tls.setBufferSizes(1024, 1024);
  Serial.printf("Mémoire libre %u, MFLN %d\n", ESP.getFreeHeap(), mfln);
  updSaveError("installation interrompue (mémoire libre " + String(ESP.getFreeHeap()) + ")");
  ESPhttpUpdate.setFollowRedirects(HTTPC_STRICT_FOLLOW_REDIRECTS);
  ESPhttpUpdate.rebootOnUpdate(true);
  t_httpUpdate_return r = ESPhttpUpdate.update(tls, upd.binUrl);
  if (r == HTTP_UPDATE_FAILED) { updSaveError("échec : " + ESPhttpUpdate.getLastErrorString()); return false; }
  if (r == HTTP_UPDATE_NO_UPDATES) { updSaveError("aucun fichier reçu"); return false; }
  return r == HTTP_UPDATE_OK;
}

// Demande une installation : on note un drapeau et on redémarre ;
// l'installation se fait au démarrage suivant, mémoire encore vide.
void updSchedule() {
  File f = LittleFS.open("/update.pending", "w");
  if (f) { f.print(upd.binUrl); f.close(); }
  f = LittleFS.open("/update.target", "w");
  if (f) { f.print(upd.latestBuild); f.close(); }
  delay(300);
  ESP.restart();
}

// À appeler dans loop() quand le Wi-Fi est connecté.
// Les versions compilées à la main (FW_BUILD = 0) ne se mettent jamais à jour
// toutes seules : seulement avec le bouton de la web app.
void updLoop() {
  if (WiFi.status() != WL_CONNECTED) return;
  static bool bootDone = false;
  if (!bootDone) {
    bootDone = true;
    updLoadError();
    File t = LittleFS.open("/update.target", "r");
    if (t) {
      int target = t.readString().toInt(); t.close();
      if (FW_BUILD >= target) {           // la dernière installation a réussi
        LittleFS.remove("/update.target"); LittleFS.remove("/update.log"); upd.lastError = "";
      } else if (!LittleFS.exists("/update.pending")) {
        upd.failedBuild = target;         // elle a échoué : pas de nouvel essai automatique
      }
    }
    if (LittleFS.exists("/update.pending")) {
      LittleFS.remove("/update.pending");
      updRun();                      // ne revient qu'en cas d'échec
      upd.failedBuild = upd.latestBuild;
      return;
    }
  }
  if (upd.runRequested) { upd.runRequested = false; if (updCheck()) updSchedule(); return; }
  bool due = (!upd.checkedOnce && millis() > 30000UL) ||
             (upd.checkedOnce && millis() - upd.lastCheck > UPD_PERIOD_MS);
  if (!due) return;
  // Pas de nouvel essai automatique d'une version qui a déjà échoué (évite une boucle
  // de redémarrages) : seul le bouton « Installer » de la web app la retente.
  if (updCheck() && FW_BUILD > 0 && upd.latestBuild != upd.failedBuild) updSchedule();
}
