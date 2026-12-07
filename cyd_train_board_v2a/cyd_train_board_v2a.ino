// CYD (ESP32-2432S028) live train board - Version 2A
//
//  * Web settings page (plain HTTP, home network): http://<board IP>/ or http://traintimes.local/
//  * Station by CRS code (PRE, LOH, ...), departures or arrivals
//  * Whole station:  next 8 trains on one page, OR the next hour / 2 hours in pages of 7
//                    (each page held 30 s, countdown shown on the 8th line)
//  * Single platform: 1st, 2nd and 3rd train in turn, destination plus a scrolling list of every stop
//  * Brightness control, status LEDs off, optional green LED flash when data arrives
//  * Settings are saved on the board and survive power cuts
//
// Data: National Rail OpenLDBWS (SOAP). Put Wi-Fi details and token in secrets.h.

#include <Arduino.h>
#include <WiFi.h>
#include <WiFiClientSecure.h>
#include <HTTPClient.h>
#include <WebServer.h>
#include <ESPmDNS.h>
#include <Preferences.h>
#include <TFT_eSPI.h>
#include <time.h>
#include "secrets.h"
#include "parser.h"
#include "layout.h"
#include "webpage.h"

// Fails the build if TFT_eSPI is NOT using the supplied CYD User_Setup.h
#if !defined(USER_SETUP_ID) || (USER_SETUP_ID != 9001)
#error "TFT_eSPI is not using the CYD User_Setup.h - check Arduino/libraries/TFT_eSPI/User_Setup_Select.h"
#endif

// ---------------- Board pins (ESP32-2432S028) ----------------
#define CYD_BL_PIN 21                 // backlight
#define LED_R 4                       // RGB LED, active LOW
#define LED_G 16
#define LED_B 17

// Backlight PWM: the Arduino-ESP32 "ledc" API changed between core 2.x and 3.x
#if defined(ESP_ARDUINO_VERSION_MAJOR) && ESP_ARDUINO_VERSION_MAJOR >= 3
  #define BL_ATTACH()  ledcAttach(CYD_BL_PIN, 5000, 8)
  #define BL_WRITE(d)  ledcWrite(CYD_BL_PIN, (d))
#else
  #define BL_ATTACH()  do { ledcSetup(0, 5000, 8); ledcAttachPin(CYD_BL_PIN, 0); } while (0)
  #define BL_WRITE(d)  ledcWrite(0, (d))
#endif

// ---------------- Fixed settings ----------------
static const int      ROWS_PLAT_REQ = 40;      // services scanned when looking for a platform
static const int      PLAT_TRAINS   = 3;       // 1st, 2nd, 3rd train
static const uint32_t PAGE_MS       = 30000;   // each page of a paged board is held for 30 s
static const uint32_t LED_FLASH_MS  = 500;
static const uint32_t DETAILS_REFRESH = 10UL * 60UL * 1000UL;   // re-read a train's stops every 10 minutes
static const uint32_t DETAILS_RETRY   = 60UL * 1000UL;          // retry a failed read after 1 minute
static const uint32_t DETAILS_BLOCK   = 30UL * 60UL * 1000UL;   // service refused outright: leave it alone for 30 minutes
static const int      TICK_MAX      = 1300;    // longest calling-points text (characters)
static const char*    LDB_URL       = "https://lite.realtime.nationalrail.co.uk/OpenLDBWS/ldb9.asmx";
static const char*    TZ_UK         = "GMT0BST,M3.5.0/1,M10.5.0";
static const char*    MDNS_NAME     = "traintimes";
static const uint8_t  CFG_VERSION   = 2;       // bump to re-apply defaults on existing boards

// ---------------- Saved settings ----------------
struct Config {
  String  crs        = "PRE";
  uint8_t board      = 0;      // 0 departures, 1 arrivals
  uint8_t scope      = 0;      // 0 whole station, 1 single platform
  String  plat       = "";
  uint8_t ahead      = 0;      // whole station: 0 next 8, 1 next hour (paged), 2 next 2 hours (paged)
  uint8_t refresh    = 30;     // seconds, 30..60
  uint8_t brightness = 100;    // percent, 5..100
  bool    flip       = false;  // rotate screen 180 degrees
  bool    invert     = true;   // colour inversion - on by default
  bool    ledFlash   = false;  // flash the green LED when data arrives
};

Config      cfg;
Preferences prefs;
WebServer   server(80);
TFT_eSPI    tft;
TFT_eSprite spr = TFT_eSprite(&tft);   // off-screen strip for the scrolling "calling at" line
BoardParser parser;

// ---------------- Layout (320 x 240 landscape) ----------------
static const int HDR_H    = 28;
static const int COLHDR_Y = 28;
static const int ROW_Y0   = 44;
static const int ROW_H    = 22;
static const int FOOT_Y   = 222;

static const int COL_TIME = 2;
static const int COL_DEST = 46;
static const int COL_PLAT = 198;
static const int COL_STAT = 232;

static const int TICK_X = 2;         // scrolling strip (platform view)
static const int TICK_Y = 162;
static const int TICK_W = 316;
static const int TICK_H = 28;

static const uint16_t DEP_BG  = 0x0010;   // dark navy
static const uint16_t ARR_BG  = 0x0240;   // dark green
static const uint16_t GREY    = 0x7BEF;
static const uint16_t DIVIDER = 0x2104;
static const uint16_t AMBER   = 0xFD20;

// ---------------- State ----------------
Service  svc[MAX_SVC];
int      svcCount       = 0;
String   boardName      = "Preston";
bool     haveData       = false;
bool     hadCalls       = false;       // last fetch included calling points
String   lastErr        = "";
String   updatedStr     = "";
String   footerMsg      = "Starting...";
uint16_t footerCol      = GREY;
bool     clockDirty     = true;
bool     pendingRefresh = false;
bool     mdnsStarted    = false;
bool     lastNetFail    = false;
int      failCount      = 0;
uint32_t lastFetch      = 0;

bool     detailsBlocked   = false;     // the calling-points request was refused (not a network problem)
uint32_t detailsBlockedAt = 0;

// Calling points are read per train (GetServiceDetails) and kept for a few minutes.
struct DetailEntry {
  String   sid;
  String   calls;
  uint32_t at      = 0;      // when the stops were last read successfully
  uint32_t tried   = 0;      // when a read was last attempted
  bool     ok      = false;
  bool     everTried = false;
};
DetailEntry dcache[PLAT_TRAINS];

// paged whole-station board
int      page       = 0;
uint32_t pageStart  = 0;

// platform view
int       platIdx    = 0;
String    platId;                      // identity of the train on screen (to keep the ticker running across refreshes)
String    tickText;
int       tickW      = 0;
int       tickLen    = 0;
uint16_t  tickCum[TICK_MAX + 1];       // x position of each character of tickText
TickerPlan tickPlan  = {false, 0, 10000};
uint32_t  tickStart  = 0;
uint32_t  platStart  = 0;
uint32_t  lastFrame  = 0;
int       lastTickX  = -99999;
bool      sprOK      = false;

// LED
bool      ledOn      = false;
uint32_t  ledOffAt   = 0;

// ---------------- Helpers ----------------
static uint16_t headerBg() { return cfg.board ? ARR_BG : DEP_BG; }
static bool isPlatform() { return cfg.scope == 1; }
static bool isPaged() { return cfg.scope == 0 && cfg.ahead > 0 && svcCount > SCREEN_ROWS; }
static int  pageCount() { return pageCountFor(svcCount, cfg.scope == 0 && cfg.ahead > 0); }

static String fitText(String s, int maxW, int font) {
  if (tft.textWidth(s, font) <= maxW) return s;
  while (s.length() > 1 && tft.textWidth(s + "..", font) > maxW) s.remove(s.length() - 1);
  return s + "..";
}

static String jsonEsc(const String& s) {
  String o;
  o.reserve(s.length() + 4);
  for (size_t i = 0; i < s.length(); i++) {
    char c = s[i];
    if (c == '"' || c == '\\') { o += '\\'; o += c; }
    else if ((uint8_t)c < 0x20) o += ' ';
    else o += c;
  }
  return o;
}

static String statusText(const Service& s, uint16_t& col) {
  if (s.cancelled || s.est == "Cancelled") { col = TFT_RED;    return "Cancelled"; }
  if (s.est == "On time")                  { col = TFT_GREEN;  return "On time"; }
  if (s.est == "Delayed")                  { col = TFT_RED;    return "Delayed"; }
  if (s.est.length())                      { col = TFT_ORANGE; return "Exp " + s.est; }
  col = GREY;
  return "";
}

static String boardTitle() {
  if (cfg.scope == 1) return "Platform " + cfg.plat + (cfg.board ? " arrivals" : " departures");
  String t = cfg.board ? "Arrivals" : "Departures";
  if (cfg.ahead == 1) t += " (next hour)";
  if (cfg.ahead == 2) t += " (next 2 hours)";
  return t;
}

// ---------------- Backlight and LEDs ----------------
static void setBrightness(int pct) { BL_WRITE(brightnessDuty(pct)); }

static void ledsOff() {
  digitalWrite(LED_R, HIGH);
  digitalWrite(LED_G, HIGH);
  digitalWrite(LED_B, HIGH);
}

static void ledFlashGreen() {
  digitalWrite(LED_G, LOW);
  ledOn = true;
  ledOffAt = millis() + LED_FLASH_MS;
}

static void ledService() {
  if (ledOn && (int32_t)(millis() - ledOffAt) >= 0) {
    digitalWrite(LED_G, HIGH);
    ledOn = false;
  }
}

// ---------------- Drawing: common ----------------
static void drawClock() {
  static int lastSec = -1;
  struct tm ti;
  char buf[12];
  if (getLocalTime(&ti, 0)) {
    if (ti.tm_sec == lastSec && !clockDirty) return;
    lastSec = ti.tm_sec;
    strftime(buf, sizeof(buf), "%H:%M:%S", &ti);
  } else {
    if (!clockDirty) return;
    strcpy(buf, "--:--:--");
  }
  clockDirty = false;
  uint16_t bg = headerBg();
  tft.setTextFont(4);
  tft.setTextDatum(TR_DATUM);
  tft.setTextColor(TFT_WHITE, bg);
  tft.setTextPadding(124);
  tft.drawString(buf, 318, 1);
  tft.setTextPadding(0);
  tft.setTextDatum(TL_DATUM);
}

static void drawHeaderBar() {
  uint16_t bg = headerBg();
  tft.fillRect(0, 0, 320, HDR_H, bg);
  tft.setTextFont(4);
  tft.setTextDatum(TL_DATUM);
  tft.setTextColor(TFT_WHITE, bg);
  tft.drawString(fitText(boardName, 180, 4), 4, 1);
  clockDirty = true;
}

static void drawFooter() {
  tft.fillRect(0, FOOT_Y, 320, 240 - FOOT_Y, TFT_BLACK);
  tft.setTextFont(2);
  tft.setTextDatum(TL_DATUM);
  tft.setTextColor(footerCol, TFT_BLACK);
  tft.drawString(fitText(footerMsg, 168, 2), 2, FOOT_Y);

  String right = (WiFi.status() == WL_CONNECTED) ? WiFi.localIP().toString() : String("no WiFi");
  tft.setTextColor(GREY, TFT_BLACK);
  tft.setTextDatum(TR_DATUM);
  tft.drawString(right, 318, FOOT_Y);
  tft.setTextDatum(TL_DATUM);
}

static void setFooter(const String& msg, uint16_t col) {
  footerMsg = msg;
  footerCol = col;
  drawFooter();
}

// ---------------- Drawing: whole-station list ----------------
static void drawColumnBar() {
  tft.fillRect(0, COLHDR_Y, 320, 16, TFT_BLACK);
  tft.setTextFont(2);
  tft.setTextDatum(TL_DATUM);
  tft.setTextColor(GREY, TFT_BLACK);
  tft.drawString("Time", COL_TIME, COLHDR_Y);
  tft.drawString(cfg.board ? "Origin" : "Destination", COL_DEST, COLHDR_Y);
  tft.drawString("Plat", COL_PLAT, COLHDR_Y);
  tft.drawString("Status", COL_STAT, COLHDR_Y);
}

// Draw screen row i showing service k (blank if k is past the end).
static void drawRowCompact(int i, int k) {
  int y = ROW_Y0 + i * ROW_H;
  tft.fillRect(0, y, 320, ROW_H, TFT_BLACK);
  if (k < 0 || k >= svcCount) return;
  const Service& s = svc[k];
  int ty = y + 3;
  tft.setTextFont(2);
  tft.setTextDatum(TL_DATUM);

  tft.setTextColor(s.cancelled ? TFT_RED : TFT_WHITE, TFT_BLACK);
  tft.drawString(s.sched, COL_TIME, ty);

  tft.setTextColor(s.cancelled ? GREY : AMBER, TFT_BLACK);
  tft.drawString(fitText(s.place, COL_PLAT - COL_DEST - 4, 2), COL_DEST, ty);

  tft.setTextColor(TFT_CYAN, TFT_BLACK);
  tft.drawString(s.plat.length() ? s.plat : String("-"), COL_PLAT, ty);

  uint16_t col;
  String st = statusText(s, col);
  tft.setTextColor(col, TFT_BLACK);
  tft.drawString(st, COL_STAT, ty);

  tft.drawFastHLine(0, y + ROW_H - 1, 320, DIVIDER);
}

// "Page 1 of 3   next page in 24s" on the 8th line.
static void drawCountdownRow(bool force) {
  static int lastSecs = -1, lastPage = -1, lastPages = -1;
  if (!isPaged()) return;
  int secs = countdownSecs(millis(), pageStart, PAGE_MS);
  int pages = pageCount();
  if (!force && secs == lastSecs && page == lastPage && pages == lastPages) return;
  lastSecs = secs; lastPage = page; lastPages = pages;

  int y = ROW_Y0 + PAGE_ROWS * ROW_H;
  tft.fillRect(0, y, 320, ROW_H, TFT_BLACK);
  tft.setTextFont(2);
  tft.setTextDatum(TL_DATUM);
  tft.setTextColor(TFT_CYAN, TFT_BLACK);
  tft.drawString("Page " + String(page + 1) + " of " + String(pages) + "   next page in " + String(secs) + "s", COL_TIME, y + 3);
}

static void drawListRows() {
  bool paged = isPaged();
  for (int i = 0; i < SCREEN_ROWS; i++) {
    if (paged && i == PAGE_ROWS) { drawCountdownRow(true); continue; }
    int k = paged ? (page * PAGE_ROWS + i) : i;
    drawRowCompact(i, k);
  }
  if (svcCount == 0) {
    String m;
    if (!haveData) m = "Loading...";
    else m = String("No ") + (cfg.board ? "arrivals" : "departures") + " in the next " +
             (cfg.ahead == 1 ? "hour" : "2 hours");
    tft.setTextFont(2);
    tft.setTextDatum(TL_DATUM);
    tft.setTextColor(GREY, TFT_BLACK);
    tft.drawString(fitText(m, 316, 2), 4, ROW_Y0 + 4);
  }
}

// ---------------- Drawing: single platform ----------------
static String tickTextFor(const Service& s) {
  if (s.calls.length()) return s.calls;
  return String("Calling points not available");
}

// Everything on the platform screen except the scrolling strip.
static void drawPlatformTrain() {
  tft.fillRect(0, COLHDR_Y, 320, FOOT_Y - COLHDR_Y, TFT_BLACK);
  tft.setTextDatum(TL_DATUM);
  tft.setTextFont(2);

  if (svcCount == 0) {
    String m;
    if (!haveData) m = "Loading...";
    else m = "No services at platform " + cfg.plat + " in the next 2 hours";
    tft.setTextColor(AMBER, TFT_BLACK);
    tft.drawString(fitText(boardTitle(), 316, 2), 4, COLHDR_Y);
    tft.setTextColor(GREY, TFT_BLACK);
    tft.drawString(fitText(m, 316, 2), 4, ROW_Y0 + 4);
    return;
  }
  if (platIdx >= svcCount) platIdx = 0;
  const Service& s = svc[platIdx];

  // sub bar:  Platform 3 - 1st train                      Departures
  tft.setTextColor(AMBER, TFT_BLACK);
  tft.drawString("Platform " + cfg.plat + "  -  " + ordinalName(platIdx) + " train", 4, COLHDR_Y);
  tft.setTextColor(GREY, TFT_BLACK);
  tft.setTextDatum(TR_DATUM);
  tft.drawString(cfg.board ? "Arrivals" : "Departures", 318, COLHDR_Y);
  tft.setTextDatum(TL_DATUM);

  // big time
  tft.setTextFont(4);
  tft.setTextSize(2);
  tft.setTextColor(s.cancelled ? TFT_RED : TFT_WHITE, TFT_BLACK);
  tft.drawString(s.sched, 4, 50);
  tft.setTextSize(1);

  // status, with the number of coaches underneath when known
  uint16_t col;
  String st = statusText(s, col);
  tft.setTextColor(col, TFT_BLACK);
  tft.setTextDatum(TR_DATUM);
  tft.drawString(st, 316, 52);
  if (s.coaches.length()) {
    tft.setTextFont(2);
    tft.setTextColor(TFT_WHITE, TFT_BLACK);
    tft.drawString(s.coaches + (s.coaches == "1" ? " coach" : " coaches"), 316, 84);
  }
  tft.setTextDatum(TL_DATUM);

  // destination (or origin)
  tft.setTextFont(4);
  tft.setTextColor(s.cancelled ? GREY : AMBER, TFT_BLACK);
  tft.drawString(fitText(s.place, 312, 4), 4, 108);

  tft.setTextFont(2);
  tft.setTextColor(GREY, TFT_BLACK);
  tft.drawString(cfg.board ? "Previous stops:" : "Calling at:", 4, 142);

  // what comes next
  if (svcCount > 1) {
    const Service& n = svc[(platIdx + 1) % svcCount];
    tft.drawString(fitText("Then " + n.sched + "  " + n.place, 312, 2), 4, 202);
  }
}

static void startTicker() {
  if (svcCount == 0) return;
  if (platIdx >= svcCount) platIdx = 0;
  const Service& s = svc[platIdx];
  tickText = tickTextFor(s);
  if ((int)tickText.length() > TICK_MAX) { tickText.remove(TICK_MAX - 3); tickText += "..."; }
  tickLen = tickText.length();
  uint16_t x = 0;
  for (int i = 0; i < tickLen; i++) {          // width of every character, so only the visible part is drawn
    tickCum[i] = x;
    x += tft.textWidth(String(tickText[i]), 4);
  }
  tickCum[tickLen] = x;
  tickW = x;
  tickPlan = planTicker(tickW, TICK_W - 4);
  tickStart = platStart = millis();
  lastTickX = -99999;
  platId = s.sched + "|" + s.place;
}

// After a redraw or new data: keep the ticker running if it is still the same train and text.
static void syncTicker() {
  if (svcCount == 0) { platId = ""; return; }
  if (platIdx >= svcCount) platIdx = 0;
  const Service& s = svc[platIdx];
  if (platId != s.sched + "|" + s.place || tickText != tickTextFor(s)) startTicker();
  else lastTickX = -99999;               // same train: just repaint the strip
}

static void tickerFrame(uint32_t now) {
  if (svcCount == 0) return;
  int x = tickPlan.scroll ? TICK_W - (int)((now - tickStart) * tickPlan.speed / 1000.0f) : 2;
  if (x == lastTickX) return;
  lastTickX = x;
  if (sprOK) {
    // Draw only the characters that are on the strip - long lists stay smooth.
    int i0, i1;
    tickerRange(tickCum, tickLen, -x, TICK_W, i0, i1);
    spr.fillSprite(TFT_BLACK);
    if (i1 >= i0) {
      spr.setTextFont(4);
      spr.setTextDatum(TL_DATUM);
      spr.setTextColor(TFT_CYAN, TFT_BLACK);
      spr.drawString(tickText.substring(i0, i1 + 1), x + (int)tickCum[i0], 2);
    }
    spr.pushSprite(TICK_X, TICK_Y);
  } else {
    // no memory for the strip: show a still, shortened line instead
    tft.fillRect(TICK_X, TICK_Y, TICK_W, TICK_H, TFT_BLACK);
    tft.setTextFont(4);
    tft.setTextDatum(TL_DATUM);
    tft.setTextColor(TFT_CYAN, TFT_BLACK);
    tft.drawString(fitText(tickText, TICK_W - 4, 4), TICK_X, TICK_Y + 2);
  }
}

static void platformTick(uint32_t now) {
  if (svcCount == 0) return;
  if (now - platStart >= tickPlan.dwellMs) {
    if (svcCount > 1) {
      platIdx = (platIdx + 1) % svcCount;
      drawPlatformTrain();
      startTicker();
    } else {
      tickStart = platStart = now;       // only one train: keep scrolling
      lastTickX = -99999;
    }
  }
  if (now - lastFrame >= 30) {
    lastFrame = now;
    tickerFrame(now);
  }
}

// ---------------- Drawing: whole screen ----------------
static void drawScreen() {
  drawHeaderBar();
  if (isPlatform()) {
    drawPlatformTrain();
  } else {
    drawColumnBar();
    drawListRows();
  }
  drawFooter();
  if (isPlatform()) syncTicker();
}

// ---------------- Settings storage ----------------
static void loadConfig() {
  prefs.begin("trainboard", false);
  uint8_t ver = prefs.getUChar("ver", 0);
  cfg.crs        = prefs.getString("crs", "PRE");
  cfg.board      = prefs.getUChar("board", 0);
  cfg.scope      = prefs.getUChar("scope", 0);
  cfg.plat       = prefs.getString("plat", "");
  cfg.ahead      = prefs.getUChar("ahead", 0);
  cfg.refresh    = prefs.getUChar("refresh", 30);
  cfg.brightness = prefs.getUChar("bright", 100);
  cfg.flip       = prefs.getBool("flip", false);
  cfg.invert     = prefs.getBool("invert", true);
  cfg.ledFlash   = prefs.getBool("ledflash", false);
  if (ver < CFG_VERSION) {                 // first start of this version: invert colours becomes the default
    cfg.invert = true;
    prefs.putBool("invert", true);
    prefs.putUChar("ver", CFG_VERSION);
  }
  prefs.end();
  if (cfg.refresh < 30) cfg.refresh = 30;
  if (cfg.refresh > 60) cfg.refresh = 60;
  if (cfg.brightness < 5) cfg.brightness = 5;
  if (cfg.brightness > 100) cfg.brightness = 100;
  if (cfg.ahead > 2) cfg.ahead = 0;
  if (cfg.crs.length() != 3) cfg.crs = "PRE";
}

static void saveConfig() {
  prefs.begin("trainboard", false);
  prefs.putUChar("ver", CFG_VERSION);
  prefs.putString("crs", cfg.crs);
  prefs.putUChar("board", cfg.board);
  prefs.putUChar("scope", cfg.scope);
  prefs.putString("plat", cfg.plat);
  prefs.putUChar("ahead", cfg.ahead);
  prefs.putUChar("refresh", cfg.refresh);
  prefs.putUChar("bright", cfg.brightness);
  prefs.putBool("flip", cfg.flip);
  prefs.putBool("invert", cfg.invert);
  prefs.putBool("ledflash", cfg.ledFlash);
  prefs.end();
}

// ---------------- National Rail requests ----------------
static String buildEnvelope(const String& body) {
  String s;
  s.reserve(body.length() + 420);
  s += F("<soap:Envelope xmlns:soap=\"http://www.w3.org/2003/05/soap-envelope\" "
         "xmlns:typ=\"http://thalesgroup.com/RTTI/2013-11-28/Token/types\" "
         "xmlns:ldb=\"http://thalesgroup.com/RTTI/2016-02-16/ldb/\">"
         "<soap:Header><typ:AccessToken><typ:TokenValue>");
  s += LDB_TOKEN;
  s += F("</typ:TokenValue></typ:AccessToken></soap:Header><soap:Body>");
  s += body;
  s += F("</soap:Body></soap:Envelope>");
  return s;
}

static String buildBoardRequest(const char* op, int rows, int window) {
  String b;
  b += "<ldb:"; b += op; b += "><ldb:numRows>"; b += String(rows);
  b += "</ldb:numRows><ldb:crs>"; b += cfg.crs;
  b += "</ldb:crs><ldb:timeOffset>0</ldb:timeOffset><ldb:timeWindow>"; b += String(window);
  b += "</ldb:timeWindow></ldb:"; b += op; b += ">";
  return buildEnvelope(b);
}

static String buildDetailsRequest(const String& sid) {
  return buildEnvelope("<ldb:GetServiceDetailsRequest><ldb:serviceID>" + xmlEscape(sid) +
                       "</ldb:serviceID></ldb:GetServiceDetailsRequest>");
}

// One board request (departures or arrivals). Fills the parser.
static bool requestBoard(String& err) {
  lastNetFail = false;
  bool arr  = (cfg.board == 1);
  bool plat = (cfg.scope == 1);

  int rows, window, keep;
  if (plat)                { rows = ROWS_PLAT_REQ; window = 120; keep = PLAT_TRAINS; }
  else if (cfg.ahead == 0) { rows = SCREEN_ROWS;   window = 120; keep = SCREEN_ROWS; }
  else                     { rows = MAX_SVC;       window = (cfg.ahead == 1) ? 60 : 120; keep = MAX_SVC; }

  WiFiClientSecure client;
  client.setInsecure();                 // home use: certificate is not verified
  HTTPClient http;
  http.setConnectTimeout(8000);
  http.setTimeout(10000);
  http.useHTTP10(true);                 // plain body, no chunking
  if (!http.begin(client, LDB_URL)) { err = "HTTP begin failed"; lastNetFail = true; return false; }
  http.addHeader("Content-Type", "application/soap+xml; charset=utf-8");

  int code = http.POST(buildBoardRequest(arr ? "GetArrivalBoardRequest" : "GetDepartureBoardRequest", rows, window));
  if (code <= 0) {
    err = http.errorToString(code);
    lastNetFail = true;
    http.end();
    return false;
  }
  if (code != 200) {
    String body = http.getString();
    String f = tagText(body, "Text", 0, body.length());
    if (!f.length()) f = tagText(body, "faultstring", 0, body.length());
    err = "HTTP " + String(code) + (f.length() ? ": " + f : String(""));
    http.end();
    return false;
  }

  parser.begin(arr, keep, plat ? cfg.plat : String(""), plat);
  WiFiClient* stream = http.getStreamPtr();
  int total = http.getSize();           // -1 if unknown
  int got = 0;
  uint32_t lastData = millis();
  char chunk[512];
  while (!parser.full() && (total < 0 || got < total) && (http.connected() || stream->available())) {
    int n = stream->available();
    if (n > 0) {
      if (n > (int)sizeof(chunk)) n = sizeof(chunk);
      int r = stream->readBytes(chunk, n);
      if (r > 0) { parser.feed(chunk, r); got += r; lastData = millis(); }
    } else {
      if (millis() - lastData > 8000) break;
      delay(5);
    }
  }
  parser.finish();
  http.end();

  if (!parser.sawResponse) { err = "Unexpected response"; return false; }
  return true;
}

// Calling points for one train. Returns false on failure; netFail tells a network problem from a refusal.
static bool requestCalls(const String& sid, String& calls, bool& netFail) {
  netFail = false;
  WiFiClientSecure client;
  client.setInsecure();
  HTTPClient http;
  http.setConnectTimeout(8000);
  http.setTimeout(10000);
  http.useHTTP10(true);
  if (!http.begin(client, LDB_URL)) { netFail = true; return false; }
  http.addHeader("Content-Type", "application/soap+xml; charset=utf-8");
  int code = http.POST(buildDetailsRequest(sid));
  if (code <= 0) { netFail = true; http.end(); return false; }
  String body = http.getString();
  http.end();
  if (code != 200) {
    Serial.println("Calling points refused: HTTP " + String(code) + " " + tagText(body, "Text", 0, body.length()));
    return false;
  }
  if (body.indexOf("GetServiceDetailsResponse") < 0) return false;
  calls = callingPointsFromDetails(body, cfg.board == 1);
  return true;
}

// Fill svc[i].calls for the (up to 3) trains of the platform view, re-reading only when needed.
static void loadCalls() {
  bool blocked = detailsBlocked && (millis() - detailsBlockedAt) < DETAILS_BLOCK;
  DetailEntry next[PLAT_TRAINS];
  for (int i = 0; i < svcCount && i < PLAT_TRAINS; i++) {
    Service& s = svc[i];
    for (int j = 0; j < PLAT_TRAINS; j++) {            // same train as last time? keep what we know
      if (s.sid.length() && dcache[j].sid == s.sid) { next[i] = dcache[j]; break; }
    }
    next[i].sid = s.sid;
    uint32_t now = millis();
    bool need = s.sid.length() && !blocked &&
                (next[i].ok ? (now - next[i].at >= DETAILS_REFRESH)
                            : (!next[i].everTried || now - next[i].tried >= DETAILS_RETRY));
    if (need) {
      String calls;
      bool netFail = false;
      next[i].everTried = true;
      next[i].tried = millis();
      if (requestCalls(s.sid, calls, netFail)) {
        next[i].calls = calls;
        next[i].at = millis();
        next[i].ok = true;
        detailsBlocked = false;
      } else if (!netFail) {
        detailsBlocked = true;                          // refused: stop asking for a while
        detailsBlockedAt = millis();
        blocked = true;
      }
    }
    s.calls = next[i].calls;
  }
  for (int i = 0; i < PLAT_TRAINS; i++) dcache[i] = next[i];
  hadCalls = false;
  for (int i = 0; i < svcCount; i++) if (svc[i].calls.length()) hadCalls = true;
}

static bool fetchBoard(String& err) {
  lastNetFail = false;
  if (WiFi.status() != WL_CONNECTED) { err = "No WiFi"; lastNetFail = true; return false; }
  if (!requestBoard(err)) return false;

  svcCount = parser.count;
  for (int i = 0; i < svcCount; i++) svc[i] = parser.out[i];
  if (parser.name.length()) boardName = parser.name;

  if (cfg.scope == 1) loadCalls();
  else hadCalls = false;
  return true;
}

static void refresh() {
  setFooter("Updating...", TFT_ORANGE);
  String err;
  if (fetchBoard(err)) {
    failCount = 0;
    if (!haveData) { pageStart = millis(); page = 0; }     // first data: start the 30 s page timer now
    haveData = true;
    lastErr = "";
    struct tm ti;
    char buf[24] = "Updated";
    if (getLocalTime(&ti, 0)) {
      strftime(buf, sizeof(buf), "%H:%M:%S", &ti);
      updatedStr = buf;
      strftime(buf, sizeof(buf), "Updated %H:%M:%S", &ti);
    }
    footerMsg = buf;
    if (isPlatform() && svcCount > 0 && !hadCalls) footerMsg = String(buf) + " (no stops)";
    footerCol = GREY;
    Serial.printf("Board OK: %s, %d services%s\n", boardName.c_str(), svcCount, hadCalls ? " with calling points" : "");
    int pages = pageCount();
    if (page >= pages) page = 0;
    drawScreen();
    if (cfg.ledFlash) ledFlashGreen();
  } else {
    lastErr = err;
    if (lastNetFail) failCount++;
    Serial.println("Fetch failed: " + err);
    setFooter("Failed: " + err, TFT_RED);          // keep showing the last good board
    if (failCount == 5) WiFi.reconnect();
    if (failCount >= 20) ESP.restart();
  }
}

// ---------------- Web server ----------------
static void handleRoot() {
  server.send_P(200, "text/html", PAGE);
}

static void sendJson(int code, const String& j) {
  server.sendHeader("Cache-Control", "no-store");
  server.send(code, "application/json", j);
}

static void handleGetConfig() {
  String j;
  j.reserve(260);
  j += "{\"crs\":\"" + jsonEsc(cfg.crs) + "\"";
  j += String(",\"board\":\"") + (cfg.board ? "arr" : "dep") + "\"";
  j += String(",\"scope\":\"") + (cfg.scope ? "plat" : "all") + "\"";
  j += ",\"plat\":\"" + jsonEsc(cfg.plat) + "\"";
  j += ",\"ahead\":\"" + String(cfg.ahead) + "\"";
  j += ",\"refresh\":" + String(cfg.refresh);
  j += ",\"bright\":" + String(cfg.brightness);
  j += String(",\"flip\":") + (cfg.flip ? "true" : "false");
  j += String(",\"invert\":") + (cfg.invert ? "true" : "false");
  j += String(",\"ledflash\":") + (cfg.ledFlash ? "true" : "false");
  j += "}";
  sendJson(200, j);
}

static bool allAlnum(const String& s) {
  for (size_t i = 0; i < s.length(); i++) {
    char c = s[i];
    if (!((c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9'))) return false;
  }
  return true;
}

static void handlePostConfig() {
  String crs = server.arg("crs");
  crs.trim();
  crs.toUpperCase();
  if (crs.length() != 3) { sendJson(200, "{\"ok\":false,\"error\":\"Station code must be 3 letters, e.g. PRE\"}"); return; }
  for (int i = 0; i < 3; i++) {
    if (crs[i] < 'A' || crs[i] > 'Z') { sendJson(200, "{\"ok\":false,\"error\":\"Station code must be 3 letters, e.g. PRE\"}"); return; }
  }

  uint8_t scope = (server.arg("scope") == "plat") ? 1 : 0;
  String plat = cfg.plat;
  if (server.hasArg("plat")) {
    plat = server.arg("plat");
    plat.trim();
    plat.toUpperCase();
  }
  if (scope == 1 && (plat.length() < 1 || plat.length() > 4 || !allAlnum(plat))) {
    sendJson(200, "{\"ok\":false,\"error\":\"Enter a platform number, e.g. 3\"}");
    return;
  }

  int r = server.arg("refresh").toInt();
  if (r < 30) r = 30;
  if (r > 60) r = 60;
  int b = server.arg("bright").toInt();
  if (b < 5) b = 5;
  if (b > 100) b = 100;
  int ahead = server.arg("ahead").toInt();
  if (ahead < 0 || ahead > 2) ahead = 0;

  bool newFlip   = server.hasArg("flip");
  bool newInvert = server.hasArg("invert");
  bool displayChanged = (newFlip != cfg.flip) || (newInvert != cfg.invert);

  cfg.crs        = crs;
  cfg.board      = (server.arg("board") == "arr") ? 1 : 0;
  cfg.scope      = scope;
  cfg.plat       = plat;
  cfg.ahead      = (uint8_t)ahead;
  cfg.refresh    = (uint8_t)r;
  cfg.brightness = (uint8_t)b;
  cfg.flip       = newFlip;
  cfg.invert     = newInvert;
  cfg.ledFlash   = server.hasArg("ledflash");
  saveConfig();

  setBrightness(cfg.brightness);
  if (displayChanged) {
    tft.invertDisplay(cfg.invert);
    tft.setRotation(cfg.flip ? 3 : 1);
    tft.fillScreen(TFT_BLACK);
  }
  haveData = false;
  hadCalls = false;
  svcCount = 0;
  boardName = cfg.crs;
  lastErr = "";
  page = 0;
  pageStart = millis();
  platIdx = 0;
  platId = "";
  tickText = "";
  footerMsg = "Loading...";
  footerCol = TFT_ORANGE;
  drawScreen();
  pendingRefresh = true;

  sendJson(200, "{\"ok\":true}");
}

// Live brightness while dragging the slider (not saved until "Save").
static void handleBrightness() {
  int b = server.arg("b").toInt();
  if (b < 5) b = 5;
  if (b > 100) b = 100;
  setBrightness(b);
  sendJson(200, "{\"ok\":true}");
}

static void handleStatus() {
  String j;
  j.reserve(4600);
  j += "{\"station\":\"" + jsonEsc(boardName) + "\"";
  j += ",\"crs\":\"" + jsonEsc(cfg.crs) + "\"";
  j += ",\"title\":\"" + jsonEsc(boardTitle()) + "\"";
  j += String(",\"arr\":") + (cfg.board ? "true" : "false");
  j += ",\"updated\":\"" + jsonEsc(updatedStr) + "\"";
  j += ",\"error\":\"" + jsonEsc(lastErr) + "\"";
  j += ",\"refresh\":" + String(cfg.refresh);
  j += ",\"ip\":\"" + WiFi.localIP().toString() + "\"";
  j += ",\"rssi\":" + String(WiFi.RSSI());
  j += ",\"heap\":" + String((unsigned long)ESP.getFreeHeap());
  j += ",\"services\":[";
  for (int i = 0; i < svcCount; i++) {
    uint16_t col;
    String st = statusText(svc[i], col);
    if (i) j += ",";
    j += "{\"t\":\"" + jsonEsc(svc[i].sched) + "\"";
    j += ",\"p\":\"" + jsonEsc(svc[i].place) + "\"";
    j += ",\"pl\":\"" + jsonEsc(svc[i].plat) + "\"";
    j += ",\"s\":\"" + jsonEsc(st) + "\"";
    j += ",\"c\":\"" + jsonEsc(svc[i].coaches) + "\"";
    j += ",\"calls\":\"" + jsonEsc(svc[i].calls) + "\"}";
  }
  j += "]}";
  sendJson(200, j);
}

static void handleRefresh() {
  pendingRefresh = true;
  sendJson(200, "{\"ok\":true}");
}

static void handleNotFound() {
  server.send(404, "text/plain", "Not found");
}

// ---------------- WiFi ----------------
static void connectWifi() {
  WiFi.mode(WIFI_STA);
  WiFi.setAutoReconnect(true);
  WiFi.begin(WIFI_SSID, WIFI_PASS);
  tft.fillScreen(TFT_BLACK);
  tft.setTextFont(2);
  tft.setTextDatum(TL_DATUM);
  tft.setTextColor(TFT_WHITE, TFT_BLACK);
  tft.drawString("Connecting to WiFi...", 4, 4);
  uint32_t t0 = millis();
  while (WiFi.status() != WL_CONNECTED && millis() - t0 < 20000) delay(250);
  if (WiFi.status() == WL_CONNECTED) {
    tft.drawString("Connected: " + WiFi.localIP().toString(), 4, 24);
    tft.drawString(String("Settings: http://") + WiFi.localIP().toString() + "/", 4, 44);
    delay(1500);
  } else {
    tft.setTextColor(TFT_RED, TFT_BLACK);
    tft.drawString("WiFi failed - will keep retrying", 4, 24);
    delay(1500);
  }
}

static void startMdns() {
  if (mdnsStarted || WiFi.status() != WL_CONNECTED) return;
  if (MDNS.begin(MDNS_NAME)) {
    MDNS.addService("http", "tcp", 80);
    mdnsStarted = true;
  }
}

// ---------------- Arduino entry points ----------------
void setup() {
  // Status LEDs off straight away (active LOW).
  pinMode(LED_R, OUTPUT);
  pinMode(LED_G, OUTPUT);
  pinMode(LED_B, OUTPUT);
  ledsOff();

  Serial.begin(115200);
  delay(200);
  pinMode(CYD_BL_PIN, OUTPUT);
  digitalWrite(CYD_BL_PIN, HIGH);

  loadConfig();
  boardName = cfg.crs;

  tft.init();
  BL_ATTACH();                          // take over the backlight pin for PWM dimming
  setBrightness(cfg.brightness);
  tft.invertDisplay(cfg.invert);
  tft.setRotation(cfg.flip ? 3 : 1);
  tft.fillScreen(TFT_BLACK);

  // Strip for the scrolling calling points - allocated early while memory is not fragmented.
  spr.setColorDepth(16);
  sprOK = (spr.createSprite(TICK_W, TICK_H) != nullptr);
  Serial.println(sprOK ? "Ticker strip OK" : "Ticker strip: not enough memory, using still text");

  connectWifi();
  startMdns();
  configTzTime(TZ_UK, "pool.ntp.org", "time.google.com");

  server.on("/", HTTP_GET, handleRoot);
  server.on("/api/config", HTTP_GET, handleGetConfig);
  server.on("/api/config", HTTP_POST, handlePostConfig);
  server.on("/api/brightness", HTTP_POST, handleBrightness);
  server.on("/api/status", HTTP_GET, handleStatus);
  server.on("/api/refresh", HTTP_POST, handleRefresh);
  server.onNotFound(handleNotFound);
  server.begin();
  Serial.println("Web server on http://" + WiFi.localIP().toString() + "/");

  tft.fillScreen(TFT_BLACK);
  footerMsg = "Loading...";
  footerCol = TFT_ORANGE;
  drawScreen();
  lastFetch = millis();
  pageStart = millis();
  pendingRefresh = true;
}

void loop() {
  server.handleClient();
  uint32_t now = millis();

  if (pendingRefresh || now - lastFetch >= (uint32_t)cfg.refresh * 1000UL) {
    pendingRefresh = false;
    startMdns();
    refresh();
    lastFetch = millis();
  }

  if (haveData) {
    if (isPlatform()) {
      platformTick(millis());
    } else if (isPaged()) {
      if (millis() - pageStart >= PAGE_MS) {
        page = (page + 1) % pageCount();
        pageStart = millis();
        drawListRows();
      } else {
        drawCountdownRow(false);
      }
    }
  }

  drawClock();
  ledService();
  delay(5);
}
