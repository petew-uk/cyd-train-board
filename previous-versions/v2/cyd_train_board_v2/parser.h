#pragma once
// Streaming parser for National Rail OpenLDBWS SOAP board responses.
// Pure logic (no display / network), so it can be tested on a PC.

#include <Arduino.h>

#define MAX_SVC 8

struct Service {
  String sched;     // scheduled time  (std / sta)
  String est;       // "On time", "Delayed", "Cancelled" or an expected time
  String plat;      // platform, may be empty
  String place;     // destination (departures) or origin (arrivals)
  String op;        // short operator name, e.g. "Avanti"
  String coaches;   // number of coaches, may be empty if not supplied
  bool cancelled = false;
};

inline String decodeEntities(String s) {
  s.replace("&amp;", "&");
  s.replace("&apos;", "'");
  s.replace("&quot;", "\"");
  s.replace("&lt;", "<");
  s.replace("&gt;", ">");
  return s;
}

// Text of the first <prefix:name ...>text</prefix:name> in s[from, to).
// Ignores the namespace prefix (it varies) and tolerates attributes.
inline String tagText(const String& s, const char* name, int from, int to) {
  String needle = String(":") + name;
  int nl = needle.length();
  int idx = from;
  while (true) {
    idx = s.indexOf(needle, idx);
    if (idx < 0 || idx >= to) return "";
    char c = s.charAt(idx + nl);
    if (c == '>' || c == ' ') break;
    idx += nl;
  }
  int gt = s.indexOf('>', idx + nl);
  if (gt < 0 || gt >= to) return "";
  if (s.charAt(gt - 1) == '/') return "";          // empty element
  int start = gt + 1;
  int end = s.indexOf('<', start);
  if (end < 0 || end > to) return "";
  return decodeEntities(s.substring(start, end));
}

// Short operator names for the display (by National Rail operator code).
inline String shortOperator(const String& code, const String& name) {
  struct Map { const char* code; const char* shortName; };
  static const Map map[] = {
    {"NT", "Northern"},   {"VT", "Avanti"},      {"TP", "TPE"},
    {"LD", "Lumo"},       {"GR", "LNER"},        {"XC", "CrossCountry"},
    {"SR", "ScotRail"},   {"LM", "West Mids"},   {"GW", "GWR"},
    {"SW", "SWR"},        {"SE", "Southeastern"},{"EM", "EMR"},
    {"CC", "c2c"},        {"HT", "Hull Trains"}, {"GC", "Grand Central"},
    {"ME", "Merseyrail"}, {"AW", "TfW"},         {"TL", "Thameslink"},
    {"GN", "Gt Northern"},{"SN", "Southern"},    {"LE", "Gt Anglia"},
    {"LO", "Overground"}, {"XR", "Elizabeth"},   {"CH", "Chiltern"},
    {"GX", "Gatwick Exp"},{"HX", "Heathrow Exp"},{"IL", "Island Line"},
    {"TW", "Tyne & Wear"},{"LT", "Tube"},        {"ES", "Eurostar"},
  };
  for (size_t i = 0; i < sizeof(map) / sizeof(map[0]); i++) {
    if (code == map[i].code) return String(map[i].shortName);
  }
  String n = name;
  n.replace(" Railway", "");
  n.replace(" Trains", "");
  n.replace(" Rail", "");
  return n;
}

class BoardParser {
 public:
  Service out[MAX_SVC];
  int count = 0;
  String name;                 // station name from the response header
  bool sawResponse = false;    // saw a Get...BoardResponse element

  void begin(bool arrivals, int maxKeep, const String& platFilter) {
    _arr = arrivals;
    _max = maxKeep > MAX_SVC ? MAX_SVC : maxKeep;
    _plat = platFilter;
    _plat.trim();
    count = 0;
    name = "";
    sawResponse = false;
    _gotName = false;
    buf = "";
    buf.reserve(3072);
    for (int i = 0; i < MAX_SVC; i++) out[i] = Service();
  }

  bool full() const { return count >= _max; }

  void feed(const char* data, size_t n) {
    buf.concat(data, (unsigned int)n);
    drain();
  }

  void finish() { drain(); }

 private:
  String buf;
  bool _arr = false;
  bool _gotName = false;
  int _max = MAX_SVC;
  String _plat;

  void drain() {
    if (!sawResponse && buf.indexOf("BoardResponse") >= 0) sawResponse = true;

    if (!_gotName) {
      int a0 = buf.indexOf(":service>");
      int lim = (a0 >= 0) ? a0 : (int)buf.length();
      String n = tagText(buf, "locationName", 0, lim);
      if (n.length()) { name = n; _gotName = true; }
    }

    while (true) {
      int a = buf.indexOf(":service>");
      if (a < 0) break;
      int b = buf.indexOf(":service>", a + 9);
      if (b < 0) break;                         // service not complete yet
      if (!full()) parseOne(a, b);
      buf.remove(0, b + 9);
    }

    // Nothing useful left to hold on to: keep the buffer small.
    if (_gotName && buf.length() > 4096 && buf.indexOf(":service>") < 0) {
      buf.remove(0, buf.length() - 32);
    }
  }

  void parseOne(int a, int b) {
    Service s;
    s.sched = tagText(buf, _arr ? "sta" : "std", a, b);
    s.est   = tagText(buf, _arr ? "eta" : "etd", a, b);
    s.plat  = tagText(buf, "platform", a, b);
    s.cancelled = (tagText(buf, "isCancelled", a, b) == "true");
    s.coaches = tagText(buf, "length", a, b);
    s.op = shortOperator(tagText(buf, "operatorCode", a, b),
                         tagText(buf, "operator", a, b));
    int d = buf.indexOf(_arr ? ":origin>" : ":destination>", a);
    if (d >= 0 && d < b) s.place = tagText(buf, "locationName", d, b);

    if (_plat.length() && !s.plat.equalsIgnoreCase(_plat)) return;
    out[count++] = s;
  }
};
