# Agent Vortex Handheld (Vortex One) — Milestone Roadmap

> Last updated: **2026-11-28** (Unified voice + touchscreen + buttons roadmap adopted)

---

## Status Legend

| Symbol | Meaning |
|---|---|
| ✅ | Complete and physically hardware-verified |
| 🔧 | In progress (or firmware ready, waiting on replacement/pending hardware) |
| ⬜ | Pending |
| ⏭ | Deferred |

---

## Unified Roadmap Checklist (Vortex One)

| Milestone | Scope | Status |
|---|---|---|
| **M1** | ESP32-S3 boot and diagnostics | ✅ Complete — hardware-verified 2026-11-25 |
| **M2** | ILI9341 display driver and physical colour test | ✅ Complete — hardware-verified 2026-11-26 |
| **M3** | LVGL 8.x integration and basic interface | ✅ Complete — hardware-verified 2026-11-27 |
| **M4** | XPT2046 touch driver and calibration | 🔧 Firmware implemented; blocked on missing `U1` (XPT2046) on received TFT unit |
| **M5** | Three physical buttons, debouncing and event handling | ✅ Complete — hardware-verified 2026-11-28 |
| **M6** | INMP441 I2S capture and real audio diagnostics | ✅ Complete — hardware-verified 2026-11-28 |
| **M7** | Backend speech-to-text integration | ✅ Complete — hardware-verified 2026-11-28 |
| **M8** | Complete push-to-talk, cancel, HITL and voice interaction | 🔧 Ready to start |
| **M9** | Future MAX98357A speaker playback | ⬜ Pending |
| **M10** | Full Vortex One integration and reliability testing | ⬜ Pending |

---

## M1 — ESP32-S3 Boot and Diagnostics

**Status:** ✅ Complete — hardware-verified 2026-11-25

- Verified on `/dev/ttyACM0` (QinHeng CH343, USB ID `1a86:55d3`, MAC `28:84:85:8a:98:80`): ESP32-S3 rev v0.2, 2 cores, 16 MB Boya DIO Flash, 387.6 KB IRAM/DRAM baseline, 5 s heartbeat task.

---

## M2 — ILI9341 Display Driver and Physical Colour Test

**Status:** ✅ Complete — hardware-verified 2026-11-26

- Enabled 8 MB OPI PSRAM (`AP_3v3` gen 3 @ 80 MHz, 8,386,156 bytes free).
- Integrated `espressif/esp_lcd_ili9341 ==2.1.0` over `SPI2_HOST` (20 MHz, `GPIO 9/10/11/12/13/15`).
- Resolved ~25% bottom strip noise using public `ili9341_vendor_config_t` minimal MIPI-DCS override (`0x13` NORON). Visually verified full `240 × 320` R/G/B/W colours.

---

## M3 — LVGL 8.x Integration and Basic Interface

**Status:** ✅ Complete — hardware-verified 2026-11-27

- Pinned `lvgl/lvgl ==8.3.11` (`<9.0`) and `espressif/esp_lvgl_port ==2.9.0`.
- Configured `CONFIG_LV_COLOR_DEPTH_16=y`, `CONFIG_LV_COLOR_16_SWAP=y`, `CONFIG_LV_MEM_CUSTOM=y`, Montserrat 12/14/16/20/24 fonts, 40-line DMA double-buffered rendering.
- Visually verified AgentVortex splash screen, spinner animation, and live 5 s heartbeat updates.

---

## M4 — XPT2046 Touch Driver and Calibration

**Status:** 🔧 Firmware implemented & flashed; hardware-blocked on received TFT unit (2026-11-27 diagnosis)

### Acceptance criteria

- [x] Pinned `atanisoft/esp_lcd_touch_xpt2046 ==1.0.6` in `src/idf_component.yml`
- [x] Configured `SPI3_HOST` (`GPIO 4/17/18/21`, 1 MHz via `ESP_LCD_TOUCH_IO_SPI_XPT2046_CONFIG`)
- [x] Integrated `lvgl_port_add_touch()` (polling mode, `T_IRQ` unconnected) with no SPI bus contention
- [x] Disabled `CONFIG_XPT2046_CONVERT_ADC_TO_COORDS` to capture true 12-bit raw ADC values in `process_coordinates()`
- [x] Implemented 3-point affine calibration UI with NVS persistence (`vortex_touch/cal_v1`)
- [ ] Physical touch verification on replacement touch-populated TFT module

### Hardware Diagnosis — 2026-11-27

- Physical PCB inspection (`2.4" TFT SPI 240X320 V1.3`) + controlled ESP32-S3 GPIO pull-down/pull-up SPI probe confirmed **`U1` (XPT2046 TSSOP-16 footprint) is unpopulated** on the currently attached module (`0x0000` under pull-down, `0xFFFF` under pull-up across all commands).
- Firmware compiles, flashes cleanly (`508–532 KB`), and boots cleanly; physical verification remains open until a genuine touch-populated display is installed.

---

## M5 — Three Physical Buttons, Debouncing and Event Handling

**Status:** ⬜ Pending

### Planned scope

- Create `components/vortex_buttons/` independent of LVGL, using [`include/board_pins.h`](../include/board_pins.h) (`BTN_TALK=GPIO 1`, `BTN_CANCEL=GPIO 2`, `BTN_ACTION=GPIO 38` — verify board RGB revision first).
- Configure internal pull-ups, active-low logic, ~30 ms software debounce, and a FreeRTOS event queue.
- Expose press/hold/release events for `BTN_TALK`, priority `BTN_CANCEL`, and pending-ID-gated `BTN_ACTION`.
- Verify physically once momentary push buttons are wired (without fabricating hardware results beforehand).

---

## M6 — INMP441 I2S Capture and Real Audio Diagnostics

**Status:** ⬜ Pending M5

### Planned scope

- Create `components/vortex_audio/` using ESP-IDF `driver/i2s_std.h` on `I2S_NUM_0` (`BCLK=GPIO 5`, `WS=GPIO 6`, `SD=GPIO 7`).
- Capture 16 kHz, 32-bit stereo slots (`64 BCLK/frame = 1.024 MHz`), extract signed 24-bit left-channel samples (`L/R=GND`), discard datasheet startup transient, convert to bounded PSRAM-backed `PCM16 mono little-endian` buffer.
- Implement 3 s capture diagnostic computing sample count, min/max, RMS, peak, zero count, clipping %, checksum, and framed WAV/PCM export to host for inspection.
- Declare complete **only** after real physical INMP441 audio is captured and inspected.

---

## M7 — Backend Speech-to-Text Integration

**Status:** ✅ Complete — hardware-verified 2026-11-28

### Implemented & Verified

- Created `components/vortex_net/` with Wi-Fi STA (`10.144.202.211`), Bearer auth (`POST /api/auth`), conversation creation (`POST /api/conversations`), 16 kHz mono PCM16 WAV upload (`POST /api/audio/transcribe`), SSE streaming (`POST /api/chat/{id}/stream`), and HITL approval (`POST /api/approve/{id}`).
- Expanded [`partitions.csv`](../partitions.csv) to two 4 MB OTA app slots for the Wi-Fi/HTTP firmware.
- Added authenticated `POST /api/audio/transcribe` to [`api.py`](../../api.py) using `OPENROUTER_API_KEY` (`google/gemini-2.5-flash` audio input, or OpenAI Whisper if `OPENAI_API_KEY` is set) with 512 KB upload guard.
- Hardware-verified full voice pipeline over `/dev/ttyACM0` (e.g., `86572 B` / `72748 B` / `94764 B` WAV uploads transcribed verbatim to `"What's the temperature of Vizag?"`, `"What's the weather of Visakhapatnam?"`, and `"When is Avengers Doomsday releasing in India?"`, with streamed Agent Vortex `AI DONE` / `SSE Error` responses displayed on the 180°-rotated TFT).

---

## M8 — Complete Push-to-Talk, Cancel, HITL and Voice Interaction

**Status:** 🔧 Next milestone

### Planned scope

- Wire `BTN_TALK` hold/release -> `vortex_audio` WAV capture -> STT upload -> `POST /api/chat/{id}/stream` SSE display in LVGL chat view.
- Wire `BTN_CANCEL` to abort active recording, cancel/close active streaming request, or reject pending HITL (`{"approved": false}`).
- Wire `BTN_ACTION` strictly to an active, non-expired pending HITL approval ID (`{"approved": true}`).

---

## M9 — Future MAX98357A Speaker Playback

**Status:** ⬜ Pending M8 (Hardware reserved on `GPIO 8` + shared `GPIO 5/6`)

### Planned scope

- Verify `I2S0` full-duplex / half-duplex clock & slot compatibility vs backend TTS sample rate (resample or assign `I2S1` if clocks differ).
- Confirm MAX98357A breakout `VIN` & speaker specs, then integrate TX playback over native `driver/i2s_std.h`.

---

## M10 — Full Vortex One Integration and Reliability Testing

**Status:** ⬜ Pending M1–M9

### Planned scope

- End-to-end physical reliability, PSRAM/internal heap stability under long voice/chat cycles, reconnect recovery, optional touch + keyboard parity (once touch module is replaced), OTA update support, and enclosure verification.
