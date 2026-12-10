/*
 * =============================================================================
 * Agent Vortex Handheld (Vortex One) — INMP441 I2S Audio Component
 *
 * Uses native ESP-IDF I2S standard mode driver (driver/i2s_std.h) on I2S0 RX:
 *   - 16,000 Hz, Philips Standard I2S, 32-bit slots (64 BCLK cycles/frame)
 *   - Expected BCLK = 1.024 MHz (GPIO 5), WS = 16 kHz (GPIO 6), SD = GPIO 7
 *   - L/R tied to GND -> Left slot contains 24-bit signed two's-complement audio
 *   - Discards initial startup transient samples per INMP441 datasheet
 *   - Converts left-channel 24-bit audio to signed PCM16 mono little-endian
 *     stored in a bounded PSRAM recording buffer (32 KB/s).
 * =============================================================================
 */

#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

#define VORTEX_AUDIO_SAMPLE_RATE_HZ       16000u
#define VORTEX_AUDIO_CHANNELS             1u
#define VORTEX_AUDIO_BITS_PER_SAMPLE      16u
#define VORTEX_AUDIO_MAX_RECORD_MS        10000u  /* 10 s cap = 320,000 bytes in PSRAM */
#define VORTEX_AUDIO_STARTUP_DISCARD_MS   250u    /* Discard initial INMP441 startup frames */

typedef struct {
    uint32_t samples_received;     /* Total valid PCM16 mono samples stored */
    uint32_t duration_ms;          /* Actual captured duration in ms */
    int16_t  min_sample;           /* Minimum signed PCM16 sample */
    int16_t  max_sample;           /* Maximum signed PCM16 sample */
    uint32_t peak_amplitude;       /* max(|min|, |max|), range 0..32768 */
    double   rms_amplitude;        /* RMS amplitude in PCM16 counts */
    double   right_ch_rms;         /* Unused right-slot RMS (should be ~0 if L/R=GND) */
    uint32_t zero_samples;         /* Count of exact 0 samples */
    uint32_t clipped_samples;      /* Count of samples at -32768 or +32767 */
    double   clipping_pct;         /* Percentage of clipped samples */
    uint32_t pcm_crc32;            /* IEEE CRC32 of raw PCM16 byte buffer */
    uint32_t raw_left_preview[4];  /* First 4 raw 32-bit left DMA slots for alignment check */
    uint32_t raw_right_preview[4]; /* First 4 raw 32-bit right DMA slots for L/R check */
    int      sd_pull_down;         /* Pre-I2S electrical pull-down level on SD pin */
    int      sd_pull_up;           /* Pre-I2S electrical pull-up level on SD pin */
} vortex_audio_stats_t;

/**
 * @brief Initialize I2S0 RX for INMP441 and allocate bounded PSRAM recording buffer.
 *
 * Also performs a non-destructive pre-init GPIO pull-down/pull-up check on the
 * SD data pin to help diagnose loose wires or missing pull-down resistors.
 */
esp_err_t vortex_audio_init(void);

/**
 * @brief Start non-blocking audio capture in the background capture task.
 *
 * Captures up to max_duration_ms (0 uses VORTEX_AUDIO_MAX_RECORD_MS).
 */
esp_err_t vortex_audio_start_recording_ms(uint32_t max_duration_ms);

/** @brief Convenience wrapper using VORTEX_AUDIO_MAX_RECORD_MS. */
esp_err_t vortex_audio_start_recording(void);

/** @brief Stop active recording gracefully and compute final statistics. */
esp_err_t vortex_audio_stop_recording(void);

/** @brief Cancel active recording and discard captured samples. */
esp_err_t vortex_audio_cancel_recording(void);

/** @brief Returns true while capture task is actively recording audio. */
bool vortex_audio_is_recording(void);

/**
 * @brief Return smoothed instantaneous DC-removed mic level (0..1000) and
 *        optional captured duration in ms while recording is active.
 */
uint16_t vortex_audio_get_live_level(uint32_t *out_elapsed_ms);

/** @brief Copy statistics for the most recent completed recording. */
esp_err_t vortex_audio_get_stats(vortex_audio_stats_t *stats);

/** @brief Read-only pointer to recorded 16 kHz mono signed PCM16 buffer. */
const int16_t *vortex_audio_get_pcm16(size_t *out_sample_count);

/**
 * @brief Export the captured recording as a framed Base64 RIFF/WAVE stream over UART0.
 *
 * Frame markers prevent collision with ESP_LOG output on the same serial port.
 */
esp_err_t vortex_audio_export_wav_serial(void);

#ifdef __cplusplus
}
#endif

