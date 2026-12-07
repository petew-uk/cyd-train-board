# CYD Train Departure Board

A live UK train departure/arrival board for the **"Cheap Yellow Display" (CYD) ESP32-2432S028** (320×240 TFT, USB-C version). It shows live National Rail data for any station, is configured from a web page on your home network, and is built with the Arduino IDE.

> ⚠️ **API notice:** this project uses the National Rail **OpenLDBWS** SOAP service, which National Rail is moving away from in favour of the Rail Data Marketplace. See [docs/API-NOTES.md](docs/API-NOTES.md) for the status and how to adapt it (including via Huxley 2).

## Features (latest: V2A)

- Any station by 3-letter CRS code (PRE, LOH, GDH …), **departures or arrivals**
- **Whole station** view: next 8 trains on one page, or the **next hour / next 2 hours** in pages of 7, each page held 30 s with a countdown on the bottom line
- **Single platform** view: 1st, 2nd and 3rd train in turn, with destination and a **scrolling list of every calling point**
- **Web settings page** (plain HTTP, home network only) at the board's IP or `http://traintimes.local/`
- Refresh interval 30–60 s, brightness control (5–100 %), invert colours (on by default), rotate 180°
- Status LEDs off; optional 0.5 s green LED flash when new data arrives
- Settings saved on the board and survive power cuts; UK time via NTP (GMT/BST)

## Hardware

- ESP32-2432S028 "CYD", USB-C version (ST7789 panel; some boards use ILI9341 – see setup)
- USB-C cable/power
- A free National Rail OpenLDBWS token (see API notes)

## Software setup (Arduino IDE)

1. Install the **ESP32** board package (Boards Manager) and select *ESP32 Dev Module*.
2. Install the **TFT_eSPI** library (Bodmer, 2.5.43 or newer).
3. Copy [`docs/User_Setup.h`](docs/User_Setup.h) over `Arduino/libraries/TFT_eSPI/User_Setup.h`.
4. **Important pitfall:** open `Arduino/libraries/TFT_eSPI/User_Setup_Select.h` and make sure the *only* active include is `#include <User_Setup.h>`. Comment out every other `#include <User_Setups/...>` line (a stray `Setup1_ILI9341.h` include gives a blank screen). The sketch stops the build with an `#error` if the CYD setup isn't being used.
5. If the screen is blank or garbled, in `User_Setup.h` swap `ST7789_DRIVER` for `ILI9341_2_DRIVER`.
6. Open `cyd_train_board_v2a/`, copy `secrets.h.example` to **`secrets.h`** and fill in your Wi-Fi name, password and National Rail token. `secrets.h` is git-ignored – never commit it.
7. Upload. The board's IP address is shown on screen; browse to it (or `http://traintimes.local/`) to choose station, view and brightness.

## Repository layout

| Folder | Contents |
|---|---|
| `cyd_train_board_v2a/` | Latest version (V2A) |
| `previous-versions/v2/` | V2: web server, station/platform/arrivals, 30–60 s refresh |
| `previous-versions/v1-arduino/` | V1: simple Arduino board for Preston |
| `previous-versions/v1-platformio/` | V1 as a PlatformIO project |
| `docs/` | `User_Setup.h` for TFT_eSPI, API notes |

## Version history

- **V1** – single-station departures for Preston, 30 s refresh.
- **V2** – web settings, any station, whole station or platform, arrivals, dual-page mode, 30–60 s refresh.
- **V2A** – brightness, platform view with calling points, longer look-ahead with paging and countdown, LEDs off/flash, invert default.

## Credits and licences

- Code: MIT (see `LICENSE`).
- Display driver: [TFT_eSPI](https://github.com/Bodmer/TFT_eSPI) by Bodmer.
- Train data: contains information from National Rail Enquiries / Rail Delivery Group; you must register for your own token and follow their terms of use. This project is unofficial and not affiliated with National Rail.
- Train times are provided as-is — don't rely on this display for anything safety-critical.
