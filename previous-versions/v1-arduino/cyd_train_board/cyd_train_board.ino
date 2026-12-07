// CYD (ESP32-2432S028) live train departure board
// Station: Preston (PRE), all platforms, refresh every 30 s
// Data: National Rail OpenLDBWS (SOAP), GetDepartureBoard

#include <Arduino.h>
#include <WiFi.h>
#include <WiFiClientSecure.h>
#include <HTTPClient.h>
#include <TFT_eSPI.h>
#include <time.h>
#include "secrets.h"

// Panel type: leave this defined for ST7789 panels (most USB-C CYDs).
// Comment it out if you use the ILI9341 driver in User_Setup.h.
#define CYD_INVERT

// ---------------- Configuration ----------------
static const char*   STATION_CRS   = "PRE";      // change to show another station
static const int     NUM_ROWS      = 8;          // rows that fit on the 320x240 screen
static const int     TIME_WINDOW   = 120;        // minutes ahead to look
static const uint32_t REFRESH_MS   = 30000;      // 30 seconds
static const char*   LDB_URL       = "https://lite.realtime.nationalrail.co.uk/OpenLDBWS/ldb9.asmx";
static const char*   TZ_UK         = "GMT0BST,M3.5.0/1,M10.5.0";
static const int     SCREEN_ROT    = 1;          // 1 or 3 = landscape (flip if upside down)

// ---------------- Layout ----------------
static const int HDR_H   = 28;
static const int COLHDR_Y = 28;
static const int ROW_Y0  = 44;
static const int ROW_H   = 22;
static const int FOOT_Y  = ROW_Y0 + NUM_ROWS * ROW_H + 2;   // 222
static const int COL_TIME = 2;
static const int COL_DEST = 46;
static const int COL_PLAT = 198;
static const int COL_STAT = 232;
static const int DEST_MAXW = COL_PLAT - COL_DEST - 4;

static const uint16_t HEADER_BG = 0x0010;   // dark navy
static const uint16_t GREY      = 0x7BEF;
static const uint16_t DIVIDER   = 0x2104;
static const uint16_t AMBER     = 0xFD20;

TFT_eSPI tft;

struct Service {
  String sched, etd, plat, dest, via;
  bool cancelled;
};

Service  svc[NUM_ROWS];
int      svcCount = 0;
String   boardName = "Preston";
bool     clockDirty = true;
int      failCount = 0;

// ---------------- Small helpers ----------------
static String decodeEntities(String s) {
  s.replace("&amp;", "&");
  s.replace("&apos;", "'");
  s.replace("&quot;", "\"");
  s.replace("&lt;", "<");
  s.replace("&gt;", ">");
  return s;
}

// Text of the first <prefix:name>text</prefix:name> found in s[from, to).
// Ignores the namespace prefix, which varies between responses.
static String tagText(const String& s, const char* name, int from, int to) {
  String needle = String(":") + name + ">";
  int idx = s.indexOf(needle, from);
  if (idx < 0 || idx >= to) return "";
  int start = idx + needle.length();
  int end = s.indexOf('<', start);
  if (end < 0 || end > to) return "";
  return decodeEntities(s.substring(start, end));
}

static String fitText(String s, int maxW, int font) {
  if (tft.textWidth(s, font) <= maxW) return s;
  while (s.length() > 1 && tft.textWidth(s + "..", font) > maxW) s.remove(s.length() - 1);
  return s + "..";
}

// ---------------- Drawing ----------------
static void drawHeader() {
  tft.fillRect(0, 0, 320, HDR_H, HEADER_BG);
  tft.setTextFont(4);
  tft.setTextDatum(TL_DATUM);
  tft.setTextColor(TFT_WHITE, HEADER_BG);
  tft.drawString(fitText(boardName, 180, 4), 4, 1);
  clockDirty = true;

  tft.fillRect(0, COLHDR_Y, 320, 16, TFT_BLACK);
  tft.setTextFont(2);
  tft.setTextColor(GREY, TFT_BLACK);
  tft.drawString("Time", COL_TIME, COLHDR_Y);
  tft.drawString("Destination", COL_DEST, COLHDR_Y);
  tft.drawString("Plat", COL_PLAT, COLHDR_Y);
  tft.drawString("Status", COL_STAT, COLHDR_Y);
}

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
  tft.setTextFont(4);
  tft.setTextDatum(TR_DATUM);
  tft.setTextColor(TFT_WHITE, HEADER_BG);
  tft.setTextPadding(124);
  tft.drawString(buf, 318, 1);
  tft.setTextPadding(0);
  tft.setTextDatum(TL_DATUM);
}

static void drawRow(int i) {
  int y = ROW_Y0 + i * ROW_H;
  tft.fillRect(0, y, 320, ROW_H, TFT_BLACK);
  if (i >= svcCount) return;
  const Service& s = svc[i];

  tft.setTextFont(2);
  tft.setTextDatum(TL_DATUM);
  int ty = y + 3;

  tft.setTextColor(TFT_WHITE, TFT_BLACK);
  tft.drawString(s.sched, COL_TIME, ty);

  tft.setTextColor(s.cancelled ? GREY : AMBER, TFT_BLACK);
  tft.drawString(fitText(s.dest, DEST_MAXW, 2), COL_DEST, ty);

  tft.setTextColor(TFT_CYAN, TFT_BLACK);
  tft.drawString(s.plat.length() ? s.plat : String("-"), COL_PLAT, ty);

  String status;
  uint16_t col;
  if (s.cancelled || s.etd == "Cancelled") { status = "Cancelled"; col = TFT_RED; }
  else if (s.etd == "On time")             { status = "On time";   col = TFT_GREEN; }
  else if (s.etd == "Delayed")             { status = "Delayed";   col = TFT_RED; }
  else if (s.etd.length())                 { status = "Exp " + s.etd; col = TFT_ORANGE; }
  else                                     { status = "";          col = GREY; }
  tft.setTextColor(col, TFT_BLACK);
  tft.drawString(status, COL_STAT, ty);

  tft.drawFastHLine(0, y + ROW_H - 1, 320, DIVIDER);
}

static void drawBoard() {
  for (int i = 0; i < NUM_ROWS; i++) drawRow(i);
  if (svcCount == 0) {
    tft.setTextFont(2);
    tft.setTextDatum(TL_DATUM);
    tft.setTextColor(GREY, TFT_BLACK);
    tft.drawString("No departures in the next 2 hours", COL_TIME, ROW_Y0 + 4);
  }
}

static void drawFooter(const String& msg, uint16_t colour) {
  tft.fillRect(0, FOOT_Y, 320, 240 - FOOT_Y, TFT_BLACK);
  tft.setTextFont(2);
  tft.setTextDatum(TL_DATUM);
  tft.setTextColor(colour, TFT_BLACK);
  tft.drawString(fitText(msg, 316, 2), 2, FOOT_Y);
}

// ---------------- Network / parsing ----------------
static String buildRequest() {
  String s;
  s.reserve(900);
  s += F("<soap:Envelope xmlns:soap=\"http://www.w3.org/2003/05/soap-envelope\" "
         "xmlns:typ=\"http://thalesgroup.com/RTTI/2013-11-28/Token/types\" "
         "xmlns:ldb=\"http://thalesgroup.com/RTTI/2016-02-16/ldb/\">"
         "<soap:Header><typ:AccessToken><typ:TokenValue>");
  s += LDB_TOKEN;
  s += F("</typ:TokenValue></typ:AccessToken></soap:Header><soap:Body>"
         "<ldb:GetDepartureBoardRequest><ldb:numRows>");
  s += String(NUM_ROWS);
  s += F("</ldb:numRows><ldb:crs>");
  s += STATION_CRS;
  s += F("</ldb:crs><ldb:timeOffset>0</ldb:timeOffset><ldb:timeWindow>");
  s += String(TIME_WINDOW);
  s += F("</ldb:timeWindow></ldb:GetDepartureBoardRequest></soap:Body></soap:Envelope>");
  return s;
}

static bool parseBoard(const String& xml, String& err) {
  int len = xml.length();
  if (xml.indexOf("Fault>") >= 0) {
    String f = tagText(xml, "Text", 0, len);
    if (!f.length()) f = tagText(xml, "faultstring", 0, len);
    err = f.length() ? f : String("API fault");
    return false;
  }
  if (xml.indexOf("GetDepartureBoardResponse") < 0) {
    err = "Unexpected response";
    return false;
  }

  String name = tagText(xml, "locationName", 0, len);
  if (name.length()) boardName = name;

  int count = 0;
  int pos = 0;
  while (count < NUM_ROWS) {
    int a = xml.indexOf(":service>", pos);       // opening tag
    if (a < 0) break;
    int b = xml.indexOf(":service>", a + 9);     // matching closing tag
    if (b < 0) break;

    Service& s = svc[count];
    s.sched = tagText(xml, "std", a, b);
    s.etd   = tagText(xml, "etd", a, b);
    s.plat  = tagText(xml, "platform", a, b);
    s.cancelled = (tagText(xml, "isCancelled", a, b) == "true");
    int d = xml.indexOf(":destination>", a);
    if (d >= 0 && d < b) {
      s.dest = tagText(xml, "locationName", d, b);
      s.via  = tagText(xml, "via", d, b);
    } else {
      s.dest = "";
      s.via = "";
    }
    count++;
    pos = b + 9;
  }
  svcCount = count;
  return true;
}

static bool fetchBoard(String& err) {
  if (WiFi.status() != WL_CONNECTED) { err = "No WiFi"; return false; }

  WiFiClientSecure client;
  client.setInsecure();                 // skips certificate check (see README notes)
  HTTPClient http;
  http.setConnectTimeout(8000);
  http.setTimeout(10000);
  http.useHTTP10(true);                 // avoids chunked encoding
  if (!http.begin(client, LDB_URL)) { err = "HTTP begin failed"; return false; }
  http.addHeader("Content-Type", "application/soap+xml; charset=utf-8");

  int code = http.POST(buildRequest());
  if (code <= 0) {
    err = http.errorToString(code);
    http.end();
    return false;
  }
  String body = http.getString();
  http.end();

  if (code != 200) {
    String f = tagText(body, "Text", 0, body.length());
    err = "HTTP " + String(code) + (f.length() ? ": " + f : String(""));
    return false;
  }
  return parseBoard(body, err);
}

// ---------------- WiFi / time ----------------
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
  } else {
    tft.setTextColor(TFT_RED, TFT_BLACK);
    tft.drawString("WiFi failed - will keep retrying", 4, 24);
  }
}

static void refresh() {
  drawFooter("Updating...", TFT_ORANGE);
  String err;
  if (fetchBoard(err)) {
    failCount = 0;
    drawHeader();
    drawBoard();
    struct tm ti;
    char buf[32] = "Updated";
    if (getLocalTime(&ti, 0)) strftime(buf, sizeof(buf), "Updated %H:%M:%S", &ti);
    drawFooter(buf, GREY);
  } else {
    failCount++;
    Serial.println("Fetch failed: " + err);
    drawFooter("Update failed: " + err, TFT_RED);   // keep showing last good board
    if (failCount == 5) WiFi.reconnect();
    if (failCount >= 20) ESP.restart();
  }
}

// ---------------- Arduino entry points ----------------
static uint32_t lastFetch = 0;

void setup() {
  Serial.begin(115200);
  tft.init();
#ifdef CYD_INVERT
  tft.invertDisplay(true);
#endif
  tft.setRotation(SCREEN_ROT);
  tft.fillScreen(TFT_BLACK);

  connectWifi();
  configTzTime(TZ_UK, "pool.ntp.org", "time.google.com");

  tft.fillScreen(TFT_BLACK);
  drawHeader();
  lastFetch = millis();
  refresh();
}

void loop() {
  if (millis() - lastFetch >= REFRESH_MS) {
    lastFetch = millis();
    refresh();
  }
  drawClock();
  delay(50);
}
