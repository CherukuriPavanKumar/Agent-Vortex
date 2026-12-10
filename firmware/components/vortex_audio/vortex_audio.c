/*
 * =============================================================================
 * Agent Vortex Handheld (Vortex One) — INMP441 I2S Audio Component
 * =============================================================================
 */

#include "vortex_audio.h"
#include "board_pins.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "driver/gpio.h"
#include "driver/i2s_std.h"
#include "esp_check.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_rom_crc.h"
#include "esp_rom_sys.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"

static const char *TAG = "VORTEX_AUDIO";

#define I2S_DMA_FRAMES_PER_READ  256u
#define I2S_READ_BUF_BYTES       (I2S_DMA_FRAMES_PER_READ * 2u * sizeof(uint32_t))
#define MAX_PCM_SAMPLES          ((VORTEX_AUDIO_SAMPLE_RATE_HZ * VORTEX_AUDIO_MAX_RECORD_MS) / 1000u)
#define MAX_PCM_BYTES            (MAX_PCM_SAMPLES * sizeof(int16_t))

typedef enum {
    REC_IDLE = 0,
    REC_RUNNING,
    REC_STOPPING,
    REC_CANCELLED,
} rec_state_t;

static struct {
    bool                 initialized;
    i2s_chan_handle_t    rx_chan;
    int16_t             *pcm_buf;
    size_t               pcm_capacity_samples;
    size_t               pcm_len_samples;
    uint32_t             target_samples;
    volatile rec_state_t state;
    volatile uint16_t    live_level;
    TaskHandle_t         capture_task;
    SemaphoreHandle_t    lock;
    vortex_audio_stats_t stats;
    int                  sd_pd;
    int                  sd_pu;
} s_ctx = { 0 };

/* ── Pre-init GPIO line check on INMP441 SD (GPIO 7) ─────────────────────── */

static void probe_sd_pin(void)
{
    gpio_reset_pin(VORTEX_I2S_MIC_PIN_SD);
    gpio_set_direction(VORTEX_I2S_MIC_PIN_SD, GPIO_MODE_INPUT);

    gpio_set_pull_mode(VORTEX_I2S_MIC_PIN_SD, GPIO_PULLDOWN_ONLY);
    esp_rom_delay_us(500);
    s_ctx.sd_pd = gpio_get_level(VORTEX_I2S_MIC_PIN_SD);

    gpio_set_pull_mode(VORTEX_I2S_MIC_PIN_SD, GPIO_PULLUP_ONLY);
    esp_rom_delay_us(500);
    s_ctx.sd_pu = gpio_get_level(VORTEX_I2S_MIC_PIN_SD);

    gpio_set_pull_mode(VORTEX_I2S_MIC_PIN_SD, GPIO_FLOATING);
    gpio_reset_pin(VORTEX_I2S_MIC_PIN_SD);

    ESP_LOGI(TAG, "Pre-I2S SD (GPIO %d) float check: pull_down=%d, pull_up=%d",
             VORTEX_I2S_MIC_PIN_SD, s_ctx.sd_pd, s_ctx.sd_pu);
}

/* ── Audio statistics calculation ────────────────────────────────────────── */

static void compute_stats(uint64_t right_sq_sum, uint32_t right_cnt)
{
    vortex_audio_stats_t *st = &s_ctx.stats;
    size_t n = s_ctx.pcm_len_samples;

    st->samples_received = (uint32_t)n;
    st->duration_ms      = (uint32_t)((n * 1000u) / VORTEX_AUDIO_SAMPLE_RATE_HZ);
    st->sd_pull_down     = s_ctx.sd_pd;
    st->sd_pull_up       = s_ctx.sd_pu;

    if (n == 0) {
        st->min_sample      = 0;
        st->max_sample      = 0;
        st->peak_amplitude  = 0;
        st->rms_amplitude   = 0.0;
        st->right_ch_rms    = 0.0;
        st->zero_samples    = 0;
        st->clipped_samples = 0;
        st->clipping_pct    = 0.0;
        st->pcm_crc32       = 0;
        return;
    }

    int16_t  smin = INT16_MAX;
    int16_t  smax = INT16_MIN;
    uint32_t zeros = 0;
    uint32_t clips = 0;
    uint64_t sq_sum = 0;

    for (size_t i = 0; i < n; i++) {
        int16_t v = s_ctx.pcm_buf[i];
        if (v < smin) smin = v;
        if (v > smax) smax = v;
        if (v == 0) zeros++;
        if (v == INT16_MAX || v == INT16_MIN) clips++;
        int64_t vv = (int64_t)v;
        sq_sum += (uint64_t)(vv * vv);
    }

    uint32_t abs_min = (smin == INT16_MIN) ? 32768u : (uint32_t)abs((int)smin);
    uint32_t abs_max = (uint32_t)abs((int)smax);

    st->min_sample      = smin;
    st->max_sample      = smax;
    st->peak_amplitude  = (abs_min > abs_max) ? abs_min : abs_max;
    st->rms_amplitude   = sqrt((double)sq_sum / (double)n);
    st->right_ch_rms    = (right_cnt > 0) ? sqrt((double)right_sq_sum / (double)right_cnt) : 0.0;
    st->zero_samples    = zeros;
    st->clipped_samples = clips;
    st->clipping_pct    = ((double)clips * 100.0) / (double)n;
    st->pcm_crc32       = esp_rom_crc32_le(0, (const uint8_t *)s_ctx.pcm_buf,
                                           n * sizeof(int16_t));
}

/* ── Dedicated I2S capture task ──────────────────────────────────────────── */

static void audio_capture_task(void *arg)
{
    (void)arg;

    uint32_t *dma_chunk = heap_caps_malloc(I2S_READ_BUF_BYTES, MALLOC_CAP_INTERNAL);
    if (!dma_chunk) {
        ESP_LOGE(TAG, "Failed to allocate %u-byte I2S read chunk", (unsigned)I2S_READ_BUF_BYTES);
        s_ctx.state = REC_IDLE;
        s_ctx.capture_task = NULL;
        vTaskDelete(NULL);
        return;
    }

    esp_err_t err = i2s_channel_enable(s_ctx.rx_chan);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "i2s_channel_enable failed: %s", esp_err_to_name(err));
        free(dma_chunk);
        s_ctx.state = REC_IDLE;
        s_ctx.capture_task = NULL;
        vTaskDelete(NULL);
        return;
    }

    /* Discard initial INMP441 startup frames (datasheet t_wakeup) */
    const uint32_t discard_frames =
        (VORTEX_AUDIO_SAMPLE_RATE_HZ * VORTEX_AUDIO_STARTUP_DISCARD_MS) / 1000u;
    uint32_t discarded = 0;

    while (discarded < discard_frames && s_ctx.state == REC_RUNNING) {
        size_t bytes_read = 0;
        if (i2s_channel_read(s_ctx.rx_chan, dma_chunk, I2S_READ_BUF_BYTES,
                             &bytes_read, pdMS_TO_TICKS(200)) == ESP_OK) {
            discarded += (uint32_t)(bytes_read / (2u * sizeof(uint32_t)));
        }
    }

    uint64_t right_sq_sum = 0;
    uint32_t right_cnt = 0;
    uint8_t  preview_idx = 0;
    int32_t  dc_ema = 0;
    s_ctx.live_level = 0;

    /*
     * Capture loop:
     *   Each stereo frame consists of two 32-bit slots: [Left, Right].
     *   With I2S_STD_PHILIPS_SLOT_DEFAULT_CONFIG(I2S_DATA_BIT_WIDTH_32BIT, STEREO),
     *   INMP441 (L/R = GND) places 24-bit signed two's-complement data in bits
     *   [31:8] of the Left slot (MSB-aligned, left_align = true), with [7:0] = 0.
     *   Arithmetic right shift by 8 sign-extends 24-bit -> int32; shifting another
     *   8 bits maps cleanly to signed 16-bit PCM [-32768..32767].
     */
    while (s_ctx.state == REC_RUNNING && s_ctx.pcm_len_samples < s_ctx.target_samples) {
        size_t bytes_read = 0;
        err = i2s_channel_read(s_ctx.rx_chan, dma_chunk, I2S_READ_BUF_BYTES,
                               &bytes_read, pdMS_TO_TICKS(200));
        if (err != ESP_OK) {
            ESP_LOGW(TAG, "i2s_channel_read timeout/err: %s", esp_err_to_name(err));
            continue;
        }

        size_t frames = bytes_read / (2u * sizeof(uint32_t));
        uint32_t chunk_ac_peak = 0;
        for (size_t f = 0; f < frames; f++) {
            if (s_ctx.pcm_len_samples >= s_ctx.target_samples) {
                break;
            }

            uint32_t raw_l = dma_chunk[f * 2u];
            uint32_t raw_r = dma_chunk[f * 2u + 1u];

            if (preview_idx < 4) {
                s_ctx.stats.raw_left_preview[preview_idx]  = raw_l;
                s_ctx.stats.raw_right_preview[preview_idx] = raw_r;
                preview_idx++;
            }

            /* Step 1: Extract Left 24-bit sample with sign extension */
            int32_t s24_left = ((int32_t)raw_l) >> 8;
            /* Step 2: Convert 24-bit -> PCM16 */
            int16_t s16_left = (int16_t)(s24_left >> 8);
            s_ctx.pcm_buf[s_ctx.pcm_len_samples++] = s16_left;

            /* Track DC-removed AC envelope for UI waveform animation */
            int32_t dc = dc_ema >> 8;
            dc_ema += (int32_t)s16_left - dc;
            int32_t ac = (int32_t)s16_left - dc;
            uint32_t aac = (uint32_t)((ac < 0) ? -ac : ac);
            if (aac > chunk_ac_peak) {
                chunk_ac_peak = aac;
            }

            /* Track Right channel RMS separately to confirm L/R=GND channel isolation */
            int16_t s16_right = (int16_t)(((int32_t)raw_r) >> 16);
            int64_t rr = (int64_t)s16_right;
            right_sq_sum += (uint64_t)(rr * rr);
            right_cnt++;
        }

        uint32_t scaled = (chunk_ac_peak * 1000u) / 9000u;
        if (scaled > 1000u) scaled = 1000u;
        uint16_t decayed = (uint16_t)((s_ctx.live_level * 7u) / 10u);
        s_ctx.live_level = (scaled > decayed) ? (uint16_t)scaled : decayed;
    }

    s_ctx.live_level = 0;

    i2s_channel_disable(s_ctx.rx_chan);
    free(dma_chunk);

    if (s_ctx.state == REC_CANCELLED) {
        s_ctx.pcm_len_samples = 0;
        memset(&s_ctx.stats, 0, sizeof(s_ctx.stats));
        ESP_LOGI(TAG, "Recording cancelled cleanly.");
    } else {
        compute_stats(right_sq_sum, right_cnt);
        ESP_LOGI(TAG, "Capture finished: %" PRIu32 " samples (%" PRIu32 " ms)",
                 s_ctx.stats.samples_received, s_ctx.stats.duration_ms);
    }

    xSemaphoreTake(s_ctx.lock, portMAX_DELAY);
    s_ctx.state = REC_IDLE;
    s_ctx.capture_task = NULL;
    xSemaphoreGive(s_ctx.lock);

    vTaskDelete(NULL);
}

/* ── Public API ──────────────────────────────────────────────────────────── */

esp_err_t vortex_audio_init(void)
{
    if (s_ctx.initialized) {
        return ESP_OK;
    }

    s_ctx.lock = xSemaphoreCreateMutex();
    ESP_RETURN_ON_FALSE(s_ctx.lock != NULL, ESP_ERR_NO_MEM, TAG, "Mutex alloc failed");

    /* Verify PSRAM explicitly before relying on it for recording buffer */
    size_t psram_total = heap_caps_get_total_size(MALLOC_CAP_SPIRAM);
    size_t psram_free  = heap_caps_get_free_size(MALLOC_CAP_SPIRAM);
    if (psram_total == 0 || psram_free < MAX_PCM_BYTES) {
        ESP_LOGE(TAG, "PSRAM insufficient for %u-byte recording buffer (total=%zu, free=%zu)",
                 (unsigned)MAX_PCM_BYTES, psram_total, psram_free);
        return ESP_ERR_NO_MEM;
    }

    s_ctx.pcm_buf = heap_caps_malloc(MAX_PCM_BYTES, MALLOC_CAP_SPIRAM);
    if (!s_ctx.pcm_buf) {
        ESP_LOGE(TAG, "Failed to allocate %u-byte recording buffer in PSRAM",
                 (unsigned)MAX_PCM_BYTES);
        return ESP_ERR_NO_MEM;
    }
    s_ctx.pcm_capacity_samples = MAX_PCM_SAMPLES;
    ESP_LOGI(TAG, "Allocated %u KB bounded recording buffer in PSRAM (max %u ms @ 16 kHz)",
             (unsigned)(MAX_PCM_BYTES / 1024u), (unsigned)VORTEX_AUDIO_MAX_RECORD_MS);

    /* Non-destructive pre-I2S electrical check of SD data line */
    probe_sd_pin();

    /* Allocate I2S0 RX channel via modern ESP-IDF standard I2S API */
    i2s_chan_config_t chan_cfg = I2S_CHANNEL_DEFAULT_CONFIG(VORTEX_I2S_PORT, I2S_ROLE_MASTER);
    chan_cfg.dma_desc_num  = 6;
    chan_cfg.dma_frame_num = 256; /* Max per DMA descriptor is 511 frames (4092 B) */
    ESP_RETURN_ON_ERROR(i2s_new_channel(&chan_cfg, NULL, &s_ctx.rx_chan),
                        TAG, "i2s_new_channel failed");

    /*
     * 16 kHz, 32-bit stereo slots = 64 BCLK cycles/frame (BCLK = 1.024 MHz).
     * Both Left & Right slots are read so diagnostics can verify Left-only signal
     * when INMP441 L/R is grounded.
     */
    i2s_std_config_t std_cfg = {
        .clk_cfg  = I2S_STD_CLK_DEFAULT_CONFIG(VORTEX_AUDIO_SAMPLE_RATE_HZ),
        .slot_cfg = I2S_STD_PHILIPS_SLOT_DEFAULT_CONFIG(I2S_DATA_BIT_WIDTH_32BIT,
                                                        I2S_SLOT_MODE_STEREO),
        .gpio_cfg = {
            .mclk = I2S_GPIO_UNUSED,
            .bclk = VORTEX_I2S_PIN_BCLK,
            .ws   = VORTEX_I2S_PIN_WS,
            .dout = I2S_GPIO_UNUSED,
            .din  = VORTEX_I2S_MIC_PIN_SD,
            .invert_flags = {
                .mclk_inv = false,
                .bclk_inv = false,
                .ws_inv   = false,
            },
        },
    };
    ESP_RETURN_ON_ERROR(i2s_channel_init_std_mode(s_ctx.rx_chan, &std_cfg),
                        TAG, "i2s_channel_init_std_mode failed");

    s_ctx.initialized = true;
    ESP_LOGI(TAG, "I2S0 RX ready (16 kHz, 32-bit stereo frame, BCLK=%d, WS=%d, SD=%d)",
             VORTEX_I2S_PIN_BCLK, VORTEX_I2S_PIN_WS, VORTEX_I2S_MIC_PIN_SD);
    return ESP_OK;
}

esp_err_t vortex_audio_start_recording_ms(uint32_t max_duration_ms)
{
    ESP_RETURN_ON_FALSE(s_ctx.initialized, ESP_ERR_INVALID_STATE, TAG, "Audio not initialized");

    if (max_duration_ms == 0 || max_duration_ms > VORTEX_AUDIO_MAX_RECORD_MS) {
        max_duration_ms = VORTEX_AUDIO_MAX_RECORD_MS;
    }

    xSemaphoreTake(s_ctx.lock, portMAX_DELAY);
    if (s_ctx.state != REC_IDLE || s_ctx.capture_task != NULL) {
        xSemaphoreGive(s_ctx.lock);
        return ESP_ERR_INVALID_STATE;
    }

    s_ctx.pcm_len_samples = 0;
    s_ctx.target_samples  = (VORTEX_AUDIO_SAMPLE_RATE_HZ * max_duration_ms) / 1000u;
    if (s_ctx.target_samples > s_ctx.pcm_capacity_samples) {
        s_ctx.target_samples = (uint32_t)s_ctx.pcm_capacity_samples;
    }
    memset(&s_ctx.stats, 0, sizeof(s_ctx.stats));
    s_ctx.state = REC_RUNNING;

    BaseType_t ok = xTaskCreate(audio_capture_task, "vortex_audio_rx", 4096, NULL,
                                tskIDLE_PRIORITY + 3, &s_ctx.capture_task);
    if (ok != pdPASS) {
        s_ctx.state = REC_IDLE;
        s_ctx.capture_task = NULL;
        xSemaphoreGive(s_ctx.lock);
        return ESP_ERR_NO_MEM;
    }
    xSemaphoreGive(s_ctx.lock);

    ESP_LOGI(TAG, "Started INMP441 capture (max %" PRIu32 " ms / %" PRIu32 " samples)",
             max_duration_ms, s_ctx.target_samples);
    return ESP_OK;
}

esp_err_t vortex_audio_start_recording(void)
{
    return vortex_audio_start_recording_ms(VORTEX_AUDIO_MAX_RECORD_MS);
}

esp_err_t vortex_audio_stop_recording(void)
{
    if (!s_ctx.initialized) return ESP_ERR_INVALID_STATE;

    xSemaphoreTake(s_ctx.lock, portMAX_DELAY);
    if (s_ctx.state == REC_RUNNING) {
        s_ctx.state = REC_STOPPING;
    }
    xSemaphoreGive(s_ctx.lock);

    while (vortex_audio_is_recording()) {
        vTaskDelay(pdMS_TO_TICKS(10));
    }
    return ESP_OK;
}

esp_err_t vortex_audio_cancel_recording(void)
{
    if (!s_ctx.initialized) return ESP_ERR_INVALID_STATE;

    xSemaphoreTake(s_ctx.lock, portMAX_DELAY);
    if (s_ctx.state == REC_RUNNING) {
        s_ctx.state = REC_CANCELLED;
    }
    xSemaphoreGive(s_ctx.lock);

    while (vortex_audio_is_recording()) {
        vTaskDelay(pdMS_TO_TICKS(10));
    }
    return ESP_OK;
}

bool vortex_audio_is_recording(void)
{
    if (!s_ctx.initialized) return false;
    return (s_ctx.state != REC_IDLE) || (s_ctx.capture_task != NULL);
}

esp_err_t vortex_audio_get_stats(vortex_audio_stats_t *stats)
{
    ESP_RETURN_ON_FALSE(stats != NULL, ESP_ERR_INVALID_ARG, TAG, "NULL stats");
    ESP_RETURN_ON_FALSE(s_ctx.initialized, ESP_ERR_INVALID_STATE, TAG, "Not initialized");
    *stats = s_ctx.stats;
    return ESP_OK;
}

const int16_t *vortex_audio_get_pcm16(size_t *out_sample_count)
{
    if (out_sample_count) {
        *out_sample_count = s_ctx.pcm_len_samples;
    }
    return s_ctx.pcm_buf;
}

/* ── Framed Base64 WAV Export over Serial ────────────────────────────────── */

static void emit_b64_chunk(const uint8_t *in, size_t len)
{
    static const char B64[] =
        "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    char line[96];
    size_t pos = 0;

    for (size_t i = 0; i < len; i += 3) {
        uint32_t v = ((uint32_t)in[i]) << 16;
        if (i + 1 < len) v |= ((uint32_t)in[i + 1]) << 8;
        if (i + 2 < len) v |= (uint32_t)in[i + 2];

        line[pos++] = B64[(v >> 18) & 0x3F];
        line[pos++] = B64[(v >> 12) & 0x3F];
        line[pos++] = (i + 1 < len) ? B64[(v >> 6) & 0x3F] : '=';
        line[pos++] = (i + 2 < len) ? B64[v & 0x3F] : '=';

        if (pos >= 76) {
            line[pos] = '\0';
            puts(line);
            pos = 0;
        }
    }
    if (pos > 0) {
        line[pos] = '\0';
        puts(line);
    }
}

static void write_le32(uint8_t *dst, uint32_t v)
{
    dst[0] = (uint8_t)(v & 0xFFu);
    dst[1] = (uint8_t)((v >> 8) & 0xFFu);
    dst[2] = (uint8_t)((v >> 16) & 0xFFu);
    dst[3] = (uint8_t)((v >> 24) & 0xFFu);
}

static void write_le16(uint8_t *dst, uint16_t v)
{
    dst[0] = (uint8_t)(v & 0xFFu);
    dst[1] = (uint8_t)((v >> 8) & 0xFFu);
}

esp_err_t vortex_audio_export_wav_serial(void)
{
    ESP_RETURN_ON_FALSE(s_ctx.initialized && !vortex_audio_is_recording(),
                        ESP_ERR_INVALID_STATE, TAG, "Invalid state for WAV export");
    ESP_RETURN_ON_FALSE(s_ctx.pcm_len_samples > 0, ESP_ERR_INVALID_SIZE,
                        TAG, "No PCM samples captured");

    uint32_t data_bytes = (uint32_t)(s_ctx.pcm_len_samples * sizeof(int16_t));
    uint32_t wav_bytes  = 44u + data_bytes;

    uint8_t hdr[44];
    memcpy(hdr + 0,  "RIFF", 4);
    write_le32(hdr + 4, 36u + data_bytes);
    memcpy(hdr + 8,  "WAVE", 4);
    memcpy(hdr + 12, "fmt ", 4);
    write_le32(hdr + 16, 16u); /* PCM chunk size */
    write_le16(hdr + 20, 1u);  /* PCM format */
    write_le16(hdr + 22, VORTEX_AUDIO_CHANNELS);
    write_le32(hdr + 24, VORTEX_AUDIO_SAMPLE_RATE_HZ);
    write_le32(hdr + 28, VORTEX_AUDIO_SAMPLE_RATE_HZ * VORTEX_AUDIO_CHANNELS * 2u);
    write_le16(hdr + 32, VORTEX_AUDIO_CHANNELS * 2u);
    write_le16(hdr + 34, VORTEX_AUDIO_BITS_PER_SAMPLE);
    memcpy(hdr + 36, "data", 4);
    write_le32(hdr + 40, data_bytes);

    uint32_t wav_crc = esp_rom_crc32_le(0, hdr, sizeof(hdr));
    wav_crc = esp_rom_crc32_le(wav_crc, (const uint8_t *)s_ctx.pcm_buf, data_bytes);

    printf("\n<<<VORTEX_WAV_BEGIN size=%" PRIu32 " rate=%u bits=%u ch=%u crc32=%08" PRIX32 ">>>\n",
           wav_bytes, VORTEX_AUDIO_SAMPLE_RATE_HZ, VORTEX_AUDIO_BITS_PER_SAMPLE,
           VORTEX_AUDIO_CHANNELS, wav_crc);

    /* Combine 44-byte header + PCM bytes cleanly on 3-byte Base64 boundaries */
    uint8_t *tmp = heap_caps_malloc(wav_bytes, MALLOC_CAP_SPIRAM);
    if (!tmp) {
        printf("<<<VORTEX_WAV_ERR no_mem>>>\n");
        return ESP_ERR_NO_MEM;
    }
    memcpy(tmp, hdr, sizeof(hdr));
    memcpy(tmp + sizeof(hdr), s_ctx.pcm_buf, data_bytes);

    /* Emit in small chunks so watchdog never trips during UART flush */
    const size_t chunk = 2400; /* divisible by 3 -> exact Base64 padding only at end */
    for (size_t off = 0; off < wav_bytes; off += chunk) {
        size_t n = (wav_bytes - off > chunk) ? chunk : (wav_bytes - off);
        emit_b64_chunk(tmp + off, n);
        vTaskDelay(pdMS_TO_TICKS(5));
    }

    free(tmp);
    printf("\n<<<VORTEX_WAV_END crc32=%08" PRIX32 ">>>\n", wav_crc);
    fflush(stdout);
    return ESP_OK;
}

uint16_t vortex_audio_get_live_level(uint32_t *out_elapsed_ms)
{
    if (out_elapsed_ms) {
        *out_elapsed_ms = (uint32_t)((s_ctx.pcm_len_samples * 1000u) /
                                     VORTEX_AUDIO_SAMPLE_RATE_HZ);
    }
    return (s_ctx.state == REC_RUNNING) ? s_ctx.live_level : 0u;
}

