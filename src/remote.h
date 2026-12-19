// ---------------------------------------------------------------------------
// Accès par Internet (comme l'appli Bus 52) : le PixBleep, derrière la box, va
// voir toutes les quelques secondes le relais Cloudflare (worker/worker.js).
// Il y dépose son état (même JSON que /api/info) et repart avec les ordres
// envoyés depuis https://edumontet.github.io/pixbleep/app/.
// Une seule connexion HTTPS gardée ouverte (keep-alive) + reprise de session :
// pas de nouvelle poignée de main TLS à chaque passage.
// ---------------------------------------------------------------------------
#pragma once

BearSSL::WiFiClientSecure *rTls = nullptr;
BearSSL::Session rSess;
uint32_t rNext = 15000, rLastOk = 0;
uint16_t rFail = 0;

bool remoteOk() { return rLastOk && millis() - rLastOk < 60000UL; }

void remoteDrop() { if (rTls) { rTls->stop(); delete rTls; rTls = nullptr; } }

void remoteRun(const String &u, JsonObject a) {
  remoteArgs = &a;
  if      (u == "/api/message")        handleAppMessage();
  else if (u == "/api/message/delete") handleAppDelete();
  else if (u == "/api/message/clear")  handleAppClear();
  else if (u == "/api/settings")       handleAppSettings();
  else if (u == "/api/test")           handleAppTest();
  else if (u == "/api/update/run")     handleAppUpdateRun();
  remoteArgs = nullptr;
}

static bool rReadLine(String &out, uint32_t until) {
  out = "";
  while ((int32_t)(millis() - until) < 0) {
    while (rTls->available()) {
      char c = rTls->read();
      if (c == '\n') return true;
      if (c != '\r' && out.length() < 512) out += c;
    }
    if (!rTls->connected()) return false;
    delay(1);
  }
  return false;
}

static void rFailed(const String &why) {
  remoteErr = why; remoteDrop();
  rFail++;
  rNext = millis() + (rFail < 3 ? 5000UL : rFail < 10 ? 30000UL : 120000UL);
}

void remoteLoop() {
  if (!cfg.remote || WiFi.status() != WL_CONNECTED || portalActive) return;
  if ((int32_t)(millis() - rNext) < 0) return;
  rNext = millis() + 10000UL;
  if (!rTls) {
    if (ESP.getMaxFreeBlockSize() < 14000) { remoteErr = "mémoire insuffisante"; rNext = millis() + 30000UL; return; }
    rTls = new BearSSL::WiFiClientSecure;
    rTls->setInsecure();
    rTls->setBufferSizes(4096, 1024);   // Cloudflare envoie de petits blocs TLS
    rTls->setSession(&rSess);
    rTls->setTimeout(4000);
  }
  if (!rTls->connected()) {
    rTls->stop();
    if (!rTls->connect(RELAY_HOST, 443)) { rFailed("relais injoignable"); return; }
  }
  String body = appInfoJson(true);
  String req = String("POST /d/") + cfg.hostname + "/poll HTTP/1.1\r\nHost: " RELAY_HOST "\r\nX-Key: " + cfg.rkey +
               "\r\nContent-Type: application/json\r\nConnection: keep-alive\r\nContent-Length: " + body.length() + "\r\n\r\n";
  rTls->print(req); rTls->print(body);
  uint32_t until = millis() + 5000;
  String line;
  if (!rReadLine(line, until)) { rFailed("pas de réponse"); return; }
  int code = line.substring(9, 12).toInt();
  int len = -1; bool chunked = false, close = false;
  while (rReadLine(line, until) && line.length()) {
    String l = line; l.toLowerCase();
    if (l.startsWith("content-length:")) len = l.substring(15).toInt();
    else if (l.startsWith("transfer-encoding:") && l.indexOf("chunked") > 0) chunked = true;
    else if (l.startsWith("connection:") && l.indexOf("close") > 0) close = true;
  }
  String resp;
  if (chunked) {
    while (rReadLine(line, until)) {
      int n = strtol(line.c_str(), nullptr, 16);
      if (n <= 0) { rReadLine(line, until); break; }
      while (n > 0 && (int32_t)(millis() - until) < 0) { if (rTls->available()) { resp += (char)rTls->read(); n--; } else delay(1); }
      rReadLine(line, until);
    }
  } else if (len >= 0) {
    while ((int)resp.length() < len && (int32_t)(millis() - until) < 0) { if (rTls->available()) resp += (char)rTls->read(); else if (!rTls->connected()) break; else delay(1); }
  }
  if (close) remoteDrop();
  if (code != 200) { rFailed("relais : erreur " + String(code)); return; }
  rFail = 0; rLastOk = millis(); remoteErr = "";
  JsonDocument d;
  if (deserializeJson(d, resp)) return;
  uint32_t next = d["next"] | 10000;
  rNext = millis() + constrain(next, 1000UL, 60000UL);
  for (JsonObject c : d["cmds"].as<JsonArray>()) {
    String u = (const char *)(c["u"] | "");
    JsonObject a = c["d"].as<JsonObject>();
    remoteRun(u, a);
  }
}
