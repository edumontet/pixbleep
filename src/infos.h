// Affichages PixBleep : heure fixe (style A), infos au choix (date, météo,
// températures d'hier et de demain, lune, marée) et texte défilant.
// Inclus dans main.cpp à la place de l'ancien buildMarquee()/render().
#pragma once
#include <math.h>

bool httpsGet(const String &url, String &out);

// Bits de cfg.info
#define INF_DATE   0x01
#define INF_WX     0x02
#define INF_HIER   0x04
#define INF_DEMAIN 0x08
#define INF_LUNE   0x10
#define INF_MAREE  0x20

// Couleurs : 0 = couleur choisie dans l'appli, les autres sont fixes
enum { C_USER = 0, C_CYAN, C_AMBER, C_PINK, C_MOON, C_SEA, C_GREY, C_WHITE };
static const uint8_t PALETTE[][3] = {
  {0,0,0}, {56,189,248}, {251,191,36}, {244,114,182}, {253,230,138}, {96,165,250}, {148,163,184}, {238,241,246}
};

float tYmax = NAN, tYmin = NAN, tTmax = NAN, tTmin = NAN;   // hier / demain

// ---------------------------------------------------------------------------
// Lune (calcul local, sans Internet)
// ---------------------------------------------------------------------------
float moonPhase() {   // 0 = nouvelle lune, 0.5 = pleine lune
  double days = ((double)time(nullptr) - 947182440.0) / 86400.0;   // NL du 6 janv. 2000
  double p = fmod(days / 29.530588853, 1.0);
  return p < 0 ? p + 1 : p;
}
int moonPercent() { return (int)lround(50.0 * (1.0 - cos(2 * M_PI * moonPhase()))); }

void pushMoon() {
  float p = moonPhase(), k = cosf(2 * M_PI * p);
  int pct = moonPercent();
  for (int x = -3; x <= 3; x++) {
    uint8_t bits = 0;
    for (int y = -3; y <= 3; y++) {
      float d2 = x * x + y * y;
      if (d2 > 10.5f) continue;                     // disque de rayon ~3
      float w = sqrtf(fmaxf(0, 10.5f - y * y));
      float xx = (p < 0.5f) ? x : -x;               // croissante : côté droit éclairé
      bool lit = xx + 0.5f > k * w;
      bool rim = d2 > 6.5f;
      if (lit || (pct < 6 && rim)) bits |= 1 << (y + 3);
    }
    pushCol(bits);
  }
  pushBlank(1);
}

// ---------------------------------------------------------------------------
// Marée (Open-Meteo Marine, hauteur d'eau modélisée ; coefficient estimé
// à partir du marnage à Brest : coef 100 ≈ 6,10 m)
// ---------------------------------------------------------------------------
struct TideEv { time_t t; float h; bool high; int coef; };
std::vector<TideEv> tides;
uint32_t tideLastFetch = 0;
bool     portGeoPending = false;
String   tideError;

static void findExtrema(JsonArray tm, JsonArray v, std::vector<TideEv> &out) {
  int n = v.size();
  for (int i = 1; i + 1 < n; i++) {
    if (v[i].isNull() || v[i-1].isNull() || v[i+1].isNull()) continue;
    float a = v[i-1], b = v[i], c = v[i+1];
    bool hi = b > a && b >= c, lo = b < a && b <= c;
    if (!hi && !lo) continue;
    float den = a - 2 * b + c, d = den != 0 ? 0.5f * (a - c) / den : 0;
    if (d > 0.5f) d = 0.5f;
    if (d < -0.5f) d = -0.5f;
    TideEv e; e.t = (time_t)(tm[i].as<long>() + lroundf(d * 3600)); e.h = b - 0.25f * (a - c) * d;
    e.high = hi; e.coef = 0;
    out.push_back(e);
  }
}

void geocodePort() {
  String body;
  if (!httpsGet("https://geocoding-api.open-meteo.com/v1/search?count=1&language=fr&name=" + urlEncode(cfg.port), body)) return;
  JsonDocument d;
  if (!deserializeJson(d, body) && d["results"][0]) {
    cfg.portLat = d["results"][0]["latitude"].as<float>();
    cfg.portLon = d["results"][0]["longitude"].as<float>();
    portGeoPending = false;
    saveConfig();
  } else { portGeoPending = false; tideError = "port introuvable"; }
}

void fetchTide() {
  tideLastFetch = millis();
  if (WiFi.status() != WL_CONNECTED) return;
  if (portGeoPending) { geocodePort(); if (portGeoPending) return; }
  char url[300];
  snprintf(url, sizeof(url),
    "https://marine-api.open-meteo.com/v1/marine?latitude=%.4f,48.3800&longitude=%.4f,-4.5200"
    "&hourly=sea_level_height_msl&past_days=1&forecast_days=2&timeformat=unixtime&timezone=GMT",
    cfg.portLat, cfg.portLon);
  String body;
  if (!httpsGet(url, body)) { tideError = "marée indisponible"; tideLastFetch = millis() - 10200000UL; return; }  // réessai dans 10 min
  JsonDocument filter;
  filter[0]["hourly"]["time"] = true;
  filter[0]["hourly"]["sea_level_height_msl"] = true;
  JsonDocument d;
  if (deserializeJson(d, body, DeserializationOption::Filter(filter)) || !d.is<JsonArray>() || d.size() < 2) {
    tideError = "réponse marée illisible"; return;
  }
  body = String();
  std::vector<TideEv> port, brest;
  findExtrema(d[0]["hourly"]["time"], d[0]["hourly"]["sea_level_height_msl"], port);
  findExtrema(d[1]["hourly"]["time"], d[1]["hourly"]["sea_level_height_msl"], brest);
  // coefficient de chaque pleine mer à Brest
  for (size_t i = 0; i < brest.size(); i++) {
    if (!brest[i].high) continue;
    float lows = 0; int nl = 0;
    if (i > 0 && !brest[i-1].high) { lows += brest[i-1].h; nl++; }
    if (i + 1 < brest.size() && !brest[i+1].high) { lows += brest[i+1].h; nl++; }
    if (!nl) continue;
    brest[i].coef = constrain((int)lroundf((brest[i].h - lows / nl) / 6.10f * 100), 20, 120);
  }
  // chaque pleine mer du port reçoit le coefficient de la PM de Brest la plus proche
  for (auto &e : port) {
    if (!e.high) continue;
    long best = 1L << 30;
    for (auto &b : brest) if (b.high && b.coef && labs((long)(b.t - e.t)) < best) { best = labs((long)(b.t - e.t)); e.coef = b.coef; }
  }
  tides = port;
  tideError = "";
}

// Prochaines pleine et basse mer (à partir de maintenant)
const TideEv* nextTide(bool high) {
  time_t now = time(nullptr);
  for (auto &e : tides) if (e.high == high && e.t > now - 600) return &e;
  return nullptr;
}
String hhmm(time_t t) {
  struct tm *x = localtime(&t); char b[8];
  snprintf(b, sizeof(b), "%02d:%02d", x->tm_hour, x->tm_min); return String(b);
}

// ---------------------------------------------------------------------------
// Texte défilant
// ---------------------------------------------------------------------------
String degPair(float mx, float mn) {
  char b[16]; snprintf(b, sizeof(b), "%d/%d\x7f", (int)lroundf(mx), (int)lroundf(mn)); return String(b);
}

void pushInfos() {
  if (cfg.info & INF_DATE) { String d = dateString(); if (d.length()) { curCol = C_PINK; pushText(d); pushBlank(4); } }
  if ((cfg.info & INF_WX) && !isnan(wxTemp)) {
    curCol = C_WHITE; pushIcon(wxIcon(wxCode));
    char tb[12]; snprintf(tb, sizeof(tb), "%d\x7f""C", (int)lroundf(wxTemp));
    pushText(String(tb)); pushBlank(4);
  }
  if ((cfg.info & INF_HIER) && !isnan(tYmax)) { curCol = C_GREY; pushText("HIER " + degPair(tYmax, tYmin)); pushBlank(4); }
  if ((cfg.info & INF_DEMAIN) && !isnan(tTmax)) { curCol = C_AMBER; pushText("DEMAIN " + degPair(tTmax, tTmin)); pushBlank(4); }
  if ((cfg.info & INF_LUNE) && timeReady()) { curCol = C_MOON; pushMoon(); pushText(String(moonPercent()) + "%"); pushBlank(4); }
  if (cfg.info & INF_MAREE) {
    const TideEv *pm = nextTide(true), *bm = nextTide(false);
    curCol = C_SEA;
    String a = pm ? "PM " + hhmm(pm->t) + (pm->coef ? " COEF " + String(pm->coef) : "") : "";
    String b = bm ? "BM " + hhmm(bm->t) : "";
    String t = (pm && bm && bm->t < pm->t) ? b + "  " + a : a + "  " + b;
    t.trim();
    if (t.length()) { pushText(t); pushBlank(4); }
  }
  curCol = C_USER;
}

bool marqueeHasContent = false;

void buildMarquee() {
  colBuf.clear(); colCol.clear(); curCol = C_USER;
  pushBlank(cfg.w);
  size_t base = colBuf.size();
  // Pas encore de Wi-Fi : on indique comment configurer
  if (portalActive && WiFi.status() != WL_CONNECTED) {
    pushText(String("WIFI ? ") + apName); pushBlank(cfg.w);
    marqueeHasContent = true; marqueeBuiltAt = millis();
    return;
  }
  if (notice.length() && (int32_t)(noticeUntil - millis()) > 0) { pushText(notice); pushBlank(6); }
  if (cfg.mode == 0 || !timeReady()) { curCol = C_CYAN; pushText(clockString()); pushBlank(4); curCol = C_USER; }
  if (cfg.mode != 1) pushInfos();
  for (auto &m : messages) { pushText(m); pushBlank(4); }
  marqueeHasContent = colBuf.size() > base;
  pushBlank(cfg.w);
  marqueeBuiltAt = millis();
}

void colorOf(uint8_t idx, int src, uint8_t &r, uint8_t &g, uint8_t &b) {
  if (cfg.rainbow) { RgbColor c = HslColor(((src * 6) % 360) / 360.0f, 1.0f, 0.5f); r = c.R; g = c.G; b = c.B; return; }
  if (idx == C_USER || !cfg.multi || idx >= sizeof(PALETTE) / 3) { r = cfg.r; g = cfg.g; b = cfg.b; return; }
  r = PALETTE[idx][0]; g = PALETTE[idx][1]; b = PALETTE[idx][2];
}

void render() {
  fbClear();
  int total = colBuf.size();
  if (total) {
    int yoff = (cfg.h - 7) / 2; if (yoff < 0) yoff = 0;
    for (int x = 0; x < cfg.w; x++) {
      int src = scrollPos + x;
      if (src < 0 || src >= total) continue;
      uint8_t bits = colBuf[src];
      uint8_t r, g, b; colorOf(src < (int)colCol.size() ? colCol[src] : 0, src, r, g, b);
      for (int row = 0; row < 7; row++) if (bits & (1 << row)) fbSet(x, row + yoff, r, g, b);
    }
  }
  fbFlush();
}

// ---------------------------------------------------------------------------
// Heure fixe, style A : chiffres 3×5, heures cyan, minutes jaunes,
// barre des secondes sur la ligne du bas.
// ---------------------------------------------------------------------------
static const uint8_t DIG3[10][3] = {
  {0x1F,0x11,0x1F}, {0x12,0x1F,0x10}, {0x1D,0x15,0x17}, {0x15,0x15,0x1F}, {0x07,0x04,0x1F},
  {0x17,0x15,0x1D}, {0x1F,0x15,0x1D}, {0x01,0x01,0x1F}, {0x1F,0x15,0x1F}, {0x17,0x15,0x1F}
};

void drawDigit(int x0, int yoff, int d, const uint8_t *c) {
  if (d < 0) return;
  for (int cx = 0; cx < 3; cx++)
    for (int row = 0; row < 5; row++)
      if (DIG3[d][cx] & (1 << row)) fbSet(x0 + cx, row + yoff, c[0], c[1], c[2]);
}

void renderClock() {
  fbClear();
  time_t now = time(nullptr); struct tm *t = localtime(&now);
  int h = t->tm_hour;
  if (!cfg.h24) { h %= 12; if (!h) h = 12; }
  int yoff = (cfg.h - 7) / 2; if (yoff < 0) yoff = 0;
  int x0 = (cfg.w - 14) / 2; if (x0 < 0) x0 = 0;
  uint8_t user[3] = {cfg.r, cfg.g, cfg.b};
  const uint8_t *ch = cfg.multi ? PALETTE[C_CYAN] : user, *cm = cfg.multi ? PALETTE[C_AMBER] : user;
  drawDigit(x0 + 0,  yoff, (cfg.h24 || h >= 10) ? h / 10 : -1, ch);
  drawDigit(x0 + 4,  yoff, h % 10, ch);
  drawDigit(x0 + 7,  yoff, t->tm_min / 10, cm);
  drawDigit(x0 + 11, yoff, t->tm_min % 10, cm);
  int n = (t->tm_sec * 14 + 30) / 60;   // la ligne se remplit pendant la minute
  for (int x = 0; x < n; x++) fbSet(x0 + x, yoff + 6, 100, 116, 139);
  fbFlush();
}

// ---------------------------------------------------------------------------
// Enchaînement des modes
// ---------------------------------------------------------------------------
bool scrollingNow() {
  if (cfg.mode == 0 || !timeReady()) return true;
  if (portalActive && WiFi.status() != WL_CONNECTED) return true;
  if (infoActive && !marqueeHasContent) infoActive = false;
  return infoActive;
}

bool infoDue() {
  static int lastMin = -1;
  time_t now = time(nullptr); struct tm *t = localtime(&now);
  if (t->tm_min == lastMin) return false;
  bool first = lastMin < 0;
  lastMin = t->tm_min;
  return !first && (t->tm_min % cfg.every) == 0;
}

void startInfo() { infoActive = true; buildMarquee(); scrollPos = 0; lastStep = 0; }
