// CYD (ESP32-2432S028) live train board - Version 2
//
//  * Web settings page (plain HTTP, home network): http://<board IP>/ or http://traintimes.local/
//  * Change station by CRS code (PRE, LOH, ...)
//  * Departures or arrivals; whole station or a single platform
//  * Whole station: single page, or dual page that swaps every 30 s
//    (page 2 shows operator and number of coaches)
//  * Data refresh selectable from 30 to 60 seconds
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
#include "webpage.h"

// Fails the build if TFT_eSPI is NOT using the supplied CYD User_Setup.h
#if !defined(USER_SETUP_ID) || (USER_SETUP_ID != 9001)
#error "TFT_eSPI is not using the CYD User_Setup.h - check Arduino/libraries/TFT_eSPI/User_Setup_Select.h"
#endif

#define CYD_BL_PIN 21                 // backlight pin on the ESP32-2432S028

// ---------------- Fixed settings ----------------
static const int      ROWS_WHOLE   = 8;        // services requested for a whole-station board
static const int      ROWS_PLAT    = 40;       // services scanned when filtering by platform
static const int      TIME_WINDOW  = 120;      // minutes ahead to look
static const uint32_t PAGE_MS      = 30000;    // dual page: flip every 30 s
static const char*    LDB_URL      = "https://lite.realtime.nationalrail.co.uk/OpenLDBWS/ldb9.asmx";
static const char*    TZ_UK        = "GMT0BST,M3.5.0/1,M10.5.0";
static const char*    MDNS_NAME    = "traintimes";

#if defined(ST7789_DRIVER)
static const bool DEFAULT_INVERT = true;       // ST7789 CYDs normally need inverting
#else
static const bool DEFAULT_INVERT = false;
#endif

// ---------------- Saved settings ----------------
struct Config {
  String  crs     = "PRE";
  uint8_t board   = 0;      // 0 departures, 1 arrivals
  uint8_t scope   = 0;      // 0 whole station, 1 single platform
  String  plat    = "";
  uint8_t layout  = 0;      // 0 single page, 1 dual page
  uint8_t refresh = 30;     // seconds, 30..60
  bool    flip    = false;  // rotate screen 180 degrees
  bool    invert  = DEFAULT_INVERT;
};

Config      cfg;
Preferences prefs;
WebServer   server(80);
TFT_eSPI    tft;
BoardParser parser;

// ---------------- Layout (320 x 240 landscape) ----------------
static const int HDR_H    = 28;
static const int COLHDR_Y = 28;
static const int ROW_Y0   = 44;
static const int ROW_H    = 22;      // compact rows (8 per screen)
static const int PL_ROW_H = 44;      // platform view rows (4 per screen)
static const int FOOT_Y   = 222;

static const int COL_TIME   = 2;
static const int COL_DEST   = 46;
static const int COL_PLAT   = 198;   // page 1 / single page
static const int COL_STAT   = 232;
static const int COL2_OP    = 176;   // page 2
static const int COL2_CARS  = 262;

static const uint16_t DEP_BG  = 0x0010;   // dark navy
static const uint16_t ARR_BG  = 0x0240;   // dark green
static const uint16_t GREY    = 0x7BEF;
static const uint16_t DIVIDER = 0x2104;
static const uint16_t AMBER   = 0xFD20;

// ---------------- State ----------------
Service  svc[MAX_SVC];
int      svcCount    = 0;
String   boardName   = "Preston";
bool     haveData    = false;
String   lastErr     = "";
String   updatedStr  = "";
String   footerMsg   = "Starting...";
uint16_t footerCol   = GREY;
bool     clockDirty  = true;
bool     pendingRefresh = false;
bool     mdnsStarted = false;
bool     lastNetFail = false;
int      failCount   = 0;
uint8_t  page        = 0;
uint32_t lastFetch   = 0;
uint32_t lastFlip    = 0;

// ---------------- Helpers ----------------
static bool dualActive() { return cfg.layout == 1 && cfg.scope == 0; }
static uint16_t headerBg() { return cfg.board ? ARR_BG : DEP_BG; }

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
  String t;
  if (cfg.scope == 1) t = "Platform " + cfg.plat + (cfg.board ? " arrivals" : " departures");
  else t = cfg.board ? "Arrivals" : "Departures";
  return t;
}

// ---------------- Drawing ----------------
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

static void drawColumnBar() {
  tft.fillRect(0, COLHDR_Y, 320, 16, TFT_BLACK);
  tft.setTextFont(2);
  tft.setTextDatum(TL_DATUM);
  if (cfg.scope == 1) {
    tft.setTextColor(AMBER, TFT_BLACK);
    tft.drawString(boardTitle(), 4, COLHDR_Y);
    return;
  }
  tft.setTextColor(GREY, TFT_BLACK);
  tft.drawString("Time", COL_TIME, COLHDR_Y);
  tft.drawString(cfg.board ? "Origin" : "Destination", COL_DEST, COLHDR_Y);
  if (dualActive() && page == 1) {
    tft.drawString("Operator", COL2_OP, COLHDR_Y);
    tft.drawString("Coaches", COL2_CARS, COLHDR_Y);
  } else {
    tft.drawString("Plat", COL_PLAT, COLHDR_Y);
    tft.drawString("Status", COL_STAT, COLHDR_Y);
  }
}

static void drawRowCompact(int i) {
  int y = ROW_Y0 + i * ROW_H;
  tft.fillRect(0, y, 320, ROW_H, TFT_BLACK);
  if (i >= svcCount) return;
  const Service& s = svc[i];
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

static void drawRowPage2(int i) {
  int y = ROW_Y0 + i * ROW_H;
  tft.fillRect(0, y, 320, ROW_H, TFT_BLACK);
  if (i >= svcCount) return;
  const Service& s = svc[i];
  int ty = y + 3;
  tft.setTextFont(2);
  tft.setTextDatum(TL_DATUM);

  tft.setTextColor(s.cancelled ? TFT_RED : TFT_WHITE, TFT_BLACK);
  tft.drawString(s.sched, COL_TIME, ty);

  tft.setTextColor(s.cancelled ? GREY : AMBER, TFT_BLACK);
  tft.drawString(fitText(s.place, COL2_OP - COL_DEST - 4, 2), COL_DEST, ty);

  tft.setTextColor(TFT_CYAN, TFT_BLACK);
  tft.drawString(fitText(s.op.length() ? s.op : String("-"), COL2_CARS - COL2_OP - 4, 2), COL2_OP, ty);

  tft.setTextColor(TFT_WHITE, TFT_BLACK);
  tft.drawString(s.coaches.length() ? s.coaches : String("-"), COL2_CARS, ty);

  tft.drawFastHLine(0, y + ROW_H - 1, 320, DIVIDER);
}

static void drawRowPlatform(int i) {
  int y = ROW_Y0 + i * PL_ROW_H;
  tft.fillRect(0, y, 320, PL_ROW_H, TFT_BLACK);
  if (i >= svcCount) return;
  const Service& s = svc[i];
  tft.setTextDatum(TL_DATUM);

  tft.setTextFont(4);
  tft.setTextColor(s.cancelled ? TFT_RED : TFT_WHITE, TFT_BLACK);
  tft.drawString(s.sched, 2, y + 1);
  tft.setTextColor(s.cancelled ? GREY : AMBER, TFT_BLACK);
  tft.drawString(fitText(s.place, 238, 4), 78, y + 1);

  tft.setTextFont(2);
  String line2 = s.op;
  if (s.coaches.length()) {
    if (line2.length()) line2 += "  ";
    line2 += s.coaches + (s.coaches == "1" ? " coach" : " coaches");
  }
  tft.setTextColor(TFT_CYAN, TFT_BLACK);
  tft.drawString(fitText(line2, 150, 2), 78, y + 27);

  uint16_t col;
  String st = statusText(s, col);
  tft.setTextColor(col, TFT_BLACK);
  tft.setTextDatum(TR_DATUM);
  tft.drawString(st, 318, y + 27);
  tft.setTextDatum(TL_DATUM);

  tft.drawFastHLine(0, y + PL_ROW_H - 1, 320, DIVIDER);
}

static void drawRows() {
  bool plat = (cfg.scope == 1);
  int rows = plat ? 4 : ROWS_WHOLE;
  for (int i = 0; i < rows; i++) {
    if (plat) drawRowPlatform(i);
    else if (dualActive() && page == 1) drawRowPage2(i);
    else drawRowCompact(i);
  }
  if (svcCount == 0) {
    String m;
    if (!haveData) m = "Loading...";
    else if (plat) m = "No services at platform " + cfg.plat + " in the next 2 hours";
    else m = String("No ") + (cfg.board ? "arrivals" : "departures") + " in the next 2 hours";
    tft.setTextFont(2);
    tft.setTextDatum(TL_DATUM);
    tft.setTextColor(GREY, TFT_BLACK);
    tft.drawString(fitText(m, 316, 2), 4, ROW_Y0 + 4);
  }
}

static void drawFooter() {
  tft.fillRect(0, FOOT_Y, 320, 240 - FOOT_Y, TFT_BLACK);
  tft.setTextFont(2);
  tft.setTextDatum(TL_DATUM);
  tft.setTextColor(footerCol, TFT_BLACK);
  tft.drawString(fitText(footerMsg, 168, 2), 2, FOOT_Y);

  String right = (WiFi.status() == WL_CONNECTED) ? WiFi.localIP().toString() : String("no WiFi");
  if (dualActive()) right += "  " + String(page + 1) + "/2";
  tft.setTextColor(GREY, TFT_BLACK);
  tft.setTextDatum(TR_DATUM);
  tft.drawString(right, 318, FOOT_Y);
  tft.setTextDatum(TL_DATUM);
}

static void drawScreen() {
  drawHeaderBar();
  drawColumnBar();
  drawRows();
  drawFooter();
}

static void setFooter(const String& msg, uint16_t col) {
  footerMsg = msg;
  footerCol = col;
  drawFooter();
}

// ---------------- Settings storage ----------------
static void loadConfig() {
  prefs.begin("trainboard", true);
  cfg.crs     = prefs.getString("crs", "PRE");
  cfg.board   = prefs.getUChar("board", 0);
  cfg.scope   = prefs.getUChar("scope", 0);
  cfg.plat    = prefs.getString("plat", "");
  cfg.layout  = prefs.getUChar("layout", 0);
  cfg.refresh = prefs.getUChar("refresh", 30);
  cfg.flip    = prefs.getBool("flip", false);
  cfg.invert  = prefs.getBool("invert", DEFAULT_INVERT);
  prefs.end();
  if (cfg.refresh < 30) cfg.refresh = 30;
  if (cfg.refresh > 60) cfg.refresh = 60;
  if (cfg.crs.length() != 3) cfg.crs = "PRE";
}

static void saveConfig() {
  prefs.begin("trainboard", false);
  prefs.putString("crs", cfg.crs);
  prefs.putUChar("board", cfg.board);
  prefs.putUChar("scope", cfg.scope);
  prefs.putString("plat", cfg.plat);
  prefs.putUChar("layout", cfg.layout);
  prefs.putUChar("refresh", cfg.refresh);
  prefs.putBool("flip", cfg.flip);
  prefs.putBool("invert", cfg.invert);
  prefs.end();
}

// ---------------- National Rail request ----------------
static String buildRequest(bool arrivals, int rows) {
  const char* op = arrivals ? "GetArrivalBoardRequest" : "GetDepartureBoardRequest";
  String s;
  s.reserve(900);
  s += F("<soap:Envelope xmlns:soap=\"http://www.w3.org/2003/05/soap-envelope\" "
         "xmlns:typ=\"http://thalesgroup.com/RTTI/2013-11-28/Token/types\" "
         "xmlns:ldb=\"http://thalesgroup.com/RTTI/2016-02-16/ldb/\">"
         "<soap:Header><typ:AccessToken><typ:TokenValue>");
  s += LDB_TOKEN;
  s += F("</typ:TokenValue></typ:AccessToken></soap:Header><soap:Body><ldb:");
  s += op;
  s += F("><ldb:numRows>");
  s += String(rows);
  s += F("</ldb:numRows><ldb:crs>");
  s += cfg.crs;
  s += F("</ldb:crs><ldb:timeOffset>0</ldb:timeOffset><ldb:timeWindow>");
  s += String(TIME_WINDOW);
  s += F("</ldb:timeWindow></ldb:");
  s += op;
  s += F("></soap:Body></soap:Envelope>");
  return s;
}

static bool fetchBoard(String& err) {
  lastNetFail = false;
  if (WiFi.status() != WL_CONNECTED) { err = "No WiFi"; lastNetFail = true; return false; }

  bool arr  = (cfg.board == 1);
  bool plat = (cfg.scope == 1);

  WiFiClientSecure client;
  client.setInsecure();                 // home use: certificate is not verified
  HTTPClient http;
  http.setConnectTimeout(8000);
  http.setTimeout(10000);
  http.useHTTP10(true);                 // plain body, no chunking
  if (!http.begin(client, LDB_URL)) { err = "HTTP begin failed"; lastNetFail = true; return false; }
  http.addHeader("Content-Type", "application/soap+xml; charset=utf-8");

  int code = http.POST(buildRequest(arr, plat ? ROWS_PLAT : ROWS_WHOLE));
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

  parser.begin(arr, plat ? 4 : ROWS_WHOLE, plat ? cfg.plat : String(""));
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

  svcCount = parser.count;
  for (int i = 0; i < MAX_SVC; i++) svc[i] = parser.out[i];
  if (parser.name.length()) boardName = parser.name;
  return true;
}

static void refresh() {
  setFooter("Updating...", TFT_ORANGE);
  String err;
  if (fetchBoard(err)) {
    failCount = 0;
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
    footerCol = GREY;
    Serial.printf("Board OK: %s, %d services\n", boardName.c_str(), svcCount);
    drawScreen();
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
  j.reserve(200);
  j += "{\"crs\":\"" + jsonEsc(cfg.crs) + "\"";
  j += String(",\"board\":\"") + (cfg.board ? "arr" : "dep") + "\"";
  j += String(",\"scope\":\"") + (cfg.scope ? "plat" : "all") + "\"";
  j += ",\"plat\":\"" + jsonEsc(cfg.plat) + "\"";
  j += String(",\"layout\":\"") + (cfg.layout ? "dual" : "single") + "\"";
  j += ",\"refresh\":" + String(cfg.refresh);
  j += String(",\"flip\":") + (cfg.flip ? "true" : "false");
  j += String(",\"invert\":") + (cfg.invert ? "true" : "false");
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

  bool newFlip   = server.hasArg("flip");
  bool newInvert = server.hasArg("invert");
  bool displayChanged = (newFlip != cfg.flip) || (newInvert != cfg.invert);

  cfg.crs     = crs;
  cfg.board   = (server.arg("board") == "arr") ? 1 : 0;
  cfg.scope   = scope;
  cfg.plat    = plat;
  cfg.layout  = (server.arg("layout") == "dual") ? 1 : 0;
  cfg.refresh = (uint8_t)r;
  cfg.flip    = newFlip;
  cfg.invert  = newInvert;
  saveConfig();

  if (displayChanged) {
    tft.invertDisplay(cfg.invert);
    tft.setRotation(cfg.flip ? 3 : 1);
    tft.fillScreen(TFT_BLACK);
  }
  haveData = false;
  svcCount = 0;
  boardName = cfg.crs;
  lastErr = "";
  page = 0;
  lastFlip = millis();
  footerMsg = "Loading...";
  footerCol = TFT_ORANGE;
  drawScreen();
  pendingRefresh = true;

  sendJson(200, "{\"ok\":true}");
}

static void handleStatus() {
  String j;
  j.reserve(1800);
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
    j += ",\"op\":\"" + jsonEsc(svc[i].op) + "\"";
    j += ",\"c\":\"" + jsonEsc(svc[i].coaches) + "\"}";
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
  Serial.begin(115200);
  delay(200);
  pinMode(CYD_BL_PIN, OUTPUT);
  digitalWrite(CYD_BL_PIN, HIGH);

  loadConfig();
  boardName = cfg.crs;

  tft.init();
  tft.invertDisplay(cfg.invert);
  tft.setRotation(cfg.flip ? 3 : 1);
  tft.fillScreen(TFT_BLACK);

  connectWifi();
  startMdns();
  configTzTime(TZ_UK, "pool.ntp.org", "time.google.com");

  server.on("/", HTTP_GET, handleRoot);
  server.on("/api/config", HTTP_GET, handleGetConfig);
  server.on("/api/config", HTTP_POST, handlePostConfig);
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
  lastFlip = millis();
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

  if (dualActive() && haveData && svcCount > 0 && millis() - lastFlip >= PAGE_MS) {
    lastFlip = millis();
    page ^= 1;
    drawColumnBar();
    drawRows();
    drawFooter();
  }

  drawClock();
  delay(10);
}
