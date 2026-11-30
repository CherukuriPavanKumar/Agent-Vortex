# Agent Vortex Handheld (Vortex One) — Firmware Architecture

> Last updated: **2026-11-28** (Unified voice + touchscreen + physical buttons roadmap)

---

## 1. Overview

**Vortex One** (Agent Vortex Handheld) is a voice-and-touch physical AI-operator console built on an ESP32-S3-N16R8 microcontroller. The firmware connects to the existing Python/LangGraph Agent Vortex backend over Wi-Fi, renders a compact LVGL 8.3 chat and HITL interface on a 2.4-inch SPI TFT display, supports resistive touch input, and integrates three physical control buttons (`BTN_TALK`, `BTN_CANCEL`, `BTN_ACTION`), an INMP441 I2S microphone, and future MAX98357A I2S speaker output.

This document defines the firmware architecture only. Do not modify `frontend/` or unrelated backend modules without an explicit milestone requirement.

---

## 2. Technology Stack & Reuse-First Components

| Function | Implementation | Target / Pinned Version | Milestone | Status |
|---|---|---|---|---|
| Language | C (C17, GNU extensions) | `-std=gnu17` | M1+ | Active |
| Firmware framework | ESP-IDF (native) | 6.1.0 | M1+ | Active |
| Build system | PlatformIO + CMake + IDF Component Manager | `espressif32@8.0.0` | M1+ | Active |
| TFT driver | `espressif/esp_lcd_ili9341` (`esp_lcd`) | `==2.1.0` | M2 | **Verified** |
| Graphics library | `lvgl/lvgl` | `==8.3.11` (`<9.0`) | M3 | **Verified** |
| LVGL integration | `espressif/esp_lvgl_port` | `==2.9.0` | M3 | **Verified** |
| Touchscreen driver | `atanisoft/esp_lcd_touch_xpt2046` | `==1.0.6` | M4 | Pinned (hardware blocked on `U1`) |
| Physical buttons | Native ESP-IDF GPIO + FreeRTOS queue (`vortex_buttons`) | Bundled `driver/gpio.h` | M5 | Planned |
| Microphone input | Native ESP-IDF I2S standard driver (`vortex_audio`) | Bundled `driver/i2s_std.h` | M6 | Planned |
| Speaker output (future) | Native ESP-IDF I2S TX | Bundled `driver/i2s_std.h` | M9 | Reserved |
| Networking / HTTP / JSON / NVS | Native `esp_wifi`, `esp_http_client`, `cJSON`, `nvs_flash` | Bundled ESP-IDF | M7–M8 | Planned |

> **Strictly prohibited:** Arduino framework, `TFT_eSPI`, `LovyanGFX`, `Arduino_GFX`, and legacy `driver/i2s.h`.  
> **Progressive dependencies:** Only add external components in the milestone where they are required.

### Alternative Evaluated: `ESP32_Display_Panel`

Before committing to the modular C stack, [`esp-arduino-libs/ESP32_Display_Panel`](https://github.com/esp-arduino-libs/ESP32_Display_Panel) (`v1.0.5`) was evaluated:

| Criterion | `ESP32_Display_Panel` | Modular `esp_lcd` stack |
|---|---|---|
| Native ESP-IDF compatibility | Supported (`idf >= 5.1`, wraps `esp_lcd`) | Native `esp_lcd` components directly |
| PlatformIO support | `library.json` and `idf_component.yml` | `src/idf_component.yml` via IDF Component Manager |
| C / C++ requirement | **C++17 public API** (classes, `.hpp`) | **Pure C** public APIs — matches `-std=gnu17` |
| ILI9341 & XPT2046 support | Both wrapped internally | Direct `esp_lcd_ili9341` + `esp_lcd_touch_xpt2046` |
| Separate display / touch SPI buses | Board config headers / C++ constructors | Direct `spi_bus_initialize()` (`SPI2_HOST` + `SPI3_HOST`) |

**Decision:** Retain the modular pure-C `esp_lcd` stack with zero C++ wrapper shims.

---

## 3. Directory & Modular Component Layout

```text
firmware/
├── platformio.ini              # PlatformIO environment (espressif32@8.0.0, gnu17, 16 MB Flash)
├── CMakeLists.txt              # Top-level ESP-IDF CMake project
├── dependencies.lock           # Pinned IDF Component Manager lockfile
├── sdkconfig.defaults          # PSRAM OPI, LVGL RGB565 swap/fonts, XPT2046 raw ADC
├── README.md
│
├── include/
│   └── board_pins.h            # Single authoritative GPIO pin map (shared by all components)
│
├── src/
│   ├── CMakeLists.txt          # INCLUDE_DIRS "." "../include"
│   ├── idf_component.yml       # Pinned ESP Component Registry dependencies
│   └── main.c                  # Boot diagnostics, display/LVGL/touch init, orchestration
│
├── components/                 # Modular Vortex One local ESP-IDF components (added per milestone)
│   ├── vortex_buttons/         # M5: 3-button GPIO polling/ISR + 30 ms debounce + FreeRTOS queue
│   │   ├── include/vortex_buttons.h
│   │   ├── vortex_buttons.c
│   │   └── CMakeLists.txt
│   └── vortex_audio/           # M6/M9: I2S0 RX (INMP441 24-bit -> PCM16) & future TX (MAX98357A)
│       ├── include/vortex_audio.h
│       ├── vortex_audio.c
│       └── CMakeLists.txt
│
├── managed_components/         # Gitignored cache from IDF Component Manager
└── docs/
    ├── HARDWARE.md             # Hardware single source of truth
    ├── ARCHITECTURE.md         # This document
    └── MILESTONES.md           # Unified M1–M10 roadmap and verification logs
```

---

## 4. Peripheral & Software Subsystems

### 4.1 Display & UI (`SPI2_HOST` + LVGL 8.3.11)
- `esp_lcd_ili9341` drives `240 × 320` RGB565 pixels over `SPI2_HOST` @ 20 MHz using minimal MIPI-DCS init (`0x13` NORON via `ili9341_vendor_config_t`).
- `espressif/esp_lvgl_port` owns the LVGL task, 5 ms tick timer, and `lvgl_port_lock()` synchronization with 40-line internal DMA double buffers.

### 4.2 Touch (`SPI3_HOST` + XPT2046)
- `atanisoft/esp_lcd_touch_xpt2046` runs in polling mode (`T_IRQ` unconnected) managed exclusively inside `lvgl_port_add_touch()` to avoid SPI bus contention.
- `CONFIG_XPT2046_CONVERT_ADC_TO_COORDS` is disabled so `process_coordinates()` receives raw 12-bit ADC readings (`0..4095`) and applies an NVS-persisted 3-point affine calibration matrix.

### 4.3 Physical Buttons (`components/vortex_buttons/` — M5)
- Completely **independent of LVGL** so buttons stay responsive even during heavy display rendering or audio capture.
- Dedicated lightweight FreeRTOS task polls `VORTEX_BTN_TALK_PIN`, `VORTEX_BTN_CANCEL_PIN`, and `VORTEX_BTN_ACTION_PIN` (or handles deferred GPIO notifications) with ~30 ms debounce and emits typed events over a FreeRTOS queue:
  - `BTN_TALK`: Press starts capture (idempotent against repeats); hold continues; release stops & finalizes.
  - `BTN_CANCEL`: Interrupts active recording, aborts active backend operation, or denies pending HITL; takes priority over finalization if concurrent.
  - `BTN_ACTION`: Approves an active, non-expired pending HITL interrupt ID only; ignored if no HITL action is pending.

### 4.4 Audio Capture Pipeline (`components/vortex_audio/` — M6)
- Uses native ESP-IDF `driver/i2s_std.h` on `I2S_NUM_0`:
  - `16,000 Hz`, 32-bit slot width, 64 BCLK cycles/frame (`1.024 MHz`), Left channel (`L/R = GND`).
- Runs inside a dedicated capture FreeRTOS task (never inside `main.c` or button callbacks).
- Startup transient samples (per INMP441 datasheet wake-up delay) are discarded before storing audio.
- **Conversion pipeline:** `32-bit I2S RX slot -> Left channel extract -> verify MSB alignment & 24-bit sign extension -> clamp/scale to signed PCM16 little-endian -> bounded PSRAM recording buffer`.

### 4.5 Memory Allocation Strategy (8 MB OPI PSRAM)
Verified heap at boot (M4): ~364 KB internal DRAM, **8,386,156 bytes (8.0 MB) OPI PSRAM**.
- **Internal DMA SRAM:** `esp_lcd` 40-line double buffers, Wi-Fi/TCP buffers, I2S DMA descriptors/buffers, FreeRTOS task stacks.
- **Verified PSRAM (`MALLOC_CAP_SPIRAM`):** LVGL widget heap (`CONFIG_LV_MEM_CUSTOM=y`) and bounded PCM16 audio capture buffer (`32 KB/s` @ 16 kHz mono; e.g., 10 s cap = `320 KB`). If PSRAM verification fails at runtime, recording falls back to a short internal limit or refuses oversized capture rather than exhausting internal DRAM.

### 4.6 Future Speaker Output (`I2S0` TX — M9)
- Reserves `GPIO 8` (`VORTEX_I2S_SPK_PIN_DOUT`) sharing `BCLK` (`GPIO 5`) and `WS` (`GPIO 6`).
- Full-duplex vs half-duplex TX+RX sample rate and slot-width compatibility with future backend TTS output must be verified before enabling TX (resampling or switching to `I2S1` if clocks differ).

---

## 5. Backend Integration & Voice Workflow (`api.py`)

Inspected directly in [`api.py`](../../api.py):

### Existing Backend API (Currently Implemented)
- **Authentication:** Optional bearer token configured via `AGENT_PASSWORD` in `.env`:
  - `POST /api/auth` (`{"password": "..."}`) -> `{"authenticated": true, "token": "..."}`
  - All other routes enforce `Authorization: Bearer <token>` via `verify_auth()`.
- **Conversations:** `GET /api/conversations`, `POST /api/conversations`, `GET /api/chat/{conversation_id}`.
- **Streaming Chat (SSE):** `POST /api/chat/{conversation_id}/stream` (`{"message": "..."}`) streams JSON SSE events (`token`, `interrupt`, `done`, `error`, `title`).
- **HITL Approval:** `POST /api/approve/{conversation_id}` (`{"approved": true|false}`) resumes LangGraph `Command(resume=...)`.

### Missing Capability Identified (M7 Target)
- **No audio upload or Speech-to-Text (STT) endpoint currently exists in `api.py`** (`python-multipart` is not currently in `pyproject.toml`, while `litellm`, `langchain-openai`, `langchain-google-genai` are present).
- **Minimal compatible extension planned for M7:** Add an authenticated audio transcription endpoint (e.g., `POST /api/audio/transcribe` accepting `16 kHz mono PCM16 WAV` protected by `verify_auth()`, size-capped, keeping all LLM/STT API keys strictly on the backend). Returned text enters the **existing** `POST /api/chat/{conversation_id}/stream` and HITL pipeline without duplicating conversation logic.

```text
Hold BTN_TALK -> vortex_audio captures 16 kHz PCM16 WAV (bounded PSRAM buffer)
Release BTN_TALK -> POST /api/audio/transcribe (Bearer token) -> {"text": "..."}
Submit text -> POST /api/chat/{id}/stream (SSE) -> planner / risk / HITL / executor
Display streamed response on TFT -> (if interrupt) BTN_ACTION / BTN_CANCEL -> POST /api/approve/{id}
```
