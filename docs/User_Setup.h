// User_Setup.h for the CYD (ESP32-2432S028, USB-C version)
// Copy this file over:  <Arduino>/libraries/TFT_eSPI/User_Setup.h
// (Linux default: ~/Arduino/libraries/TFT_eSPI/User_Setup.h)

#define USER_SETUP_ID 9001

// ---- Panel: choose ONE ----
#define ST7789_DRIVER        // most USB-C CYDs
//#define ILI9341_2_DRIVER   // use this instead if the screen is blank/garbled

#define TFT_WIDTH  240
#define TFT_HEIGHT 320

#define TFT_MISO 12
#define TFT_MOSI 13
#define TFT_SCLK 14
#define TFT_CS   15
#define TFT_DC    2
#define TFT_RST  -1

#define TFT_BL   21
#define TFT_BACKLIGHT_ON HIGH

#define LOAD_GLCD
#define LOAD_FONT2
#define LOAD_FONT4

#define SPI_FREQUENCY       40000000
#define SPI_READ_FREQUENCY  16000000
