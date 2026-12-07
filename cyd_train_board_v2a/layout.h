#pragma once
// Small pure helpers (paging, countdown, brightness, ticker timing) kept separate so they can be tested on a PC.

#include <Arduino.h>

static const int SCREEN_ROWS = 8;     // rows on the 320x240 screen
static const int PAGE_ROWS   = 7;     // services per page when paging (8th row = countdown)

// Number of pages for a whole-station board.
inline int pageCountFor(int count, bool paged) {
  if (!paged || count <= SCREEN_ROWS) return 1;
  return (count + PAGE_ROWS - 1) / PAGE_ROWS;
}

// Whole seconds left until the page changes (rounded up, never negative).
inline int countdownSecs(uint32_t now, uint32_t start, uint32_t holdMs) {
  uint32_t elapsed = now - start;
  if (elapsed >= holdMs) return 0;
  return (int)((holdMs - elapsed + 999) / 1000);
}

// Backlight PWM duty (8 bit) for a 5..100 % setting. Squared so the steps look even to the eye.
inline uint8_t brightnessDuty(int pct) {
  if (pct < 5) pct = 5;
  if (pct > 100) pct = 100;
  uint32_t duty = (uint32_t)pct * pct * 255UL / 10000UL;
  if (duty < 3) duty = 3;
  return (uint8_t)duty;
}

inline const char* ordinalName(int i) {
  static const char* n[] = {"1st", "2nd", "3rd", "4th"};
  return (i >= 0 && i < 4) ? n[i] : "";
}

// How the "calling at" ticker behaves for a text of textW pixels in a window of viewW pixels.
struct TickerPlan {
  bool     scroll;     // false: the text fits, show it still
  float    speed;      // pixels per second
  uint32_t dwellMs;    // how long this train stays on screen
};

inline TickerPlan planTicker(int textW, int viewW) {
  TickerPlan p;
  if (textW <= viewW) {
    p.scroll = false;
    p.speed = 0;
    p.dwellMs = 10000;
    return p;
  }
  float dist = (float)(textW + viewW);       // text enters at the right edge, leaves at the left
  float speed = dist / 60.0f;                // one pass never takes more than ~60 s
  if (speed < 80.0f) speed = 80.0f;          // comfortable reading speed for the big text
  uint32_t dwell = (uint32_t)(dist / speed * 1000.0f) + 1000;   // one full pass plus a second
  if (dwell < 10000) dwell = 10000;
  p.scroll = true;
  p.speed = speed;
  p.dwellMs = dwell;
  return p;
}
