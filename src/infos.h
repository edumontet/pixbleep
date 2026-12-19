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
#define INF_NEXT20 0x40
#define INF_ALL    0x7F

// Couleurs : 0 = couleur choisie dans l'appli, les autres sont fixes
enum { C_USER = 0, C_CYAN, C_AMBER, C_PINK, C_MOON, C_SEA, C_GREY, C_WHITE };
static const uint8_t PALETTE[][3] = {
  {0,0,0}, {56,189,248}, {251,191,36}, {244,114,182}, {253,230,138}, {96,165,250}, {148,163,184}, {238,241,246}
};

float tYmax = NAN, tYmin = NAN, tTmax = NAN, tTmin = NAN;   // hier / demain
int   tCode = -1;                  // temps de demain (code WMO)
int   w20Code = -1;                // temps dans 20 minutes
float w20Rain = NAN;               // pluie dans 20 min (mm / 15 min)

// ---------------------------------------------------------------------------
// Lune (calcul local, sans Internet)
// ---------------------------------------------------------------------------
float moonPhase() {   // 0 = nouvelle lune, 0.5 = pleine lune
  double days = ((double)time(nullptr) - 947182440.0) / 86400.0;   // NL du 6 janv. 2000
  double p = fmod(days / 29.530588853, 1.0);
  return p < 0 ? p + 1 : p;
}
int moonPercent() { return (int)lround(50.0 * (1.0 - cos(2 * M_PI * moonPhase()))); }

void moonCols(uint8_t out[7]) {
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
    out[x + 3] = bits;
  }
}
void pushMoon() { uint8_t c[7]; moonCols(c); for (int i = 0; i < 7; i++) pushCol(c[i]); pushBlank(1); }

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

const char* wxWord(int c) {
  if (c < 0) return "";
  if (c == 0) return "SOLEIL";
  if (c <= 2) return "SOLEIL+NUAGES";
  if (c == 3) return "NUAGES";
  if (c == 45 || c == 48) return "BROUILLARD";
  if ((c >= 71 && c <= 77) || c == 85 || c == 86) return "NEIGE";
  if (c >= 95) return "ORAGE";
  if ((c >= 51 && c <= 67) || (c >= 80 && c <= 82)) return "PLUIE";
  return "NUAGES";
}

void pushInfos(uint8_t mask) {
  uint8_t inf = cfg.info & mask;
  if ((inf & INF_NEXT20) && w20Code >= 0) {
    curCol = C_CYAN; pushText("DANS 20 MIN"); pushBlank(2); pushIcon(wxIcon(w20Code)); pushText(wxWord(w20Code)); pushBlank(4);
  }
  if (inf & INF_DATE) { String d = dateString(); if (d.length()) { curCol = C_PINK; pushText(d); pushBlank(4); } }
  if ((inf & INF_WX) && !isnan(wxTemp)) {
    curCol = C_WHITE; pushIcon(wxIcon(wxCode));
    char tb[12]; snprintf(tb, sizeof(tb), "%d\x7f""C", (int)lroundf(wxTemp));
    pushText(String(tb)); pushBlank(4);
  }
  if ((inf & INF_HIER) && !isnan(tYmax)) { curCol = C_GREY; pushText("HIER " + degPair(tYmax, tYmin)); pushBlank(4); }
  if ((inf & INF_DEMAIN) && !isnan(tTmax)) { curCol = C_AMBER; pushText("DEMAIN "); pushIcon(wxIcon(tCode)); pushText(degPair(tTmax, tTmin)); pushBlank(4); }
  if ((inf & INF_LUNE) && timeReady()) { curCol = C_MOON; pushMoon(); pushText(String(moonPercent()) + "%"); pushBlank(4); }
  if (inf & INF_MAREE) {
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
  if (cfg.mode == 0 || cfg.mode == 2) pushInfos(INF_ALL);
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
// Mode 4 « heure en grand » : chiffres arrondis 3×7 sur toute la matrice, sans
// secondes. Toutes les N s, l'heure glisse vers le haut, les secondes arrivent en
// grand ~3,6 s, puis l'heure revient (maquette validée par Eric le 19 déc. 2026).
// ---------------------------------------------------------------------------
static const char BIGF[10][7][4] = {
  {".#.","#.#","#.#","#.#","#.#","#.#",".#."}, {".#.","##.",".#.",".#.",".#.",".#.","###"},
  {".#.","#.#","..#",".#.","#..","#..","###"}, {"##.","..#","..#",".#.","..#","..#","##."},
  {"#.#","#.#","#.#","###","..#","..#","..#"}, {"###","#..","##.","..#","..#","#.#",".#."},
  {".#.","#..","#..","##.","#.#","#.#",".#."}, {"###","..#","..#",".#.",".#.","#..","#.."},
  {".#.","#.#","#.#",".#.","#.#","#.#",".#."}, {".#.","#.#","#.#",".##","..#","..#",".#."}};

void bigDigit(int x0, int y0, int d, const uint8_t *c) {
  if (d < 0) return;
  for (int r = 0; r < 7; r++) {
    int y = y0 + r; if (y < 0 || y >= cfg.h) continue;
    for (int cx = 0; cx < 3; cx++) if (BIGF[d][r][cx] == '#') fbSet(x0 + cx, y, c[0], c[1], c[2]);
  }
}

uint32_t bigT0 = 0;   // début du cycle « heure → secondes »
void renderBig() {
  fbClear();
  time_t now = time(nullptr); struct tm *t = localtime(&now);
  int h = t->tm_hour;
  if (!cfg.h24) { h %= 12; if (!h) h = 12; }
  int off = 0;   // décalage vers le haut, en lignes (0 = heure, 7 = secondes)
  if (cfg.bigSec) {
    uint32_t n = cfg.bigSec * 1000UL, ph = (millis() - bigT0) % (n + 5000UL);
    if (ph >= n) {
      uint32_t k = ph - n;
      off = k < 700 ? (k * 7 + 350) / 700 : k < 4300 ? 7 : 7 - (int)(((k - 4300) * 7 + 350) / 700);
    }
  }
  int x0 = (cfg.w - 14) / 2; if (x0 < 0) x0 = 0;
  bigDigit(x0 + 0,  -off, (cfg.h24 || h >= 10) ? h / 10 : -1, cfg.bigH);
  bigDigit(x0 + 4,  -off, h % 10, cfg.bigH);
  bigDigit(x0 + 7,  -off, t->tm_min / 10, cfg.bigM);
  bigDigit(x0 + 11, -off, t->tm_min % 10, cfg.bigM);
  if (off) { bigDigit(x0 + 3, 7 - off, t->tm_sec / 10, cfg.bigS); bigDigit(x0 + 8, 7 - off, t->tm_sec % 10, cfg.bigS); }
  fbFlush();
}

// ---------------------------------------------------------------------------
// Mode 3 « écrans fixes » : l'heure, puis chaque info sur son propre écran,
// sans défilement quand elle tient dans 14 colonnes (chiffres 3×5 + icône).
// Une info trop longue (date, marée…) défile une fois.
// ---------------------------------------------------------------------------
static const uint8_t PAGE_ORDER[] = {0, INF_WX, INF_NEXT20, INF_DEMAIN, INF_HIER, INF_LUNE, INF_DATE, INF_MAREE, 0x80};
int      pagePos = 0;
bool     pageScroll = false;
uint32_t pageStart = 0;

// petits caractères 3×5 : chiffres, « - » et « ° » (2 colonnes)
int glyph3(char ch, uint8_t out[3]) {
  if (ch >= '0' && ch <= '9') { memcpy(out, DIG3[ch - '0'], 3); return 3; }
  if (ch == '-') { out[0] = out[1] = out[2] = 0x04; return 3; }
  if (ch == '\x7f') { out[0] = out[1] = 0x03; return 2; }
  return 0;
}
int width3(const char *t) { int w = 0; uint8_t g[3]; for (; *t; t++) { int n = glyph3(*t, g); if (n) w += (w ? 1 : 0) + n; } return w; }
void draw3(int x, int y, const char *t, const uint8_t *c) {
  uint8_t g[3]; bool first = true;
  for (; *t; t++) {
    int n = glyph3(*t, g); if (!n) continue;
    if (!first) x++;
    first = false;
    for (int cx = 0; cx < n; cx++, x++) for (int r = 0; r < 5; r++) if (g[cx] & (1 << r)) fbSet(x, y + r, c[0], c[1], c[2]);
  }
}
void drawIcon7(int x0, int yoff, const uint8_t *cols, const uint8_t *c) {
  for (int x = 0; x < 7; x++) for (int r = 0; r < 7; r++) if (cols[x] & (1 << r)) fbSet(x0 + x, yoff + r, c[0], c[1], c[2]);
}
// icône à gauche (7 colonnes) + nombre à droite. false si ça ne tient pas.
bool iconNumber(const uint8_t *icon, int value, bool deg, uint8_t colIdx, bool draw) {
  char t[8];
  snprintf(t, sizeof(t), deg ? "%d\x7f" : "%d", value);
  if (deg && width3(t) > 7) snprintf(t, sizeof(t), "%d", value);
  int w = width3(t);
  if (!icon || w > 7) return false;
  if (!draw) return true;
  fbClear();
  uint8_t c[3]; colorOf(colIdx, 0, c[0], c[1], c[2]);
  int yoff = (cfg.h - 7) / 2; if (yoff < 0) yoff = 0;
  int x0 = (cfg.w - 14) / 2; if (x0 < 0) x0 = 0;
  drawIcon7(x0, yoff, icon, c);
  draw3(x0 + 14 - w, yoff + 1, t, c);
  fbFlush();
  return true;
}
bool staticPage(uint8_t k, bool draw) {
  if (k == 0) { if (draw) renderClock(); return true; }
  if (k == INF_WX && !isnan(wxTemp) && wxIcon(wxCode))
    return iconNumber(wxIcon(wxCode)->col, (int)lroundf(wxTemp), true, C_WHITE, draw);
  if (k == INF_DEMAIN && !isnan(tTmax) && wxIcon(tCode))
    return iconNumber(wxIcon(tCode)->col, (int)lroundf(tTmax), true, C_AMBER, draw);
  if (k == INF_LUNE && timeReady() && moonPercent() < 100) {
    uint8_t mc[7]; moonCols(mc);
    return iconNumber(mc, moonPercent(), false, C_MOON, draw);
  }
  return false;
}
void buildPageMarquee(uint8_t k) {
  colBuf.clear(); colCol.clear(); curCol = C_USER;
  pushBlank(cfg.w);
  size_t base = colBuf.size();
  if (k == 0x80) {
    if (notice.length() && (int32_t)(noticeUntil - millis()) > 0) { pushText(notice); pushBlank(6); }
    for (auto &m : messages) { pushText(m); pushBlank(4); }
  } else pushInfos(k);
  marqueeHasContent = colBuf.size() > base;
  pushBlank(cfg.w);
  marqueeBuiltAt = millis();
}
// Passe à l'écran suivant (ou va directement à `force`)
void nextPage(int force = -1) {
  pageStart = millis(); scrollPos = 0; lastStep = 0;
  int n = sizeof(PAGE_ORDER);
  for (int tries = 0; tries <= n; tries++) {
    if (force >= 0) { pagePos = force; force = -1; } else pagePos = (pagePos + 1) % n;
    uint8_t k = PAGE_ORDER[pagePos];
    if (k && k != 0x80 && !(cfg.info & k)) continue;
    if (staticPage(k, false)) { pageScroll = false; return; }
    buildPageMarquee(k);
    if (marqueeHasContent) { pageScroll = true; return; }
  }
  pagePos = 0; pageScroll = false;
}
void pageLoop() {   // écran fixe en cours
  uint32_t dur = (uint32_t)cfg.pageSec * 1000UL * (PAGE_ORDER[pagePos] == 0 ? 2 : 1);   // l'heure reste deux fois plus longtemps
  if (millis() - pageStart > dur) { nextPage(); return; }
  if (millis() - lastStep >= 100) { lastStep = millis(); if (!staticPage(PAGE_ORDER[pagePos], true)) nextPage(); }
}

// ---------------------------------------------------------------------------
// Enchaînement des modes
// ---------------------------------------------------------------------------
bool scrollingNow() {
  if (cfg.mode == 0 || !timeReady()) return true;
  if (portalActive && WiFi.status() != WL_CONNECTED) return true;
  if (cfg.mode == 3) return pageScroll;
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

void startInfo() {
  if (cfg.mode == 3 && timeReady()) { nextPage(sizeof(PAGE_ORDER) - 1); return; }   // messages tout de suite
  infoActive = true; buildMarquee(); scrollPos = 0; lastStep = 0;
}
