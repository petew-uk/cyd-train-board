#pragma once
// Streaming parser for National Rail OpenLDBWS SOAP responses, plus small helpers.
// Pure logic (no display / network), so it can be tested on a PC.

#include <Arduino.h>
#include <string.h>

#define MAX_SVC 28          // 4 pages of 7

struct Service {
  String sched;     // scheduled time  (std / sta)
  String est;       // "On time", "Delayed", "Cancelled" or an expected time
  String plat;      // platform, may be empty
  String place;     // destination (departures) or origin (arrivals)
  String coaches;   // number of coaches, empty if not supplied
  String sid;       // serviceID, used to fetch calling points (single-platform view only)
  String calls;     // "A, B, C" calling points (single-platform view only)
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

inline String xmlEscape(String s) {
  s.replace("&", "&amp;");
  s.replace("<", "&lt;");
  s.replace(">", "&gt;");
  return s;
}

// Keep plain ASCII only, so character widths in the scrolling text are exact.
inline String asciiOnly(const String& s) {
  String o;
  o.reserve(s.length());
  for (unsigned i = 0; i < s.length(); i++) {
    unsigned char c = (unsigned char)s[i];
    o += (c >= 32 && c < 127) ? (char)c : '?';
  }
  return o;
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

// Calling points from a GetServiceDetails response, e.g. "Leyland, Chorley, Bolton".
// previous=false: the stops AFTER this station (departures); true: the stops BEFORE it (arrivals).
inline String callingPointsFromDetails(const String& xml, bool previous) {
  String tag = previous ? ":previousCallingPoints>" : ":subsequentCallingPoints>";
  int tl = tag.length();
  int sc = xml.indexOf(tag);
  if (sc < 0) return "";
  int se = xml.indexOf(tag, sc + tl);
  if (se < 0) se = xml.length();
  String list;
  int p = sc + tl;
  while (list.length() < 1200) {
    int o = xml.indexOf(":callingPoint>", p);
    if (o < 0 || o >= se) break;
    int c = xml.indexOf(":callingPoint>", o + 14);
    if (c < 0 || c > se) break;
    String n = asciiOnly(tagText(xml, "locationName", o, c));
    if (n.length()) {
      if (list.length()) list += ", ";
      list += n;
    }
    p = c + 14;
  }
  return list;
}

// Ticker: cum[i] is the x position of character i, cum[n] the total width.
// Finds the characters visible in the window [s, s+w) of the text (i1 < i0: nothing visible).
inline void tickerRange(const uint16_t* cum, int n, int s, int w, int& i0, int& i1) {
  i0 = 0;
  i1 = -1;
  if (n <= 0) return;
  int lo = s < 0 ? 0 : s;
  int hi = s + w;
  if (hi <= 0 || lo >= (int)cum[n]) return;
  int a = 0;
  while (a < n && (int)cum[a + 1] <= lo) a++;
  int b = a;
  while (b + 1 < n && (int)cum[b + 1] < hi) b++;
  i0 = a;
  i1 = b;
}

class BoardParser {
 public:
  Service out[MAX_SVC];
  int count = 0;
  String name;                 // station name from the response header
  bool sawResponse = false;    // saw a Get...BoardResponse element

  // arrivals:   use sta/eta/origin
  // maxKeep:    stop collecting after this many services
  // platFilter: keep only services on this platform ("" = all)
  // wantIds:    also keep each service's serviceID
  void begin(bool arrivals, int maxKeep, const String& platFilter, bool wantIds) {
    _arr = arrivals;
    _max = maxKeep > MAX_SVC ? MAX_SVC : maxKeep;
    _plat = platFilter;
    _plat.trim();
    _ids = wantIds;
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
  bool _ids = false;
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
    if (_ids) s.sid = tagText(buf, "serviceID", a, b);
    int d = buf.indexOf(_arr ? ":origin>" : ":destination>", a);
    if (d >= 0 && d < b) s.place = tagText(buf, "locationName", d, b);

    if (_plat.length() && !s.plat.equalsIgnoreCase(_plat)) return;
    out[count++] = s;
  }
};
