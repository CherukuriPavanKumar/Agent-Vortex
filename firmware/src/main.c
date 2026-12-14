/*
 * =============================================================================
 * Agent Vortex Handheld (Vortex One) — Main Control & Voice Interaction Firmware
 *
 * Target:    ESP32-S3-N16R8 (16 MB Flash, 8 MB OPI PSRAM)
 * Framework: ESP-IDF 6.1.0 (native)
 *
 * Components:
 *   - M2/M3: ILI9341 SPI2 display + LVGL 8.3.11 (180 deg rotated, vortex_ui)
 *   - M5:    vortex_buttons (BTN_TALK=G1, BTN_ACTION=G2, BTN_CANCEL=G38)
 *   - M6:    vortex_audio (INMP441 I2S0 RX, 16 kHz PCM16 + live level meter)
 *   - M7/M8: vortex_net (Wi-Fi STA, Auth, WAV STT, cancellable SSE, HITL approve)
 * =============================================================================
 */

#include <ctype.h>
#include <inttypes.h>
#include <math.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "board_pins.h"
#include "cJSON.h"
#include "driver/spi_master.h"
#include "esp_chip_info.h"
#include "esp_flash.h"
#include "esp_heap_caps.h"
#include "esp_idf_version.h"
#include "esp_lcd_ili9341.h"
#include "esp_lcd_panel_io.h"
#include "esp_lcd_panel_ops.h"
#include "esp_lcd_panel_vendor.h"
#include "esp_log.h"
#include "esp_lvgl_port.h"
#include "esp_system.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "lvgl.h"
#include "nvs_flash.h"
#include "vortex_audio.h"
#include "vortex_buttons.h"
#include "vortex_core.h"
#include "vortex_net.h"
#include "vortex_ui.h"

#define LCD_LVGL_BUF_LINES   40
#define HITL_TTL_MS          60000u
#define HITL_TTL_US          ((int64_t)HITL_TTL_MS * 1000LL)
#define STREAM_UI_MIN_US     (80LL * 1000LL)

static const char *TAG = "VORTEX";

/* Minimal MIPI-DCS NORON override required for this 2.4" panel */
static const ili9341_lcd_init_cmd_t s_lcd_init_cmds[] = {
    { 0x13, NULL, 0, 0 },
};

/* Shared application state protected by s_state_mux */
static SemaphoreHandle_t s_state_mux           = NULL;
static uint32_t          s_press_cnt[VORTEX_BTN_COUNT] = { 0 };
static bool              s_recording_active    = false;
static bool              s_cancel_override     = false;
static bool              s_net_ready           = false;
static bool              s_net_busy            = false;
static uint32_t          s_pending_hitl_id     = 0;
static uint32_t          s_next_hitl_id        = 0;
static int64_t           s_pending_hitl_exp_us = 0;
static char              s_convo_id[64]        = { 0 };

/* Stream accumulation & planner-JSON suppression (owned by net_worker_task) */
static char              s_sse_reply[4096]     = { 0 };
static size_t            s_sse_reply_len       = 0;
static int64_t           s_last_stream_ui_us   = 0;
static bool              s_in_plan_json        = false;
static bool              s_plan_done           = false;
static bool              s_plan_in_str         = false;
static bool              s_plan_esc            = false;
static int               s_plan_depth          = 0;

/* Network job queue */
typedef enum {
    NET_JOB_INIT = 0,
    NET_JOB_PTT,
    NET_JOB_APPROVE_YES,
    NET_JOB_APPROVE_NO,
    NET_JOB_NEW_CHAT,
} net_job_type_t;

static QueueHandle_t s_net_queue = NULL;
static vortex_core_boot_status_t s_boot_status = {
    .display_ready    = false,
    .core_initialized = false,
    .net_state        = VORTEX_BOOT_NET_CONNECTING,
    .agent_state      = VORTEX_BOOT_AGENT_PENDING,
};

/* ── Helpers ─────────────────────────────────────────────────────────────── */

static void state_lock(void)
{
    if (s_state_mux) xSemaphoreTake(s_state_mux, portMAX_DELAY);
}

static void state_unlock(void)
{
    if (s_state_mux) xSemaphoreGive(s_state_mux);
}

static void push_boot_status(void)
{
    vortex_core_boot_status_t copy;
    state_lock();
    copy = s_boot_status;
    state_unlock();
    vortex_ui_set_boot_status(&copy);
}

static void reset_stream_state(void)
{
    s_sse_reply[0]      = '\0';
    s_sse_reply_len     = 0;
    s_last_stream_ui_us = 0;
    s_in_plan_json      = false;
    s_plan_done         = false;
    s_plan_in_str       = false;
    s_plan_esc          = false;
    s_plan_depth        = 0;
}

/* Filter leading planner structured-output JSON tokens so only human text streams */
static const char *consume_stream_token(const char *tok)
{
    if (!tok || !tok[0]) return "";
    if (s_plan_done) return tok;

    const char *p = tok;
    if (!s_in_plan_json) {
        while (*p && isspace((unsigned char)*p)) p++;
        if (*p != '{') {
            s_plan_done = true;
            return tok;
        }
        s_in_plan_json = true;
    }

    for (; *p; p++) {
        char ch = *p;
        if (s_plan_in_str) {
            if (s_plan_esc) {
                s_plan_esc = false;
            } else if (ch == '\\') {
                s_plan_esc = true;
            } else if (ch == '"') {
                s_plan_in_str = false;
            }
            continue;
        }
        if (ch == '"') {
            s_plan_in_str = true;
        } else if (ch == '{') {
            s_plan_depth++;
        } else if (ch == '}') {
            s_plan_depth--;
            if (s_plan_depth <= 0) {
                s_in_plan_json = false;
                s_plan_done    = true;
                p++;
                while (*p && isspace((unsigned char)*p)) p++;
                return p;
            }
        }
    }
    return "";
}

static void format_hitl_prompt(const char *json_str,
                               char *out_body,
                               size_t body_cap,
                               char *out_risk,
                               size_t risk_cap)
{
    snprintf(out_risk, risk_cap, "MEDIUM");

    cJSON *root = json_str ? cJSON_Parse(json_str) : NULL;
    if (!root) {
        snprintf(out_body, body_cap, "Approval required to execute action.");
        return;
    }

    cJSON *risk = cJSON_GetObjectItem(root, "risk_level");
    if (cJSON_IsString(risk) && risk->valuestring[0]) {
        size_t i = 0;
        for (; i < risk_cap - 1 && risk->valuestring[i]; i++) {
            out_risk[i] = (char)toupper((unsigned char)risk->valuestring[i]);
        }
        out_risk[i] = '\0';
    }

    size_t pos = 0;
    cJSON *tools = cJSON_GetObjectItem(root, "planned_tools");
    if (cJSON_IsArray(tools) && cJSON_GetArraySize(tools) > 0) {
        pos += (size_t)snprintf(out_body + pos, body_cap - pos, "Tool: ");
        int n = cJSON_GetArraySize(tools);
        for (int i = 0; i < n && pos < body_cap - 12; i++) {
            cJSON *item = cJSON_GetArrayItem(tools, i);
            if (cJSON_IsString(item) && item->valuestring) {
                pos += (size_t)snprintf(out_body + pos, body_cap - pos, "%s%s",
                                        (i > 0) ? ", " : "", item->valuestring);
            }
        }
        pos += (size_t)snprintf(out_body + pos, body_cap - pos, "\n");
    }

    cJSON *plan = cJSON_GetObjectItem(root, "plan");
    if (cJSON_IsArray(plan) && cJSON_GetArraySize(plan) > 0) {
        int n = cJSON_GetArraySize(plan);
        for (int i = 0; i < n && pos < body_cap - 32; i++) {
            cJSON *step = cJSON_GetArrayItem(plan, i);
            if (cJSON_IsString(step) && step->valuestring) {
                pos += (size_t)snprintf(out_body + pos, body_cap - pos, "%d. %s\n",
                                        i + 1, step->valuestring);
            }
        }
    }

    if (pos == 0) {
        snprintf(out_body, body_cap, "Agent Vortex requests permission to proceed.");
    }
    cJSON_Delete(root);
}

static void on_sse_event(vortex_sse_type_t type, const char *text, void *user_ctx)
{
    (void)user_ctx;

    if (type == VORTEX_SSE_TOKEN && text) {
        const char *clean = consume_stream_token(text);
        size_t tlen = strlen(clean);
        if (tlen == 0) {
            return;
        }
        if (s_sse_reply_len + tlen < sizeof(s_sse_reply) - 1) {
            memcpy(s_sse_reply + s_sse_reply_len, clean, tlen);
            s_sse_reply_len += tlen;
            s_sse_reply[s_sse_reply_len] = '\0';
        }
        int64_t now = esp_timer_get_time();
        if (now - s_last_stream_ui_us >= STREAM_UI_MIN_US) {
            s_last_stream_ui_us = now;
            vortex_ui_set_stage(VORTEX_UI_STAGE_STREAMING,
                                "Vortex", s_sse_reply, NULL,
                                "Press CXL to stop", true);
        }
    } else if (type == VORTEX_SSE_DONE) {
        const char *final_txt = (text && text[0]) ? text
                              : (s_sse_reply[0] ? s_sse_reply : "Done.");
        ESP_LOGI(TAG, "AI DONE: %s", final_txt);
        vortex_ui_set_stage(VORTEX_UI_STAGE_REPLY,
                            "Vortex", final_txt, NULL,
                            "Hold TALK to reply  |  CXL New Chat", false);
    } else if (type == VORTEX_SSE_INTERRUPT) {
        state_lock();
        s_pending_hitl_id     = ++s_next_hitl_id;
        s_pending_hitl_exp_us = esp_timer_get_time() + HITL_TTL_US;
        uint32_t hitl_id      = s_pending_hitl_id;
        state_unlock();

        ESP_LOGW(TAG, "HITL Interrupt #%" PRIu32 ": %s", hitl_id, text ? text : "");
        char body_txt[512];
        char risk_badge[16];
        format_hitl_prompt(text, body_txt, sizeof(body_txt), risk_badge, sizeof(risk_badge));
        vortex_ui_set_stage(VORTEX_UI_STAGE_HITL,
                            "Approve Action", body_txt, risk_badge,
                            "ACT: Approve   |   CXL: Deny", false);
    } else if (type == VORTEX_SSE_ERROR) {
        const char *err_txt = (text && text[0]) ? text : "Unknown backend error";
        ESP_LOGE(TAG, "Backend Error: %s", err_txt);
        vortex_ui_set_stage(VORTEX_UI_STAGE_ERROR,
                            "Error", err_txt, NULL,
                            "Hold TALK to retry  |  CXL New Chat", false);
    }
}

/* ── Boot & NVS ───────────────────────────────────────────────────────────── */

static void init_nvs(void)
{
    esp_err_t err = nvs_flash_init();
    if (err == ESP_ERR_NVS_NO_FREE_PAGES || err == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        ESP_ERROR_CHECK(nvs_flash_erase());
        err = nvs_flash_init();
    }
    ESP_ERROR_CHECK(err);
}

static void report_boot_info(void)
{
    esp_chip_info_t chip;
    esp_chip_info(&chip);
    uint32_t flash_bytes = 0;
    esp_flash_get_size(NULL, &flash_bytes);

    ESP_LOGI(TAG, "ESP-IDF: %s | ESP32-S3 (%d cores, rev v%d.%d) | Flash: %" PRIu32 " MB",
             esp_get_idf_version(), chip.cores,
             chip.revision / 100, chip.revision % 100,
             flash_bytes / (1024u * 1024u));
    ESP_LOGI(TAG, "Heap   : internal=%zu B | PSRAM=%zu B free / %zu B total",
             heap_caps_get_free_size(MALLOC_CAP_INTERNAL),
             heap_caps_get_free_size(MALLOC_CAP_SPIRAM),
             heap_caps_get_total_size(MALLOC_CAP_SPIRAM));
}

/* ── Display + LVGL initialisation ───────────────────────────────────────── */

static lv_disp_t *init_display_and_lvgl(void)
{
    spi_bus_config_t disp_bus = {
        .mosi_io_num   = VORTEX_LCD_PIN_MOSI,
        .miso_io_num   = VORTEX_LCD_PIN_MISO,
        .sclk_io_num   = VORTEX_LCD_PIN_SCK,
        .quadwp_io_num = -1,
        .quadhd_io_num = -1,
    };
    ESP_ERROR_CHECK(spi_bus_initialize((spi_host_device_t)VORTEX_LCD_SPI_HOST_ID,
                                       &disp_bus, SPI_DMA_CH_AUTO));

    esp_lcd_panel_io_handle_t io_handle = NULL;
    esp_lcd_panel_io_spi_config_t io_cfg = {
        .dc_gpio_num       = VORTEX_LCD_PIN_DC,
        .cs_gpio_num       = VORTEX_LCD_PIN_CS,
        .pclk_hz           = VORTEX_LCD_SPI_HZ,
        .lcd_cmd_bits      = 8,
        .lcd_param_bits    = 8,
        .spi_mode          = 0,
        .trans_queue_depth = 10,
    };
    ESP_ERROR_CHECK(esp_lcd_new_panel_io_spi(
        (esp_lcd_spi_bus_handle_t)VORTEX_LCD_SPI_HOST_ID, &io_cfg, &io_handle));

    ili9341_vendor_config_t vendor_cfg = {
        .init_cmds      = s_lcd_init_cmds,
        .init_cmds_size = sizeof(s_lcd_init_cmds) / sizeof(s_lcd_init_cmds[0]),
    };
    esp_lcd_panel_handle_t panel = NULL;
    esp_lcd_panel_dev_config_t panel_cfg = {
        .reset_gpio_num = VORTEX_LCD_PIN_RST,
        .rgb_ele_order  = LCD_RGB_ELEMENT_ORDER_RGB,
        .bits_per_pixel = 16,
        .vendor_config  = &vendor_cfg,
    };
    ESP_ERROR_CHECK(esp_lcd_new_panel_ili9341(io_handle, &panel_cfg, &panel));
    ESP_ERROR_CHECK(esp_lcd_panel_reset(panel));
    ESP_ERROR_CHECK(esp_lcd_panel_init(panel));
    ESP_ERROR_CHECK(esp_lcd_panel_set_gap(panel, 0, 0));
    ESP_ERROR_CHECK(esp_lcd_panel_disp_on_off(panel, true));

    uint8_t madctl = 0x08;
    esp_lcd_panel_io_tx_param(io_handle, 0x36, &madctl, 1);

    const lvgl_port_cfg_t lvgl_cfg = ESP_LVGL_PORT_INIT_CONFIG();
    ESP_ERROR_CHECK(lvgl_port_init(&lvgl_cfg));

    const lvgl_port_display_cfg_t disp_cfg = {
        .io_handle     = io_handle,
        .panel_handle  = panel,
        .buffer_size   = VORTEX_LCD_V_RES * LCD_LVGL_BUF_LINES,
        .double_buffer = true,
        .hres          = VORTEX_LCD_V_RES,
        .vres          = VORTEX_LCD_H_RES,
        .monochrome    = false,
        /* 90 deg anticlockwise from previous 180 deg orientation (LV_DISP_ROT_90 delta) */
        .rotation      = { .swap_xy = true, .mirror_x = true, .mirror_y = false },
        .flags         = { .buff_dma = true, .buff_spiram = false },
    };
    lv_disp_t *disp = lvgl_port_add_disp(&disp_cfg);
    ESP_LOGI(TAG, "TFT display + LVGL ready (%dx%d landscape)",
             VORTEX_LCD_V_RES, VORTEX_LCD_H_RES);
    return disp;
}

/* ── Async network worker task ───────────────────────────────────────────── */

static void enqueue_net_job(net_job_type_t job)
{
    if (s_net_queue) {
        xQueueSend(s_net_queue, &job, pdMS_TO_TICKS(50));
    }
}

static void run_net_init(void)
{
    state_lock();
    s_boot_status.net_state   = VORTEX_BOOT_NET_CONNECTING;
    s_boot_status.agent_state = VORTEX_BOOT_AGENT_PENDING;
    state_unlock();
    push_boot_status();

    vortex_ui_set_net_state(false, "SYNC");
    vortex_ui_set_stage(VORTEX_UI_STAGE_THINKING,
                        "Connecting", "Joining Wi-Fi & backend...", NULL,
                        "Connecting to Agent Vortex", false);

    esp_err_t wifi_err = vortex_net_init_wifi();
    if (wifi_err == ESP_OK) {
        state_lock();
        s_boot_status.net_state   = VORTEX_BOOT_NET_CONNECTED;
        s_boot_status.agent_state = VORTEX_BOOT_AGENT_CONNECTING;
        state_unlock();
        push_boot_status();
        vortex_ui_set_net_state(false, "AUTH");
    } else {
        state_lock();
        s_boot_status.net_state   = VORTEX_BOOT_NET_OFFLINE;
        s_boot_status.agent_state = VORTEX_BOOT_AGENT_OFFLINE;
        state_unlock();
        push_boot_status();
    }

    bool ok = (wifi_err == ESP_OK &&
               vortex_net_auth() == ESP_OK &&
               vortex_net_create_conversation(s_convo_id, sizeof(s_convo_id)) == ESP_OK);

    state_lock();
    s_net_ready = ok;
    s_boot_status.net_state   = (wifi_err == ESP_OK) ? VORTEX_BOOT_NET_CONNECTED : VORTEX_BOOT_NET_OFFLINE;
    s_boot_status.agent_state = ok ? VORTEX_BOOT_AGENT_ONLINE : VORTEX_BOOT_AGENT_OFFLINE;
    state_unlock();
    push_boot_status();

    if (ok) {
        vortex_ui_set_net_state(true, "ON");
        vortex_ui_set_stage(VORTEX_UI_STAGE_READY,
                            "Ready",
                            "Connected to Agent Vortex.\nHold TALK (left button) and speak naturally.",
                            NULL, "Press CXL anytime for New Chat", false);
    } else {
        vortex_ui_set_net_state(false, "OFF");
        vortex_ui_set_stage(VORTEX_UI_STAGE_OFFLINE,
                            "Offline",
                            "Could not reach Wi-Fi or Agent Vortex backend.\nCheck hotspot & server.",
                            NULL, "Press CXL to retry connection", false);
    }
}

static void run_net_ptt(void)
{
    size_t pcm_cnt = 0;
    const int16_t *pcm = vortex_audio_get_pcm16(&pcm_cnt);
    if (!pcm || pcm_cnt == 0) {
        vortex_ui_set_stage(VORTEX_UI_STAGE_ERROR,
                            "Audio Error", "Empty audio buffer.", NULL,
                            "Hold TALK to try again", false);
        return;
    }

    vortex_ui_set_stage(VORTEX_UI_STAGE_TRANSCRIBING,
                        "Transcribing", "Converting your voice...", NULL,
                        "Press CXL to cancel", false);

    char transcript[384] = { 0 };
    esp_err_t stt_err = vortex_net_transcribe_wav(pcm, pcm_cnt, transcript, sizeof(transcript));
    if (vortex_net_was_cancelled() || stt_err == ESP_ERR_INVALID_STATE) {
        vortex_ui_set_stage(VORTEX_UI_STAGE_ERROR,
                            "Cancelled", "Voice request aborted.", NULL,
                            "Hold TALK | CXL New Chat", false);
        return;
    }
    if (stt_err != ESP_OK || transcript[0] == '\0') {
        vortex_ui_set_stage(VORTEX_UI_STAGE_ERROR,
                            "Didn't Catch That", "Could not transcribe speech.\nSpeak clearly near the mic.", NULL,
                            "Hold TALK to try again", false);
        return;
    }

    vortex_ui_set_prompt(transcript);
    reset_stream_state();

    vortex_ui_set_stage(VORTEX_UI_STAGE_THINKING,
                        "Thinking", "Agent Vortex is reasoning...", NULL,
                        "Press CXL to stop", false);

    esp_err_t stream_err = vortex_net_chat_stream(s_convo_id, transcript, on_sse_event, NULL);
    if (vortex_net_was_cancelled() || stream_err == ESP_ERR_INVALID_STATE) {
        vortex_ui_set_stage(VORTEX_UI_STAGE_ERROR,
                            "Stopped", "Response stream aborted.", NULL,
                            "Hold TALK | CXL New Chat", false);
    }
}

static void run_net_approve(bool approved)
{
    vortex_ui_set_stage(VORTEX_UI_STAGE_EXECUTING,
                        approved ? "Running Action" : "Cancelling",
                        approved ? "Executing approved tool..." : "Sending denial to backend...",
                        NULL, "Please wait...", false);

    reset_stream_state();
    esp_err_t err = vortex_net_approve(s_convo_id, approved, on_sse_event, NULL);
    if (vortex_net_was_cancelled() || err == ESP_ERR_INVALID_STATE) {
        vortex_ui_set_stage(VORTEX_UI_STAGE_ERROR,
                            "Aborted", "Approval request aborted.", NULL,
                            "Hold TALK | CXL New Chat", false);
    }
}

static void run_net_new_chat(void)
{
    char new_id[64] = { 0 };
    vortex_ui_set_stage(VORTEX_UI_STAGE_THINKING,
                        "New Chat", "Starting fresh thread...", NULL,
                        "Please wait...", false);

    if (vortex_net_create_conversation(new_id, sizeof(new_id)) == ESP_OK) {
        state_lock();
        strncpy(s_convo_id, new_id, sizeof(s_convo_id) - 1);
        s_convo_id[sizeof(s_convo_id) - 1] = '\0';
        s_pending_hitl_id = 0;
        state_unlock();

        vortex_ui_set_prompt("New conversation started — hold TALK to speak");
        vortex_ui_set_stage(VORTEX_UI_STAGE_READY,
                            "Ready", "Fresh conversation ready.\nHold TALK (left button) to ask.",
                            NULL, "Press CXL anytime for New Chat", false);
    } else {
        vortex_ui_set_stage(VORTEX_UI_STAGE_ERROR,
                            "Error", "Failed to create new chat.", NULL,
                            "Check backend connection", false);
    }
}

static void net_worker_task(void *pvParameters)
{
    (void)pvParameters;
    net_job_type_t job;

    for (;;) {
        if (!xQueueReceive(s_net_queue, &job, portMAX_DELAY)) {
            continue;
        }

        state_lock();
        s_net_busy = true;
        state_unlock();
        vortex_net_clear_cancel();

        switch (job) {
        case NET_JOB_INIT:
            run_net_init();
            break;
        case NET_JOB_PTT:
            run_net_ptt();
            break;
        case NET_JOB_APPROVE_YES:
            run_net_approve(true);
            break;
        case NET_JOB_APPROVE_NO:
            run_net_approve(false);
            break;
        case NET_JOB_NEW_CHAT:
            run_net_new_chat();
            break;
        }

        vortex_net_clear_cancel();
        state_lock();
        s_net_busy = false;
        state_unlock();
    }
}

/* ── Application button & PTT orchestration task (LVGL-independent) ──────── */

static void handle_cancel(bool mic_ready)
{
    if (s_recording_active || vortex_audio_is_recording()) {
        if (mic_ready) {
            vortex_audio_cancel_recording();
        }
        s_recording_active = false;
        s_cancel_override  = vortex_buttons_is_pressed(VORTEX_BTN_TALK);
        state_lock();
        s_pending_hitl_id = 0;
        state_unlock();
        ESP_LOGI(TAG, "ACTION: BTN_CANCEL aborted active recording -> IDLE");
        vortex_ui_set_stage(VORTEX_UI_STAGE_ERROR,
                            "Aborted", "Voice recording discarded.", NULL,
                            "Hold TALK | CXL New Chat", false);
        return;
    }

    state_lock();
    bool busy         = s_net_busy;
    bool net_ready    = s_net_ready;
    uint32_t hitl_id  = s_pending_hitl_id;
    s_pending_hitl_id = 0;
    state_unlock();

    if (busy) {
        ESP_LOGI(TAG, "ACTION: BTN_CANCEL requested abort of active network request");
        vortex_net_request_cancel();
        vortex_ui_set_stage(VORTEX_UI_STAGE_EXECUTING,
                            "Stopping", "Aborting active request...", NULL,
                            "Please wait...", false);
        return;
    }

    if (hitl_id != 0) {
        ESP_LOGI(TAG, "ACTION: BTN_CANCEL rejected pending HITL #%" PRIu32, hitl_id);
        if (net_ready) {
            enqueue_net_job(NET_JOB_APPROVE_NO);
        } else {
            vortex_ui_set_stage(VORTEX_UI_STAGE_ERROR,
                                "HITL Denied", "Pending action cancelled.", NULL,
                                "Hold TALK | CXL New Chat", false);
        }
        return;
    }

    if (net_ready) {
        ESP_LOGI(TAG, "ACTION: BTN_CANCEL (idle) -> starting new conversation");
        enqueue_net_job(NET_JOB_NEW_CHAT);
    } else {
        ESP_LOGI(TAG, "ACTION: BTN_CANCEL pressed (offline -> retry)");
        enqueue_net_job(NET_JOB_INIT);
    }
}

static void handle_talk_press(bool mic_ready)
{
    if (vortex_buttons_is_pressed(VORTEX_BTN_CANCEL)) {
        s_cancel_override = true;
        ESP_LOGW(TAG, "BTN_TALK pressed while BTN_CANCEL held — cancelled");
        return;
    }

    state_lock();
    bool busy = s_net_busy;
    state_unlock();
    if (busy) {
        ESP_LOGW(TAG, "BTN_TALK ignored — network request active");
        return;
    }

    if (s_recording_active || vortex_audio_is_recording()) {
        return;
    }

    s_cancel_override = false;
    state_lock();
    s_pending_hitl_id = 0;
    state_unlock();

    if (!mic_ready) {
        s_recording_active = true;
        vortex_ui_set_stage(VORTEX_UI_STAGE_ERROR,
                            "Mic Error", "INMP441 microphone unavailable.", NULL,
                            "Check I2S wiring", false);
        return;
    }

    esp_err_t err = vortex_audio_start_recording_ms(VORTEX_AUDIO_MAX_RECORD_MS);
    if (err == ESP_OK) {
        s_recording_active = true;
        ESP_LOGI(TAG, "ACTION: BTN_TALK -> started INMP441 capture (max %u ms)",
                 (unsigned)VORTEX_AUDIO_MAX_RECORD_MS);
        vortex_ui_set_stage(VORTEX_UI_STAGE_LISTENING,
                            "Listening",
                            "Speak clearly into the microphone.\nRelease TALK to send, or press CXL to abort.",
                            NULL, "Listening to your voice...", false);
    } else {
        ESP_LOGE(TAG, "Failed to start recording: %s", esp_err_to_name(err));
    }
}

static void handle_talk_release(bool mic_ready)
{
    if (s_cancel_override || vortex_buttons_is_pressed(VORTEX_BTN_CANCEL)) {
        s_cancel_override  = false;
        s_recording_active = false;
        if (mic_ready && vortex_audio_is_recording()) {
            vortex_audio_cancel_recording();
        }
        ESP_LOGI(TAG, "BTN_TALK released under cancel priority -> discarded");
        return;
    }

    if (!s_recording_active) {
        return;
    }
    s_recording_active = false;

    if (!mic_ready) {
        vortex_ui_set_stage(VORTEX_UI_STAGE_READY,
                            "Ready", "Hold TALK to speak.", NULL,
                            "Press CXL for New Chat", false);
        return;
    }

    ESP_ERROR_CHECK_WITHOUT_ABORT(vortex_audio_stop_recording());
    vortex_audio_stats_t st = { 0 };
    if (vortex_audio_get_stats(&st) != ESP_OK || st.samples_received == 0) {
        ESP_LOGW(TAG, "BTN_TALK released — capture too short (< startup discard)");
        vortex_ui_set_stage(VORTEX_UI_STAGE_ERROR,
                            "Too Short", "Hold TALK a little longer (> 300 ms)\nwhile speaking.", NULL,
                            "Hold TALK to try again", false);
        return;
    }

    double rms_dbfs = (st.rms_amplitude > 0.0)
                          ? (20.0 * log10(st.rms_amplitude / 32768.0))
                          : -96.0;
    ESP_LOGI(TAG, "ACTION: BTN_TALK finalized -> %" PRIu32 " samples (%" PRIu32 " ms), RMS=%.1f dBFS, Peak=%" PRIu32,
             st.samples_received, st.duration_ms, rms_dbfs, st.peak_amplitude);

    state_lock();
    bool net_ready = s_net_ready;
    state_unlock();

    if (!net_ready) {
        vortex_ui_set_stage(VORTEX_UI_STAGE_OFFLINE,
                            "Offline", "Audio captured, but backend is offline.", NULL,
                            "Press CXL to reconnect", false);
        return;
    }

    enqueue_net_job(NET_JOB_PTT);
}

static void handle_action_press(void)
{
    int64_t now = esp_timer_get_time();

    state_lock();
    bool busy         = s_net_busy;
    bool net_ready    = s_net_ready;
    uint32_t hitl_id  = s_pending_hitl_id;
    int64_t  exp_us   = s_pending_hitl_exp_us;
    if (!busy && hitl_id != 0) {
        s_pending_hitl_id = 0;
    }
    state_unlock();

    if (busy || s_recording_active || vortex_audio_is_recording()) {
        ESP_LOGI(TAG, "ACTION: BTN_ACTION ignored — capture or network active");
        return;
    }

    if (hitl_id == 0) {
        if (vortex_ui_scroll_next()) {
            ESP_LOGI(TAG, "ACTION: BTN_ACTION scrolled reply viewport");
        } else {
            ESP_LOGI(TAG, "ACTION: BTN_ACTION ignored — no pending HITL or overflow");
        }
        return;
    }

    if (now > exp_us) {
        ESP_LOGW(TAG, "ACTION: BTN_ACTION rejected stale HITL #%" PRIu32 " (expired)", hitl_id);
        vortex_ui_set_stage(VORTEX_UI_STAGE_ERROR,
                            "Approval Expired", "Timed out after 60 s.\nAsk again to retry.", NULL,
                            "Hold TALK | CXL New Chat", false);
        return;
    }

    ESP_LOGI(TAG, "ACTION: BTN_ACTION CONFIRMED HITL approval id=%" PRIu32, hitl_id);
    if (net_ready) {
        enqueue_net_job(NET_JOB_APPROVE_YES);
    } else {
        vortex_ui_set_stage(VORTEX_UI_STAGE_OFFLINE,
                            "Offline", "Cannot approve while offline.", NULL,
                            "Press CXL to retry", false);
    }
}

static void app_control_task(void *pvParameters)
{
    bool mic_ready = (bool)(uintptr_t)pvParameters;
    vortex_button_event_t evt;

    for (;;) {
        if (!vortex_buttons_receive(&evt, pdMS_TO_TICKS(500))) {
            state_lock();
            uint32_t hid   = s_pending_hitl_id;
            int64_t  exp   = s_pending_hitl_exp_us;
            bool     busy  = s_net_busy;
            int64_t  now   = esp_timer_get_time();
            bool     expired = (hid != 0 && !busy && now > exp);
            if (expired) {
                s_pending_hitl_id = 0;
            }
            state_unlock();

            if (expired) {
                ESP_LOGI(TAG, "HITL #%" PRIu32 " expired (60 s TTL)", hid);
                vortex_ui_set_stage(VORTEX_UI_STAGE_ERROR,
                                    "Approval Expired", "Pending HITL approval timed out.", NULL,
                                    "Hold TALK | CXL New Chat", false);
            } else if (hid != 0 && !busy) {
                uint32_t rem_ms = (uint32_t)((exp - now) / 1000LL);
                vortex_ui_set_hitl_countdown(HITL_TTL_MS, rem_ms);
            }
            continue;
        }

        if (evt.type == VORTEX_BTN_EVT_PRESSED) {
            s_press_cnt[evt.button]++;
        }

        ESP_LOGI(TAG, "EVENT: %-10s %s (count=%" PRIu32 ", t=%lld ms)",
                 vortex_button_name(evt.button),
                 (evt.type == VORTEX_BTN_EVT_PRESSED) ? "PRESSED" : "RELEASED",
                 s_press_cnt[evt.button],
                 (long long)(evt.timestamp_us / 1000LL));

        vortex_ui_set_button_pressed(evt.button, evt.type == VORTEX_BTN_EVT_PRESSED);

        if (evt.button == VORTEX_BTN_CANCEL && evt.type == VORTEX_BTN_EVT_PRESSED) {
            handle_cancel(mic_ready);
            continue;
        }

        if (evt.button == VORTEX_BTN_TALK) {
            if (evt.type == VORTEX_BTN_EVT_PRESSED) {
                handle_talk_press(mic_ready);
            } else {
                handle_talk_release(mic_ready);
            }
        } else if (evt.button == VORTEX_BTN_ACTION && evt.type == VORTEX_BTN_EVT_PRESSED) {
            handle_action_press();
        }
    }
}

static void heartbeat_task(void *pvParameters)
{
    (void)pvParameters;
    uint32_t count = 0;
    for (;;) {
        count++;
        ESP_LOGI(TAG, "Heartbeat : %" PRIu32, count);
        vTaskDelay(pdMS_TO_TICKS(5000));
    }
}

/* ── Application entry point ─────────────────────────────────────────────── */

void app_main(void)
{
    printf("\n========================================\n");
    printf("   VORTEX ONE — VOICE AGENT HANDHELD\n");
    printf("========================================\n\n");

    init_nvs();
    report_boot_info();

    s_state_mux = xSemaphoreCreateMutex();
    s_net_queue = xQueueCreate(4, sizeof(net_job_type_t));

    if (init_display_and_lvgl() != NULL) {
        state_lock();
        s_boot_status.display_ready = true;
        state_unlock();
        vortex_ui_init();
    } else {
        ESP_LOGE(TAG, "Display/LVGL init failed — continuing headless");
    }

    bool mic_ready = (vortex_audio_init() == ESP_OK);
    if (!mic_ready) {
        ESP_LOGW(TAG, "vortex_audio_init failed — buttons will run without mic capture");
    }

    ESP_ERROR_CHECK(vortex_buttons_init());

    state_lock();
    s_boot_status.core_initialized = true;
    state_unlock();
    push_boot_status();

    xTaskCreate(net_worker_task, "vortex_net", 10240, NULL, tskIDLE_PRIORITY + 2, NULL);
    xTaskCreate(app_control_task, "vortex_ctrl", 6144,
                (void *)(uintptr_t)mic_ready, tskIDLE_PRIORITY + 3, NULL);
    xTaskCreate(heartbeat_task, "heartbeat", 3072, NULL, tskIDLE_PRIORITY + 1, NULL);

    enqueue_net_job(NET_JOB_INIT);
    ESP_LOGI(TAG, "Vortex One ready.");
}
