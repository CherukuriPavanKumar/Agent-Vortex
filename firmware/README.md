# Agent Vortex Handheld (Vortex One) — Firmware

This directory contains the native ESP-IDF **ESP32-S3 firmware** for **Vortex One** (Agent Vortex Handheld) — a voice-and-touch physical AI-operator console connecting to the existing [Agent Vortex backend](../README.md) over Wi-Fi.

> **This directory is independent of the web UI and backend.**  
> Do not modify `frontend/` or unrelated backend files.

---

## Hardware Summary

- **MCU:** ESP32-S3-N16R8 (16 MB Flash, 8 MB OPI PSRAM, dual-core Xtensa LX7 @ 240 MHz)
- **Display:** 2.4-inch SPI TFT (`240 × 320`, `espressif/esp_lcd_ili9341` on `SPI2_HOST`) — **Verified**
- **Touch:** XPT2046 resistive touch (`SPI3_HOST`) — wired; replacement display needed (`U1` missing on current unit)
- **Buttons (Planned M5):** `BTN_TALK`, `BTN_CANCEL`, `BTN_ACTION` (`GPIO 1, 2, 38`)
- **Microphone (Planned M6):** INMP441 I2S MEMS (`I2S0` RX on `GPIO 5, 6, 7`)
- **Speaker (Reserved M9):** MAX98357A I2S Amp (`I2S0` TX on `GPIO 8`, sharing `GPIO 5, 6`)

Authoritative pin map & electrical notes → [`docs/HARDWARE.md`](docs/HARDWARE.md) & [`include/board_pins.h`](include/board_pins.h)

---

## Stack (Reuse-First)

| Function | Component / API |
|---|---|
| Language & Framework | C (`-std=gnu17`), native ESP-IDF 6.1.0 (`espressif32@8.0.0`) |
| Display | `espressif/esp_lcd_ili9341 ==2.1.0` |
| Graphics | `lvgl/lvgl ==8.3.11` + `espressif/esp_lvgl_port ==2.9.0` |
| Touch | `atanisoft/esp_lcd_touch_xpt2046 ==1.0.6` |
| Buttons & Audio | Native `driver/gpio.h` + `driver/i2s_std.h` |
| Networking & Storage | Native `esp_wifi`, `esp_http_client`, `cJSON`, `nvs_flash` |

Arduino, `TFT_eSPI`, `LovyanGFX`, `Arduino_GFX`, and legacy `driver/i2s.h` are **prohibited**.

---

## Quick Start

```bash
cd /home/pavankumar/CodingPlayground/AgentVortex/firmware

# Build
pio run

# Upload (confirmed port: /dev/ttyACM0)
pio run -t upload --upload-port /dev/ttyACM0

# Serial monitor
pio device monitor --port /dev/ttyACM0 --baud 115200
```

---

## Documentation

| Document | Description |
|---|---|
| [`docs/HARDWARE.md`](docs/HARDWARE.md) | Complete Vortex One GPIO map, specs, connection status, and electrical notes |
| [`docs/ARCHITECTURE.md`](docs/ARCHITECTURE.md) | Component separation (`vortex_buttons`, `vortex_audio`), PSRAM budget, backend workflow |
| [`docs/MILESTONES.md`](docs/MILESTONES.md) | Unified M1–M10 roadmap and physical verification logs |

---

## Current Status

- **M1–M3, M5–M6:** Hardware-verified ✅ (ESP32-S3, 8 MB OPI PSRAM, 240×320 SPI TFT, LVGL 8.3.11, `vortex_buttons`, `vortex_audio` INMP441)
- **M4:** Firmware implemented 🔧 (`atanisoft/esp_lcd_touch_xpt2046 ==1.0.6`, 3-point affine calibration); waiting on touch-populated display hardware
- **Next:** **M7** (Wi-Fi + Backend Speech-to-Text + SSE integration)
