/*
 * =============================================================================
 * Agent Vortex Handheld (Vortex One) — Centralized Board GPIO Pin Map
 *
 * Single source of truth for all ESP32-S3-N16R8 GPIO assignments.
 * Do NOT duplicate GPIO definitions elsewhere in the firmware.
 * Full electrical details & verification status -> docs/HARDWARE.md
 * =============================================================================
 */

#pragma once

/* ── TFT Display (ILI9341 / MIPI-DCS, SPI2_HOST = 1) — Connected & Verified ─ */
#define VORTEX_LCD_SPI_HOST_ID   1    /* SPI2_HOST */
#define VORTEX_LCD_PIN_CS        9
#define VORTEX_LCD_PIN_DC        10
#define VORTEX_LCD_PIN_MOSI      11
#define VORTEX_LCD_PIN_SCK       12
#define VORTEX_LCD_PIN_MISO      13
#define VORTEX_LCD_PIN_RST       15

#define VORTEX_LCD_H_RES         240
#define VORTEX_LCD_V_RES         320
#define VORTEX_LCD_SPI_HZ        (20 * 1000 * 1000)

/* ── Touchscreen (XPT2046, SPI3_HOST = 2) — Wired (U1 unpopulated on unit) */
#define VORTEX_TOUCH_SPI_HOST_ID 2    /* SPI3_HOST */
#define VORTEX_TOUCH_PIN_CS      4
#define VORTEX_TOUCH_PIN_SCK     17
#define VORTEX_TOUCH_PIN_MOSI    18   /* T_DIN */
#define VORTEX_TOUCH_PIN_MISO    21   /* T_DO  */
#define VORTEX_TOUCH_PIN_IRQ     (-1) /* T_IRQ not wired — polling via LVGL port */

/* ── Physical Push Buttons (Planned M5) — Active-low, internal pull-up ────── */
/*
 * Momentary NO buttons connected between GPIO and GND.
 * BOARD-REVISION NOTE on VORTEX_BTN_ACTION_PIN (GPIO 38):
 *   GPIO 38 is exposed and silicon-safe, and free on generic N16R8 boards that
 *   assign the onboard RGB LED to GPIO 48. However, official Espressif
 *   ESP32-S3-DevKitC-1 v1.1 routes the onboard WS2812 RGB LED to GPIO 38.
 *   Verify the board's silkscreen / RGB solder jumper before wiring BTN_ACTION;
 *   spare alternatives with zero RGB ambiguity are GPIO 14, GPIO 16, or GPIO 47.
 */
#define VORTEX_BTN_TALK_PIN      1
#define VORTEX_BTN_CANCEL_PIN    2
#define VORTEX_BTN_ACTION_PIN    38

/* ── INMP441 I2S Microphone (Planned M6, I2S0 RX, 16 kHz, Left Channel) ───── */
#define VORTEX_I2S_PORT          0
#define VORTEX_I2S_PIN_BCLK      5    /* SCK / BCLK (shared clock domain) */
#define VORTEX_I2S_PIN_WS        6    /* WS  / LRCLK (shared clock domain) */
#define VORTEX_I2S_MIC_PIN_SD    7    /* INMP441 SD -> ESP32-S3 DIN (I2S RX) */

/* ── Future MAX98357A Speaker Amplifier (Reserved M9, I2S0 TX) ────────────── */
/* Shares VORTEX_I2S_PIN_BCLK (GPIO 5) and VORTEX_I2S_PIN_WS (GPIO 6) */
#define VORTEX_I2S_SPK_PIN_DOUT  8    /* ESP32-S3 DOUT -> MAX98357A DIN (I2S TX) */

/* ── Reserved / Unavailable GPIOs (Reference) ─────────────────────────────── */
/*
 *   GPIO 0, 3, 45, 46 : Chip strapping pins (boot / flash voltage / ROM log)
 *   GPIO 19, 20       : Native USB D- / D+ (USB-OTG / USB-Serial-JTAG)
 *   GPIO 26 - 32      : SPI Flash interface
 *   GPIO 33 - 37      : Octal Flash / OPI PSRAM interface (N16R8)
 *   GPIO 39 - 42      : JTAG debugging (MTMS/MTDI/MTCK/MTDO)
 *   GPIO 43, 44       : UART0 TX/RX (primary serial console / CH343 bridge)
 *   GPIO 48           : Preserved for onboard WS2812 RGB LED (typical N16R8)
 *   GPIO 14, 16, 47   : Unallocated spare GPIOs exposed on headers
 */

