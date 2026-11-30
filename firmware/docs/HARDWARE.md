# Agent Vortex Handheld (Vortex One) — Hardware Reference

> **Single Source of Truth** for all Vortex One hardware wiring, memory configuration, peripheral buses, and GPIO reservations.  
> Pin constants in firmware are defined once in [`include/board_pins.h`](../include/board_pins.h) and must stay strictly synchronized with this document.  
> Last updated: **2026-11-28** (Unified voice + touchscreen + buttons roadmap)

---

## Status Legend

| Status | Meaning |
|---|---|
| **Physically verified** | Connected on hardware, flashed, and behaviour confirmed on `/dev/ttyACM0` or visually |
| **Currently connected (unverified / blocked)** | Physically wired to ESP32-S3, but peripheral IC or response failed hardware check |
| **Planned and assigned** | Pinout validated and frozen for upcoming milestone; hardware not yet purchased/connected |
| **Reserved for future use** | Allocated for later hardware (e.g., MAX98357A speaker) or held unavailable by MCU/board |

---

## 1. Main Microcontroller & Memory

| Property | Confirmed Detail | Status |
|---|---|---|
| Module | ESP32-S3-N16R8 (QFN56, revision v0.2) | **Physically verified** (M1) |
| CPU | Dual-core Xtensa LX7 @ 240 MHz (`160 MHz` default boot clock) | **Physically verified** (M1) |
| Flash | 16 MB SPI Flash (Boya chip, DIO mode, 80 MHz) | **Physically verified** (M1) |
| PSRAM | 8 MB Octal SPI (OPI) PSRAM (`AP_3v3` AP Memory gen 3, 80 MHz, 8,386,156 bytes heap) | **Physically verified** (M2) |
| Dev Board | Generic ESP32-S3-DevKitC-1-compatible (`esp32-s3-devkitc-1`, 44-pin headers) | **Physically verified** (M1) |
| USB / Console | Dual USB-C: QinHeng CH343 UART0 bridge (`GPIO 43/44`, `/dev/ttyACM0`, `1a86:55d3`) + Native USB-OTG/JTAG (`GPIO 19/20`) | **Physically verified** (M1) |
| MAC Address | `28:84:85:8a:98:80` | **Physically verified** (M1) |

> **Important:** `GPIO 19` and `GPIO 20` are occupied by the native USB peripheral; `GPIO 26–37` are occupied by 16 MB Flash + 8 MB OPI PSRAM. Do not reassign them.

---

## 2. Peripheral Inventory & Connection Status

| Component | Purpose | Physical Status |
|---|---|---|
| 2.4" SPI TFT LCD (`240 × 320`, RGB565, `2.4" TFT SPI 240X320 V1.3`) | Primary UI & chat display (`SPI2_HOST`) | **Currently connected & physically verified** (M2/M3) |
| XPT2046 Resistive Touch (`SPI3_HOST`) | Touchscreen input | **Currently wired, controller missing** — hardware diagnosis on 2026-11-27 confirmed `U1` (TSSOP-16) unpopulated on the received `V1.3` unit; replacement display needed for touch |
| MicroSD Slot (`SD1` on TFT PCB) | Storage | **Unused / unconnected** in all current milestones |
| 3× Momentary Push Buttons (`BTN_TALK`, `BTN_CANCEL`, `BTN_ACTION`) | Push-to-talk, cancel, HITL approval | **Planned and assigned** (M5 — not yet connected) |
| INMP441 I2S MEMS Microphone | 16 kHz voice capture (`I2S0` RX) | **Planned and assigned** (M6 — not yet purchased/connected) |
| MAX98357A I2S Class-D Speaker Amp | Future TTS audio playback (`I2S0` TX) | **Reserved for future use** (M9 — not yet purchased/connected) |

---

## 3. Display & Touchscreen (`SPI2_HOST` / `SPI3_HOST`)

### 3.1 Separate SPI Bus Architecture

Display (`SPI2_HOST`) and touchscreen (`SPI3_HOST`) are intentionally wired to **two separate ESP32-S3 SPI controllers** rather than sharing one bus:
- Avoids chip-select arbitration and DMA locking contention when refreshing 20 MHz 40-line LVGL frames while polling 1 MHz touch transactions.
- Allows `espressif/esp_lvgl_port` to drive display flushes and touch polling concurrently without bus re-clocking.

### 3.2 TFT Display Wiring (`SPI2_HOST` @ 20 MHz) — **Currently Connected & Verified**

| TFT Pin | ESP32-S3 GPIO | Direction | Status & Notes |
|---|---:|---|---|
| `CS` | **GPIO 9** | Out | Chip Select (active-low) — **Verified** |
| `DC` | **GPIO 10** | Out | Data/Command select — **Verified** |
| `SDI (MOSI)` | **GPIO 11** | Out | SPI MOSI — **Verified** |
| `SCK` | **GPIO 12** | Out | SPI SCLK (20 MHz) — **Verified** |
| `SDO (MISO)` | **GPIO 13** | In | SPI MISO — wired, display controller is write-only on this module (`FF` on readback; harmless) |
| `RESET` | **GPIO 15** | Out | Active-low hardware reset — **Verified** |
| `LED` | `3V3` | Power | Backlight always-on (board `Q1`/`R5`/`R6` drive circuit) — **Verified** |
| `VCC` | `3V3` | Power | Display power (onboard 3.3 V LDO `U2`, jumper `J1` open) — **Verified** |
| `GND` | `GND` | Power | Common ground — **Verified** |

> **Display init note:** The received `2.4" TFT SPI 240X320 V1.3` unit exhibits bottom ~25% noise if sent ILI9341's extended vendor registers (`0xCF..0xB7`). Minimal MIPI-DCS init (`0x13` NORON via `ili9341_vendor_config_t`) drives all `240 × 320` lines cleanly.

### 3.3 Touchscreen Wiring (`SPI3_HOST` @ 1 MHz) — **Currently Wired / U1 Unpopulated**

| Touch Pin | ESP32-S3 GPIO | Direction | Status & Notes |
|---|---:|---|---|
| `T_CS` | **GPIO 4** | Out | Touch Chip Select (active-low) — **Wired** |
| `T_CLK` | **GPIO 17** | Out | Separate SPI3 SCLK — **Wired** |
| `T_DIN` | **GPIO 18** | Out | Touch MOSI — **Wired** |
| `T_DO` | **GPIO 21** | In | Touch MISO — **Wired** (reads Hi-Z on current `U1`-unpopulated unit) |
| `T_IRQ` | Not wired | In | Polling-only mode via `esp_lvgl_port` (`VORTEX_TOUCH_PIN_IRQ = -1`) |

> **2026-11-27 Diagnostic Confirmation:** Visual inspection and controlled pull-up/pull-down SPI diagnostics confirmed the received `2.4" TFT SPI 240X320 V1.3` module has `R4` (10 kΩ) and `C2` populated, **but `U1` (XPT2046 TSSOP-16) unpopulated**, so `T_DO` floats Hi-Z (`0x0000` pull-down / `0xFFFF` pull-up across all commands). The `GPIO 4/17/18/21` allocation remains frozen for a replacement touch-enabled display.

---

## 4. Physical Push Buttons — **Planned & Assigned (M5)**

Three normally-open momentary tactile switches connected between their assigned GPIO and `GND`:

| Button | GPIO | Mode | Pull | Logic | Function |
|---|---:|---|---|---|---|
| `BTN_TALK` | **GPIO 1** | Input | Internal pull-up | Active-low (`LOW` = pressed) | Hold to capture voice; release to finalize |
| `BTN_CANCEL` | **GPIO 2** | Input | Internal pull-up | Active-low (`LOW` = pressed) | Cancel active recording, active request, or HITL prompt |
| `BTN_ACTION` | **GPIO 38** | Input | Internal pull-up | Active-low (`LOW` = pressed) | Confirm active pending HITL approval (scoped by pending ID) |

### Validation & Board-Revision Note for GPIO 38

- **GPIO 1 & GPIO 2:** Exposed on right header `J3` (`ADC1_CH0/1`, `RTC_GPIO1/2`), free of boot strapping, flash/PSRAM, USB, and JTAG. **Zero conflicts.**
- **GPIO 38:** Exposed on right header `J3`, silicon-safe (not a strapping pin, outside `GPIO 26–37` flash/PSRAM). **Board-level caveat:** On generic CH343 N16R8 DevKits the onboard WS2812 RGB LED is typically on **GPIO 48**, leaving **GPIO 38** free; however, on official Espressif `ESP32-S3-DevKitC-1 v1.1` boards, the WS2812 RGB LED is wired to **GPIO 38**.
  - **Action before physically wiring `BTN_ACTION`:** Verify whether the board's onboard `RGB` solder bridge/LED connects to GPIO 48 or GPIO 38. If GPIO 38 drives the RGB LED on your specific PCB revision, move `BTN_ACTION` in [`include/board_pins.h`](../include/board_pins.h) to **GPIO 14**, **GPIO 16**, or **GPIO 47** (all exposed and completely unused).

---

## 5. Audio Subsystem (`I2S0` Architecture)

### 5.1 I2S Architecture Overview

ESP32-S3 provides two I2S peripherals (`I2S0`, `I2S1`) accessed through the modern ESP-IDF standard driver (`driver/i2s_std.h`).
- **INMP441 Microphone (`I2S0` RX):** Configured in Philips Standard I2S mode at **16,000 Hz**, **32-bit slot width**, stereo 64 BCLK/frame (`BCLK = 1.024 MHz`), extracting the **Left** channel 24-bit signed two's-complement data and converting to **16 kHz Mono Signed PCM16 (little-endian)**.
- **Future MAX98357A Speaker (`I2S0` TX):** Reserves `GPIO 8` sharing `BCLK` (`GPIO 5`) and `WS` (`GPIO 6`). Note: `I2S0` shared-clock TX+RX requires identical BCLK/WS rates (`16 kHz` stereo 32-bit frame), or half-duplex rate switching between talk/playback, or moving TX to `I2S1` on separate clocks if backend TTS outputs a non-16 kHz fixed rate without resampling.

### 5.2 INMP441 Microphone Wiring — **Planned & Assigned (M6)**

| INMP441 Pin | ESP32-S3 Connection | Notes |
|---|---|---|
| `VDD` | `3V3` | Dedicated 3.3 V supply (never 5 V) |
| `GND` | `GND` | Common ground |
| `SCK` (BCLK) | **GPIO 5** | I2S0 bit clock (1.024 MHz @ 16 kHz) |
| `WS` (LRCLK) | **GPIO 6** | I2S0 word select (16 kHz) |
| `SD` (DATA OUT) | **GPIO 7** | I2S0 RX data input to ESP32-S3 |
| `L/R` | `GND` | Tied low to select **Left** I2S slot |

**Breakout Electrical Checks Required Before Connecting INMP441:**
- Inspect the purchased INMP441 breakout PCB to verify:
  1. `100 nF` ceramic decoupling capacitor between `VDD` and `GND` near the capsule (add externally if omitted).
  2. `~100 kΩ` pull-down resistor on `SD` (ensures clean idle line when tri-stated on inactive channel slot; add externally if omitted).
  3. `CHIPEN` (if exposed on breakout) is pulled to `VDD` so the mic is enabled when powered.

### 5.3 Future MAX98357A Speaker Amplifier — **Reserved for Future Use (M9)**

| MAX98357A Pin | Connection | Notes |
|---|---|---|
| `BCLK` | **GPIO 5** | Shared `I2S0` BCLK with INMP441 |
| `LRC` (`WS`) | **GPIO 6** | Shared `I2S0` WS with INMP441 |
| `DIN` | **GPIO 8** | Reserved `I2S0` TX data output |
| `GND` | `GND` | Common ground |
| `VIN` | TBD | Determine 3.3 V vs 5 V (VBUS) from exact amplifier breakout spec |
| `SPK+` / `SPK-` | Speaker | Connected per exact module impedance spec (typically 4 Ω / 8 Ω) |

*(Do not implement speaker playback or wire speaker hardware until M9.)*

---

## 6. Consolidated GPIO Allocation Table

| GPIO | Assignment | Subsystem | Status | Notes |
|---:|---|---|---|---|
| **0** | Reserved — Strapping (`BOOT`) | System | Reserved (unavailable) | Boot mode strapping pin |
| **1** | `BTN_TALK` | Buttons | Planned (M5) | Active-low, internal pull-up |
| **2** | `BTN_CANCEL` | Buttons | Planned (M5) | Active-low, internal pull-up |
| **3** | Reserved — Strapping (`JTAG_SEL`) | System | Reserved (unavailable) | Chip strapping pin |
| **4** | `TOUCH_CS` | Touch (`SPI3`) | Wired (`U1` missing) | Active-low touch CS |
| **5** | `I2S_BCLK` | Audio (`I2S0`) | Planned (M6) / Reserved (M9) | Shared mic/speaker bit clock |
| **6** | `I2S_WS` | Audio (`I2S0`) | Planned (M6) / Reserved (M9) | Shared mic/speaker LRCLK |
| **7** | `I2S_MIC_SD` | Audio (`I2S0` RX) | Planned (M6) | INMP441 data out -> ESP32-S3 |
| **8** | `I2S_SPK_DOUT` | Audio (`I2S0` TX) | Reserved (M9) | Future MAX98357A `DIN` |
| **9** | `LCD_CS` | Display (`SPI2`) | **Connected & Verified** (M2) | Active-low TFT CS |
| **10** | `LCD_DC` | Display (`SPI2`) | **Connected & Verified** (M2) | TFT Data/Command |
| **11** | `LCD_MOSI` | Display (`SPI2`) | **Connected & Verified** (M2) | TFT SPI MOSI |
| **12** | `LCD_SCK` | Display (`SPI2`) | **Connected & Verified** (M2) | TFT SPI SCK (20 MHz) |
| **13** | `LCD_MISO` | Display (`SPI2`) | **Connected** (write-only) | TFT SPI MISO |
| **14** | Spare | Unallocated | Spare | Clean alternative for `BTN_ACTION` |
| **15** | `LCD_RST` | Display (`SPI2`) | **Connected & Verified** (M2) | Active-low TFT Reset |
| **16** | Spare | Unallocated | Spare | Clean alternative for `BTN_ACTION` |
| **17** | `TOUCH_SCK` | Touch (`SPI3`) | Wired (`U1` missing) | Touch SPI SCK |
| **18** | `TOUCH_MOSI` (`T_DIN`) | Touch (`SPI3`) | Wired (`U1` missing) | Touch SPI MOSI |
| **19** | Reserved — USB `D-` | System | Reserved (unavailable) | Native USB |
| **20** | Reserved — USB `D+` | System | Reserved (unavailable) | Native USB |
| **21** | `TOUCH_MISO` (`T_DO`) | Touch (`SPI3`) | Wired (`U1` missing) | Touch SPI MISO |
| **26–32** | Reserved — SPI Flash | System | Reserved (unavailable) | Internal 16 MB Flash |
| **33–37** | Reserved — OPI Flash/PSRAM | System | Reserved (unavailable) | Internal 8 MB Octal PSRAM |
| **38** | `BTN_ACTION` *(check RGB rev)* | Buttons | Planned (M5) | Active-low; verify board RGB != GPIO 38 |
| **39–42** | Reserved — JTAG | System | Reserved (unavailable) | `MTCK/MTDO/MTDI/MTMS` |
| **43** | Reserved — `UART0 TX` | Console | **Verified** (M1) | Serial monitor / CH343 |
| **44** | Reserved — `UART0 RX` | Console | **Verified** (M1) | Serial monitor / CH343 |
| **45** | Reserved — Strapping (`VDD_SPI`) | System | Reserved (unavailable) | Flash voltage strapping |
| **46** | Reserved — Strapping (`ROM LOG`) | System | Reserved (unavailable) | Boot log strapping |
| **47** | Spare | Unallocated | Spare | Available spare digital I/O |
| **48** | Reserved — Onboard RGB LED | Board LED | Reserved | Standard N16R8 RGB LED pin |

---

## 7. Power Distribution

| Rail | Source | Consumers | Notes |
|---|---|---|---|
| `5V` (VBUS) | USB-C port | Onboard 3.3 V LDO on ESP32-S3 board; future `MAX98357A VIN` *(if 5 V breakout)* | Current limit depends on USB host/cable |
| `3V3` | ESP32-S3 onboard 3.3 V LDO | TFT `VCC`, TFT `LED` backlight, XPT2046 *(on touch module)*, `INMP441 VDD` | Check total current draw when Wi-Fi TX bursts + backlight + audio amp run together |
| `GND` | USB-C / DevKit GND | Common ground to TFT, buttons, INMP441 (`GND` + `L/R`), future MAX98357A | Star/common ground to minimize I2S noise |
