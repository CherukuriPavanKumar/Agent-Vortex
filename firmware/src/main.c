/*
 * =============================================================================
 * Agent Vortex Handheld (Vortex One) — M8 Complete Voice, Cancel & HITL
 * Firmware
 *
 * Target:    ESP32-S3-N16R8 (16 MB Flash, 8 MB OPI PSRAM)
 * Framework: ESP-IDF 6.1.0 (native)
 *
 * Components:
 *   - M2/M3: ILI9341 SPI2 display + LVGL 8.3.11 (180 deg rotated)
 *   - M5:    vortex_buttons (BTN_TALK=G1, BTN_CANCEL=G2, BTN_ACTION=G38)
 *   - M6:    vortex_audio (INMP441 I2S0 RX, 16 kHz PCM16 bounded PSRAM buffer)
 *   - M7/M8: vortex_net (Wi-Fi STA, Auth, WAV STT, cancellable SSE, HITL
 * approve)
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
#include "vortex_net.h"

#define LCD_LVGL_BUF_LINES 40
#define HITL_TTL_US (60LL * 1000LL * 1000LL) /* 60 s HITL approval window */
#define STREAM_UI_MIN_US                                                       \
  (80LL * 1000LL) /* Throttle LVGL redraws during tokens */

static const char *TAG = "VORTEX_M8";

/* Minimal MIPI-DCS NORON override required for this 2.4" panel */
static const ili9341_lcd_init_cmd_t s_lcd_init_cmds[] = {
    {0x13, NULL, 0, 0},
};

/* LVGL widget handles */
static lv_obj_t *s_net_badge_lbl = NULL;
static lv_obj_t *s_pill[VORTEX_BTN_COUNT] = {NULL};
static lv_obj_t *s_pill_lbl[VORTEX_BTN_COUNT] = {NULL};
static lv_obj_t *s_prompt_lbl = NULL;
static lv_obj_t *s_state_lbl = NULL;
static lv_obj_t *s_reply_box = NULL;
static lv_obj_t *s_detail_lbl = NULL;
static lv_obj_t *s_hitl_lbl = NULL;
static lv_obj_t *s_heartbeat_lbl = NULL;

/* Shared application state protected by s_state_mux */
static SemaphoreHandle_t s_state_mux = NULL;
static uint32_t s_press_cnt[VORTEX_BTN_COUNT] = {0};
static bool s_recording_active = false;
static bool s_cancel_override = false;
static bool s_net_ready = false;
static bool s_net_busy = false;
static uint32_t s_pending_hitl_id = 0;
static uint32_t s_next_hitl_id = 0;
static int64_t s_pending_hitl_exp_us = 0;
static char s_convo_id[64] = {0};

/* Stream accumulation buffer (owned by net_worker_task) */
static char s_sse_reply[4096] = {0};
static size_t s_sse_reply_len = 0;
static int64_t s_last_stream_ui_us = 0;

/* Network job queue */
typedef enum {
  NET_JOB_INIT = 0,
  NET_JOB_PTT,
  NET_JOB_APPROVE_YES,
  NET_JOB_APPROVE_NO,
  NET_JOB_NEW_CHAT,
} net_job_type_t;

static QueueHandle_t s_net_queue = NULL;

static void ui_set_card(uint32_t state_color, const char *state,
                        const char *detail, uint32_t hitl_color,
                        const char *hitl, bool scroll_bottom);
static bool ui_scroll_reply_next(void);
static void ui_set_prompt(const char *prompt_text);
static void ui_set_net_badge(uint32_t color, const char *text);

/* ── Helpers ─────────────────────────────────────────────────────────────── */

static void state_lock(void) {
  if (s_state_mux)
    xSemaphoreTake(s_state_mux, portMAX_DELAY);
}

static void state_unlock(void) {
  if (s_state_mux)
    xSemaphoreGive(s_state_mux);
}

static void format_hitl_prompt(const char *json_str, char *out, size_t cap) {
  cJSON *root = json_str ? cJSON_Parse(json_str) : NULL;
  if (!root) {
    snprintf(out, cap,
             "Approval required by Agent Vortex.\n\n"
             "ACT (G38): Approve\n"
             "CXL (G2):  Deny");
    return;
  }

  char risk_upper[16] = "MEDIUM";
  cJSON *risk = cJSON_GetObjectItem(root, "risk_level");
  if (cJSON_IsString(risk) && risk->valuestring[0]) {
    size_t i = 0;
    for (; i < sizeof(risk_upper) - 1 && risk->valuestring[i]; i++) {
      risk_upper[i] = (char)toupper((unsigned char)risk->valuestring[i]);
    }
    risk_upper[i] = '\0';
  }

  size_t pos = 0;
  pos += (size_t)snprintf(out + pos, cap - pos, "Risk: %s", risk_upper);

  cJSON *tools = cJSON_GetObjectItem(root, "planned_tools");
  if (cJSON_IsArray(tools) && cJSON_GetArraySize(tools) > 0 && pos < cap - 16) {
    pos += (size_t)snprintf(out + pos, cap - pos, "\nTool: ");
    int n = cJSON_GetArraySize(tools);
    for (int i = 0; i < n && pos < cap - 8; i++) {
      cJSON *item = cJSON_GetArrayItem(tools, i);
      if (cJSON_IsString(item) && item->valuestring) {
        pos += (size_t)snprintf(out + pos, cap - pos, "%s%s",
                                (i > 0) ? ", " : "", item->valuestring);
      }
    }
  }

  cJSON *plan = cJSON_GetObjectItem(root, "plan");
  if (cJSON_IsArray(plan) && cJSON_GetArraySize(plan) > 0 && pos < cap - 24) {
    int n = cJSON_GetArraySize(plan);
    for (int i = 0; i < n && pos < cap - 48; i++) {
      cJSON *step = cJSON_GetArrayItem(plan, i);
      if (cJSON_IsString(step) && step->valuestring) {
        pos += (size_t)snprintf(out + pos, cap - pos, "\n%d. %s", i + 1,
                                step->valuestring);
      }
    }
  }

  if (pos < cap - 42) {
    snprintf(out + pos, cap - pos, "\n\n[ACT G38] Approve   [CXL G2] Deny");
  }
  cJSON_Delete(root);
}

static void on_sse_event(vortex_sse_type_t type, const char *text,
                         void *user_ctx) {
  (void)user_ctx;

  if (type == VORTEX_SSE_TOKEN && text) {
    size_t tlen = strlen(text);
    if (s_sse_reply_len + tlen < sizeof(s_sse_reply) - 1) {
      memcpy(s_sse_reply + s_sse_reply_len, text, tlen);
      s_sse_reply_len += tlen;
      s_sse_reply[s_sse_reply_len] = '\0';
    }
    int64_t now = esp_timer_get_time();
    if (now - s_last_stream_ui_us >= STREAM_UI_MIN_US) {
      s_last_stream_ui_us = now;
      ui_set_card(0x60A5FA, "Streaming...", s_sse_reply, 0x9CA3AF,
                  "CXL (G2) to abort", true);
    }
  } else if (type == VORTEX_SSE_DONE) {
    const char *final_txt =
        (text && text[0]) ? text : (s_sse_reply[0] ? s_sse_reply : "Done.");
    ESP_LOGI(TAG, "AI DONE: %s", final_txt);
    ui_set_card(0x22C55E, "Vortex Reply", final_txt, 0x9CA3AF,
                "Hold TALK | CXL New Chat", false);
  } else if (type == VORTEX_SSE_INTERRUPT) {
    state_lock();
    s_pending_hitl_id = ++s_next_hitl_id;
    s_pending_hitl_exp_us = esp_timer_get_time() + HITL_TTL_US;
    uint32_t hitl_id = s_pending_hitl_id;
    state_unlock();

    ESP_LOGW(TAG, "HITL Interrupt #%" PRIu32 ": %s", hitl_id, text ? text : "");
    char card_txt[512];
    format_hitl_prompt(text, card_txt, sizeof(card_txt));
    ui_set_card(0xF59E0B, "HITL Approval", card_txt, 0xF59E0B,
                "Press ACT (G38) or CXL (G2)", false);
  } else if (type == VORTEX_SSE_ERROR) {
    const char *err_txt = (text && text[0]) ? text : "Unknown backend error";
    ESP_LOGE(TAG, "Backend Error: %s", err_txt);
    ui_set_card(0xEF4444, "Error", err_txt, 0x9CA3AF,
                "Hold TALK | CXL New Chat", false);
  }
}

/* ── Boot & NVS ─────────────────────────────────────────────────────────────
 */

static void init_nvs(void) {
  esp_err_t err = nvs_flash_init();
  if (err == ESP_ERR_NVS_NO_FREE_PAGES ||
      err == ESP_ERR_NVS_NEW_VERSION_FOUND) {
    ESP_ERROR_CHECK(nvs_flash_erase());
    err = nvs_flash_init();
  }
  ESP_ERROR_CHECK(err);
}

static void report_boot_info(void) {
  esp_chip_info_t chip;
  esp_chip_info(&chip);
  uint32_t flash_bytes = 0;
  esp_flash_get_size(NULL, &flash_bytes);

  ESP_LOGI(TAG,
           "ESP-IDF: %s | ESP32-S3 (%d cores, rev v%d.%d) | Flash: %" PRIu32
           " MB",
           esp_get_idf_version(), chip.cores, chip.revision / 100,
           chip.revision % 100, flash_bytes / (1024u * 1024u));
  ESP_LOGI(TAG, "Heap   : internal=%zu B | PSRAM=%zu B free / %zu B total",
           heap_caps_get_free_size(MALLOC_CAP_INTERNAL),
           heap_caps_get_free_size(MALLOC_CAP_SPIRAM),
           heap_caps_get_total_size(MALLOC_CAP_SPIRAM));
}

/* ── Display + LVGL initialisation ───────────────────────────────────────── */

static lv_disp_t *init_display_and_lvgl(void) {
  spi_bus_config_t disp_bus = {
      .mosi_io_num = VORTEX_LCD_PIN_MOSI,
      .miso_io_num = VORTEX_LCD_PIN_MISO,
      .sclk_io_num = VORTEX_LCD_PIN_SCK,
      .quadwp_io_num = -1,
      .quadhd_io_num = -1,
  };
  ESP_ERROR_CHECK(spi_bus_initialize((spi_host_device_t)VORTEX_LCD_SPI_HOST_ID,
                                     &disp_bus, SPI_DMA_CH_AUTO));

  esp_lcd_panel_io_handle_t io_handle = NULL;
  esp_lcd_panel_io_spi_config_t io_cfg = {
      .dc_gpio_num = VORTEX_LCD_PIN_DC,
      .cs_gpio_num = VORTEX_LCD_PIN_CS,
      .pclk_hz = VORTEX_LCD_SPI_HZ,
      .lcd_cmd_bits = 8,
      .lcd_param_bits = 8,
      .spi_mode = 0,
      .trans_queue_depth = 10,
  };
  ESP_ERROR_CHECK(esp_lcd_new_panel_io_spi(
      (esp_lcd_spi_bus_handle_t)VORTEX_LCD_SPI_HOST_ID, &io_cfg, &io_handle));

  ili9341_vendor_config_t vendor_cfg = {
      .init_cmds = s_lcd_init_cmds,
      .init_cmds_size = sizeof(s_lcd_init_cmds) / sizeof(s_lcd_init_cmds[0]),
  };
  esp_lcd_panel_handle_t panel = NULL;
  esp_lcd_panel_dev_config_t panel_cfg = {
      .reset_gpio_num = VORTEX_LCD_PIN_RST,
      .rgb_ele_order = LCD_RGB_ELEMENT_ORDER_RGB,
      .bits_per_pixel = 16,
      .vendor_config = &vendor_cfg,
  };
  ESP_ERROR_CHECK(esp_lcd_new_panel_ili9341(io_handle, &panel_cfg, &panel));
  ESP_ERROR_CHECK(esp_lcd_panel_reset(panel));
  ESP_ERROR_CHECK(esp_lcd_panel_init(panel));
  ESP_ERROR_CHECK(esp_lcd_panel_set_gap(panel, 0, 0));
  ESP_ERROR_CHECK(esp_lcd_panel_disp_on_off(panel, true));

  uint8_t madctl = 0x00;
  esp_lcd_panel_io_tx_param(io_handle, 0x36, &madctl, 1);

  const lvgl_port_cfg_t lvgl_cfg = ESP_LVGL_PORT_INIT_CONFIG();
  ESP_ERROR_CHECK(lvgl_port_init(&lvgl_cfg));

  const lvgl_port_display_cfg_t disp_cfg = {
      .io_handle = io_handle,
      .panel_handle = panel,
      .buffer_size = VORTEX_LCD_H_RES * LCD_LVGL_BUF_LINES,
      .double_buffer = true,
      .hres = VORTEX_LCD_V_RES,
      .vres = VORTEX_LCD_H_RES,
      .monochrome = false,
      .rotation = {.swap_xy = true,
                   .mirror_x = true,
                   .mirror_y = false}, /* 90 deg ACW from 180 */
      .flags = {.buff_dma = true, .buff_spiram = false},
  };
  lv_disp_t *disp = lvgl_port_add_disp(&disp_cfg);
  ESP_LOGI(TAG, "TFT display + LVGL ready (%dx%d)", VORTEX_LCD_H_RES,
           VORTEX_LCD_V_RES);
  return disp;
}

/* ── UI construction & updates ───────────────────────────────────────────── */

static lv_obj_t *s_face_cont = NULL;
static lv_obj_t *s_eye_l = NULL;
static lv_obj_t *s_eye_r = NULL;
static lv_obj_t *s_listen_cont = NULL;

static void blink_timer_cb(lv_timer_t *t) {
  (void)t;
  if (!s_eye_l || !s_eye_r || lv_obj_has_flag(s_face_cont, LV_OBJ_FLAG_HIDDEN))
    return;
  static bool closed = false;
  closed = !closed;
  lv_obj_set_height(s_eye_l, closed ? 4 : 26);
  lv_obj_set_height(s_eye_r, closed ? 4 : 26);
  lv_timer_set_period(t, closed ? 140 : 2800);
}

static void create_vortex_ui(void) {
  if (!lvgl_port_lock(0))
    return;

  lv_obj_t *scr = lv_scr_act();
  lv_obj_set_style_bg_color(scr, lv_color_hex(0xFFFFFF), LV_PART_MAIN);
  lv_obj_set_style_bg_opa(scr, LV_OPA_COVER, LV_PART_MAIN);
  lv_obj_clear_flag(scr, LV_OBJ_FLAG_SCROLLABLE);

  /* Red transcript label at top */
  s_prompt_lbl = lv_label_create(scr);
  lv_obj_set_pos(s_prompt_lbl, 12, 8);
  lv_obj_set_width(s_prompt_lbl, 296);
  lv_label_set_long_mode(s_prompt_lbl, LV_LABEL_LONG_WRAP);
  lv_label_set_text(s_prompt_lbl, "");
  lv_obj_set_style_text_font(s_prompt_lbl, &lv_font_montserrat_14, 0);
  lv_obj_set_style_text_color(s_prompt_lbl, lv_color_hex(0xDC2626), 0);

  /* Full-height scrollable response area */
  s_reply_box = lv_obj_create(scr);
  lv_obj_set_size(s_reply_box, 300, 192);
  lv_obj_set_pos(s_reply_box, 10, 40);
  lv_obj_set_style_bg_opa(s_reply_box, LV_OPA_TRANSP, 0);
  lv_obj_set_style_border_width(s_reply_box, 0, 0);
  lv_obj_set_style_pad_all(s_reply_box, 4, 0);
  lv_obj_set_scrollbar_mode(s_reply_box, LV_SCROLLBAR_MODE_AUTO);

  s_detail_lbl = lv_label_create(s_reply_box);
  lv_obj_set_width(s_detail_lbl, 288);
  lv_label_set_long_mode(s_detail_lbl, LV_LABEL_LONG_WRAP);
  lv_obj_set_style_text_font(s_detail_lbl, &lv_font_montserrat_16, 0);
  lv_obj_set_style_text_color(s_detail_lbl, lv_color_hex(0x000000), 0);
  lv_obj_set_style_text_opa(s_detail_lbl, LV_OPA_COVER, 0);
  lv_label_set_text(s_detail_lbl, "");

  /* Initial smiley face with blinking eyes */
  s_face_cont = lv_obj_create(scr);
  lv_obj_set_size(s_face_cont, 180, 140);
  lv_obj_center(s_face_cont);
  lv_obj_set_style_bg_opa(s_face_cont, LV_OPA_TRANSP, 0);
  lv_obj_set_style_border_width(s_face_cont, 0, 0);
  lv_obj_clear_flag(s_face_cont, LV_OBJ_FLAG_SCROLLABLE);

  s_eye_l = lv_obj_create(s_face_cont);
  lv_obj_set_size(s_eye_l, 18, 26);
  lv_obj_set_pos(s_eye_l, 42, 24);
  lv_obj_set_style_bg_color(s_eye_l, lv_color_hex(0x111827), 0);
  lv_obj_set_style_border_width(s_eye_l, 0, 0);
  lv_obj_set_style_radius(s_eye_l, 9, 0);

  s_eye_r = lv_obj_create(s_face_cont);
  lv_obj_set_size(s_eye_r, 18, 26);
  lv_obj_set_pos(s_eye_r, 116, 24);
  lv_obj_set_style_bg_color(s_eye_r, lv_color_hex(0x111827), 0);
  lv_obj_set_style_border_width(s_eye_r, 0, 0);
  lv_obj_set_style_radius(s_eye_r, 9, 0);

  lv_obj_t *mouth = lv_arc_create(s_face_cont);
  lv_obj_set_size(mouth, 72, 48);
  lv_obj_set_pos(mouth, 52, 58);
  lv_arc_set_bg_angles(mouth, 20, 160);
  lv_arc_set_angles(mouth, 0, 0);
  lv_obj_remove_style(mouth, NULL, LV_PART_KNOB);
  lv_obj_set_style_arc_color(mouth, lv_color_hex(0x111827), LV_PART_MAIN);
  lv_obj_set_style_arc_width(mouth, 5, LV_PART_MAIN);

  lv_timer_create(blink_timer_cb, 2800, NULL);

  /* Big vector ear + sound-wave icon (shown while holding TALK) */
  s_listen_cont = lv_obj_create(scr);
  lv_obj_set_size(s_listen_cont, 180, 140);
  lv_obj_center(s_listen_cont);
  lv_obj_set_style_bg_opa(s_listen_cont, LV_OPA_TRANSP, 0);
  lv_obj_set_style_border_width(s_listen_cont, 0, 0);
  lv_obj_clear_flag(s_listen_cont, LV_OBJ_FLAG_SCROLLABLE);
  lv_obj_add_flag(s_listen_cont, LV_OBJ_FLAG_HIDDEN);

  lv_obj_t *ear = lv_arc_create(s_listen_cont);
  lv_obj_set_size(ear, 64, 88);
  lv_obj_set_pos(ear, 34, 24);
  lv_arc_set_bg_angles(ear, 210, 110);
  lv_arc_set_angles(ear, 0, 0);
  lv_obj_remove_style(ear, NULL, LV_PART_KNOB);
  lv_obj_set_style_arc_color(ear, lv_color_hex(0xDC2626), LV_PART_MAIN);
  lv_obj_set_style_arc_width(ear, 6, LV_PART_MAIN);

  lv_obj_t *w1 = lv_arc_create(s_listen_cont);
  lv_obj_set_size(w1, 44, 60);
  lv_obj_set_pos(w1, 92, 38);
  lv_arc_set_bg_angles(w1, 315, 45);
  lv_arc_set_angles(w1, 0, 0);
  lv_obj_remove_style(w1, NULL, LV_PART_KNOB);
  lv_obj_set_style_arc_color(w1, lv_color_hex(0xDC2626), LV_PART_MAIN);
  lv_obj_set_style_arc_width(w1, 5, LV_PART_MAIN);

  lv_obj_t *w2 = lv_arc_create(s_listen_cont);
  lv_obj_set_size(w2, 68, 92);
  lv_obj_set_pos(w2, 92, 22);
  lv_arc_set_bg_angles(w2, 315, 45);
  lv_arc_set_angles(w2, 0, 0);
  lv_obj_remove_style(w2, NULL, LV_PART_KNOB);
  lv_obj_set_style_arc_color(w2, lv_color_hex(0xDC2626), LV_PART_MAIN);
  lv_obj_set_style_arc_width(w2, 5, LV_PART_MAIN);
  lv_obj_set_style_text_font(s_detail_lbl, &lv_font_montserrat_12, 0);
  lv_obj_set_style_text_color(s_detail_lbl, lv_color_hex(0xE5E7EB), 0);
  lv_obj_set_style_text_line_space(s_detail_lbl, 3, 0);

  s_hitl_lbl = lv_label_create(scr);
  lv_obj_add_flag(s_hitl_lbl, LV_OBJ_FLAG_HIDDEN);
  lv_label_set_text(s_hitl_lbl, "Please wait...");
  lv_obj_set_style_text_font(s_hitl_lbl, &lv_font_montserrat_12, 0);
  lv_obj_set_style_text_color(s_hitl_lbl, lv_color_hex(0x9CA3AF), 0);
  lv_obj_align(s_hitl_lbl, LV_ALIGN_BOTTOM_LEFT, 0, 0);

  /* Footer spinner + heartbeat */
  lv_obj_t *spinner = lv_spinner_create(scr, 1200, 60);
  lv_obj_set_size(spinner, 18, 18);
  lv_obj_align(spinner, LV_ALIGN_BOTTOM_LEFT, 12, -6);
  lv_obj_set_style_arc_color(spinner, lv_color_hex(0x2D3340), LV_PART_MAIN);
  lv_obj_set_style_arc_color(spinner, lv_color_hex(0x22C55E),
                             LV_PART_INDICATOR);
  lv_obj_set_style_arc_width(spinner, 3, LV_PART_MAIN);
  lv_obj_set_style_arc_width(spinner, 3, LV_PART_INDICATOR);

  s_heartbeat_lbl = lv_label_create(scr);
  lv_label_set_text(s_heartbeat_lbl, "Vortex M8  |  HB: 0");
  lv_obj_set_style_text_font(s_heartbeat_lbl, &lv_font_montserrat_12, 0);
  lv_obj_set_style_text_color(s_heartbeat_lbl, lv_color_hex(0x9CA3AF), 0);
  lv_obj_align(s_heartbeat_lbl, LV_ALIGN_BOTTOM_LEFT, 38, -8);

  lvgl_port_unlock();
}

static void ui_set_net_badge(uint32_t color, const char *text) {
  if (!s_net_badge_lbl || !lvgl_port_lock(50))
    return;
  lv_obj_set_style_text_color(s_net_badge_lbl, lv_color_hex(color), 0);
  lv_label_set_text(s_net_badge_lbl, text);
  lvgl_port_unlock();
}

static void ui_update_pill(vortex_button_id_t id, bool pressed, uint32_t cnt) {
  if (!s_pill[id] || !lvgl_port_lock(50))
    return;

  uint32_t bg = 0x1B1F27;
  uint32_t border = 0x374151;
  if (pressed) {
    if (id == VORTEX_BTN_TALK) {
      bg = 0x1E3A8A;
      border = 0x60A5FA;
    } else if (id == VORTEX_BTN_CANCEL) {
      bg = 0x7F1D1D;
      border = 0xEF4444;
    } else {
      bg = 0x14532D;
      border = 0x22C55E;
    }
  }
  lv_obj_set_style_bg_color(s_pill[id], lv_color_hex(bg), 0);
  lv_obj_set_style_border_color(s_pill[id], lv_color_hex(border), 0);

  const char *tag = (id == VORTEX_BTN_TALK)     ? "TALK G1"
                    : (id == VORTEX_BTN_CANCEL) ? "CXL G2"
                                                : "ACT G38";
  lv_label_set_text_fmt(s_pill_lbl[id], "%s\n(%" PRIu32 ")", tag, cnt);

  lvgl_port_unlock();
}

static void ui_set_prompt(const char *prompt_text) {
  if (!s_prompt_lbl || !prompt_text || !lvgl_port_lock(50))
    return;
  lv_label_set_text(s_prompt_lbl, prompt_text);
  lvgl_port_unlock();
}

static void ui_set_card(uint32_t state_color, const char *state,
                        const char *detail, uint32_t hitl_color,
                        const char *hitl, bool scroll_bottom) {
  if (!s_detail_lbl || !lvgl_port_lock(50))
    return;
  if (s_state_lbl) {
    lv_obj_set_style_text_color(s_state_lbl, lv_color_hex(state_color), 0);
    lv_label_set_text(s_state_lbl, state);
  }

  if (s_face_cont && s_listen_cont) {
    if (strstr(state, "Record") != NULL || strstr(state, "Listen") != NULL) {
      lv_obj_add_flag(s_face_cont, LV_OBJ_FLAG_HIDDEN);
      lv_obj_clear_flag(s_listen_cont, LV_OBJ_FLAG_HIDDEN);
      detail = "";
    } else if (strcmp(state, "Vortex Ready") == 0 || strcmp(state, "New Chat Ready") == 0) {
      lv_obj_clear_flag(s_face_cont, LV_OBJ_FLAG_HIDDEN);
      lv_obj_add_flag(s_listen_cont, LV_OBJ_FLAG_HIDDEN);
      detail = "";
    } else {
      lv_obj_add_flag(s_face_cont, LV_OBJ_FLAG_HIDDEN);
      lv_obj_add_flag(s_listen_cont, LV_OBJ_FLAG_HIDDEN);
    }
  }

  bool overflows = false;
  if (detail && s_detail_lbl) {
    lv_label_set_text(s_detail_lbl, detail);
    if (s_reply_box) {
      lv_obj_update_layout(s_reply_box);
      lv_obj_scroll_to_y(s_reply_box, scroll_bottom ? LV_COORD_MAX : 0,
                         LV_ANIM_OFF);
      overflows = (!scroll_bottom && lv_obj_get_scroll_bottom(s_reply_box) > 2);
    }
  }
  if (hitl && s_hitl_lbl) {
    if (overflows && strcmp(hitl, "Hold TALK | CXL New Chat") == 0) {
      lv_obj_set_style_text_color(s_hitl_lbl, lv_color_hex(0x60A5FA), 0);
      lv_label_set_text(s_hitl_lbl, "ACT: Scroll v | CXL: New Chat");
    } else {
      lv_obj_set_style_text_color(s_hitl_lbl, lv_color_hex(hitl_color), 0);
      lv_label_set_text(s_hitl_lbl, hitl);
    }
  }
  lvgl_port_unlock();
}

static bool ui_scroll_reply_next(void) {
  if (!s_reply_box || !lvgl_port_lock(50))
    return false;

  lv_obj_update_layout(s_reply_box);
  lv_coord_t cur_y = lv_obj_get_scroll_y(s_reply_box);
  lv_coord_t bottom = lv_obj_get_scroll_bottom(s_reply_box);
  lv_coord_t box_h = lv_obj_get_height(s_reply_box);

  if (cur_y <= 0 && bottom <= 2) {
    lvgl_port_unlock();
    return false;
  }

  if (bottom <= 2) {
    /* Reached bottom -> wrap cleanly back to top */
    lv_obj_scroll_to_y(s_reply_box, 0, LV_ANIM_OFF);
    if (s_hitl_lbl) {
      lv_obj_set_style_text_color(s_hitl_lbl, lv_color_hex(0x60A5FA), 0);
      lv_label_set_text(s_hitl_lbl, "ACT: Scroll v | CXL: New Chat");
    }
  } else {
    lv_coord_t step = (box_h > 20) ? (box_h - 18) : box_h;
    lv_coord_t delta = (step < bottom) ? step : bottom;
    lv_coord_t target = cur_y + delta;
    lv_obj_scroll_to_y(s_reply_box, target, LV_ANIM_OFF);
    if (s_hitl_lbl) {
      lv_obj_set_style_text_color(s_hitl_lbl, lv_color_hex(0x60A5FA), 0);
      lv_label_set_text(s_hitl_lbl, (delta >= bottom - 2)
                                        ? "ACT: Top ^    | CXL: New Chat"
                                        : "ACT: More v   | CXL: New Chat");
    }
  }

  lvgl_port_unlock();
  return true;
}

/* ── Async network worker task ───────────────────────────────────────────── */

static void enqueue_net_job(net_job_type_t job) {
  if (s_net_queue) {
    xQueueSend(s_net_queue, &job, pdMS_TO_TICKS(50));
  }
}

static void run_net_init(void) {
  bool wifi_ok = (vortex_net_init_wifi() == ESP_OK);
  bool auth_ok = wifi_ok && (vortex_net_auth() == ESP_OK);
  bool conv_ok = auth_ok && (vortex_net_create_conversation(
                                 s_convo_id, sizeof(s_convo_id)) == ESP_OK);
  bool ok = wifi_ok && auth_ok && conv_ok;

  state_lock();
  s_net_ready = ok;
  state_unlock();

  if (ok) {
    ui_set_net_badge(0x22C55E, "ONLINE");
    ui_set_card(0x22C55E, "Vortex Ready",
                "Wi-Fi & Backend connected!\nHold TALK (G1) and speak.\nPress "
                "CXL (G2) for New Chat.",
                0x22C55E, "Hold TALK | CXL New Chat", false);
  } else if (!wifi_ok) {
    ui_set_net_badge(0xEF4444, "NO WIFI");
    ui_set_card(0xEF4444, "Wi-Fi Error", "Could not connect to Wi-Fi.",
                0x9CA3AF, "Check Wi-Fi", false);
  } else if (!auth_ok) {
    ui_set_net_badge(0xEF4444, "NO AUTH");
    ui_set_card(0xEF4444, "Backend Error",
                "Wi-Fi OK, but backend\nauth failed.", 0x9CA3AF,
                "Check backend", false);
  } else {
    ui_set_net_badge(0xEF4444, "NO CHAT");
    ui_set_card(0xEF4444, "Backend Error",
                "Wi-Fi & auth OK, but could\nnot create conversation.",
                0x9CA3AF, "Check backend", false);
  }
}

static void run_net_ptt(void) {
  size_t pcm_cnt = 0;
  const int16_t *pcm = vortex_audio_get_pcm16(&pcm_cnt);
  if (!pcm || pcm_cnt == 0) {
    ui_set_card(0xEF4444, "Audio Error", "Empty audio buffer.", 0x9CA3AF,
                "Hold TALK to try again", false);
    return;
  }

  ui_set_card(0x60A5FA, "Transcribing...", "Uploading WAV to backend STT...",
              0x9CA3AF, "CXL (G2) to abort", false);

  char transcript[384] = {0};
  esp_err_t stt_err =
      vortex_net_transcribe_wav(pcm, pcm_cnt, transcript, sizeof(transcript));
  if (vortex_net_was_cancelled() || stt_err == ESP_ERR_INVALID_STATE) {
    ui_set_card(0xEF4444, "Cancelled", "Voice request aborted by user.",
                0x9CA3AF, "Hold TALK | CXL New Chat", false);
    return;
  }
  if (stt_err != ESP_OK || transcript[0] == '\0') {
    ui_set_card(0xEF4444, "STT Failed",
                "Could not transcribe speech.\nTry speaking clearly near mic.",
                0x9CA3AF, "Hold TALK to try again", false);
    return;
  }

  char prompt_line[400];
  snprintf(prompt_line, sizeof(prompt_line), "You: %s", transcript);
  ui_set_prompt(prompt_line);

  s_sse_reply[0] = '\0';
  s_sse_reply_len = 0;
  s_last_stream_ui_us = 0;

  ui_set_card(0x60A5FA, "Thinking...", "Waiting for Agent Vortex...", 0x9CA3AF,
              "CXL (G2) to abort", false);

  esp_err_t stream_err =
      vortex_net_chat_stream(s_convo_id, transcript, on_sse_event, NULL);
  if (vortex_net_was_cancelled() || stream_err == ESP_ERR_INVALID_STATE) {
    ui_set_card(0xEF4444, "Cancelled", "Response stream aborted.", 0x9CA3AF,
                "Hold TALK | CXL New Chat", false);
  }
}

static void run_net_approve(bool approved) {
  ui_set_card(
      approved ? 0x60A5FA : 0xF59E0B, approved ? "Executing..." : "Denying...",
      approved ? "Approved! Running action and\nwaiting for Agent Vortex..."
               : "Sending rejection to backend...",
      0x9CA3AF, "Please wait...", false);

  s_sse_reply[0] = '\0';
  s_sse_reply_len = 0;
  esp_err_t err = vortex_net_approve(s_convo_id, approved, on_sse_event, NULL);
  if (vortex_net_was_cancelled() || err == ESP_ERR_INVALID_STATE) {
    ui_set_card(0xEF4444, "Cancelled", "Approval request aborted.", 0x9CA3AF,
                "Hold TALK | CXL New Chat", false);
  }
}

static void run_net_new_chat(void) {
  char new_id[64] = {0};
  ui_set_card(0x60A5FA, "New Chat...", "Creating fresh conversation...",
              0x9CA3AF, "Please wait...", false);

  if (vortex_net_create_conversation(new_id, sizeof(new_id)) == ESP_OK) {
    state_lock();
    strncpy(s_convo_id, new_id, sizeof(s_convo_id) - 1);
    s_convo_id[sizeof(s_convo_id) - 1] = '\0';
    s_pending_hitl_id = 0;
    state_unlock();

    ui_set_prompt("You: (New conversation started)");
    ui_set_card(0x22C55E, "New Chat Ready",
                "Fresh conversation created!\nHold TALK (G1) to ask.", 0x22C55E,
                "Hold TALK | CXL New Chat", false);
  } else {
    ui_set_card(0xEF4444, "Error", "Failed to create new chat.", 0x9CA3AF,
                "Check backend", false);
  }
}

static void net_worker_task(void *pvParameters) {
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

static void handle_cancel(bool mic_ready) {
  if (s_recording_active || vortex_audio_is_recording()) {
    if (mic_ready) {
      vortex_audio_cancel_recording();
    }
    s_recording_active = false;
    s_cancel_override = vortex_buttons_is_pressed(VORTEX_BTN_TALK);
    state_lock();
    s_pending_hitl_id = 0;
    state_unlock();
    ESP_LOGI(TAG, "ACTION: BTN_CANCEL aborted active recording -> IDLE");
    ui_set_card(0xEF4444, "Recording Aborted",
                "Recording cancelled by BTN_CANCEL.\nAudio buffer discarded.",
                0x9CA3AF, "Hold TALK | CXL New Chat", false);
    return;
  }

  state_lock();
  bool busy = s_net_busy;
  bool net_ready = s_net_ready;
  uint32_t hitl_id = s_pending_hitl_id;
  s_pending_hitl_id = 0;
  state_unlock();

  if (busy) {
    ESP_LOGI(TAG,
             "ACTION: BTN_CANCEL requested abort of active network request");
    vortex_net_request_cancel();
    ui_set_card(0xF59E0B, "Cancelling...", "Aborting active request...",
                0x9CA3AF, "Please wait", false);
    return;
  }

  if (hitl_id != 0) {
    ESP_LOGI(TAG, "ACTION: BTN_CANCEL rejected pending HITL #%" PRIu32,
             hitl_id);
    if (net_ready) {
      enqueue_net_job(NET_JOB_APPROVE_NO);
    } else {
      ui_set_card(0xEF4444, "HITL Denied", "Pending action cancelled locally.",
                  0x9CA3AF, "Hold TALK | CXL New Chat", false);
    }
    return;
  }

  if (net_ready) {
    ESP_LOGI(TAG, "ACTION: BTN_CANCEL (idle) -> starting new conversation");
    enqueue_net_job(NET_JOB_NEW_CHAT);
  } else {
    ESP_LOGI(TAG, "ACTION: BTN_CANCEL pressed (offline/init)");
    enqueue_net_job(NET_JOB_INIT);
  }
}

static void handle_talk_press(bool mic_ready) {
  if (vortex_buttons_is_pressed(VORTEX_BTN_CANCEL)) {
    s_cancel_override = true;
    ESP_LOGW(TAG, "BTN_TALK pressed while BTN_CANCEL held — cancelled");
    return;
  }

  state_lock();
  bool busy = s_net_busy;
  state_unlock();
  if (busy) {
    ESP_LOGW(TAG,
             "BTN_TALK ignored — network request active (press CXL to abort)");
    ui_set_card(0xF59E0B, "Busy...",
                "Request still in progress.\nPress CXL (G2) to abort.",
                0x9CA3AF, "CXL (G2) to abort", false);
    return;
  }

  if (s_recording_active || vortex_audio_is_recording()) {
    ESP_LOGW(TAG, "BTN_TALK repeat ignored — recording already active");
    return;
  }

  s_cancel_override = false;
  state_lock();
  s_pending_hitl_id = 0; /* Invalidate previous pending HITL on new PTT */
  state_unlock();

  if (!mic_ready) {
    s_recording_active = true;
    ESP_LOGW(TAG, "BTN_TALK held (mic init unavailable)");
    ui_set_card(0xF59E0B, "Mic Unavailable",
                "BTN_TALK held, but INMP441 init failed.", 0x9CA3AF,
                "Check mic wiring", false);
    return;
  }

  esp_err_t err = vortex_audio_start_recording_ms(VORTEX_AUDIO_MAX_RECORD_MS);
  if (err == ESP_OK) {
    s_recording_active = true;
    ESP_LOGI(TAG, "ACTION: BTN_TALK -> started INMP441 capture (max %u ms)",
             (unsigned)VORTEX_AUDIO_MAX_RECORD_MS);
    ui_set_prompt("You: (Listening...)");
    ui_set_card(0x60A5FA, "Listening...",
                "Speak now while holding TALK.\nRelease to send to Agent "
                "Vortex.\nPress CANCEL (G2) to abort.",
                0x9CA3AF, "Recording audio...", false);
  } else {
    ESP_LOGE(TAG, "Failed to start recording: %s", esp_err_to_name(err));
  }
}

static void handle_talk_release(bool mic_ready) {
  if (s_cancel_override || vortex_buttons_is_pressed(VORTEX_BTN_CANCEL)) {
    s_cancel_override = false;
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
    ui_set_card(0x22C55E, "Idle", "BTN_TALK released.", 0x9CA3AF,
                "Hold TALK | CXL New Chat", false);
    return;
  }

  ESP_ERROR_CHECK_WITHOUT_ABORT(vortex_audio_stop_recording());
  vortex_audio_stats_t st = {0};
  if (vortex_audio_get_stats(&st) != ESP_OK || st.samples_received == 0) {
    ESP_LOGW(TAG, "BTN_TALK released — capture too short (< startup discard)");
    ui_set_prompt("You: (Too short)");
    ui_set_card(0xF59E0B, "Too Short",
                "Hold BTN_TALK > 300 ms to capture\npast mic startup latency.",
                0x9CA3AF, "Hold TALK to try again", false);
    return;
  }

  double rms_dbfs = (st.rms_amplitude > 0.0)
                        ? (20.0 * log10(st.rms_amplitude / 32768.0))
                        : -96.0;
  ESP_LOGI(TAG,
           "ACTION: BTN_TALK finalized -> %" PRIu32 " samples (%" PRIu32
           " ms), RMS=%.1f dBFS, Peak=%" PRIu32,
           st.samples_received, st.duration_ms, rms_dbfs, st.peak_amplitude);

  state_lock();
  bool net_ready = s_net_ready;
  state_unlock();

  if (!net_ready) {
    ui_set_card(0xF59E0B, "Offline",
                "Audio captured in PSRAM,\nbut backend is offline.", 0x9CA3AF,
                "Press CXL (G2) to reconnect", false);
    return;
  }

  enqueue_net_job(NET_JOB_PTT);
}

static void handle_action_press(void) {
  int64_t now = esp_timer_get_time();

  state_lock();
  bool busy = s_net_busy;
  bool net_ready = s_net_ready;
  uint32_t hitl_id = s_pending_hitl_id;
  int64_t exp_us = s_pending_hitl_exp_us;
  if (!busy && hitl_id != 0) {
    s_pending_hitl_id = 0; /* Consume ID atomically */
  }
  state_unlock();

  if (busy || s_recording_active || vortex_audio_is_recording()) {
    ESP_LOGI(TAG, "ACTION: BTN_ACTION ignored — capture or network active");
    return;
  }

  if (hitl_id == 0) {
    if (ui_scroll_reply_next()) {
      ESP_LOGI(TAG, "ACTION: BTN_ACTION scrolled reply viewport");
      return;
    }
    ESP_LOGI(TAG, "ACTION: BTN_ACTION ignored — no pending HITL approval");
    ui_set_card(0x9CA3AF, "ACT Ignored",
                "No pending HITL approval.\nHold TALK (G1) to ask first.",
                0x9CA3AF, "Hold TALK | CXL New Chat", false);
    return;
  }

  if (now > exp_us) {
    ESP_LOGW(TAG,
             "ACTION: BTN_ACTION rejected stale HITL #%" PRIu32 " (expired)",
             hitl_id);
    ui_set_card(0xEF4444, "HITL Expired",
                "Approval timed out after 60 s.\nAsk again with BTN_TALK.",
                0x9CA3AF, "Hold TALK | CXL New Chat", false);
    return;
  }

  ESP_LOGI(TAG, "ACTION: BTN_ACTION CONFIRMED HITL approval id=%" PRIu32,
           hitl_id);
  if (net_ready) {
    enqueue_net_job(NET_JOB_APPROVE_YES);
  } else {
    ui_set_card(0x22C55E, "HITL Approved", "Approved locally (offline).",
                0x22C55E, "Offline", false);
  }
}

static void app_control_task(void *pvParameters) {
  bool mic_ready = (bool)(uintptr_t)pvParameters;
  vortex_button_event_t evt;

  for (;;) {
    if (!vortex_buttons_receive(&evt, pdMS_TO_TICKS(500))) {
      state_lock();
      bool expired = (s_pending_hitl_id != 0 && !s_net_busy &&
                      esp_timer_get_time() > s_pending_hitl_exp_us);
      uint32_t exp_id = s_pending_hitl_id;
      if (expired) {
        s_pending_hitl_id = 0;
      }
      state_unlock();

      if (expired) {
        ESP_LOGI(TAG, "HITL #%" PRIu32 " expired (60 s TTL)", exp_id);
        ui_set_card(0x9CA3AF, "HITL Expired",
                    "Pending HITL approval timed out.", 0x9CA3AF,
                    "Hold TALK | CXL New Chat", false);
      }
      continue;
    }

    if (evt.type == VORTEX_BTN_EVT_PRESSED) {
      s_press_cnt[evt.button]++;
    }

    ESP_LOGI(TAG, "EVENT: %-10s %s (count=%" PRIu32 ", t=%lld ms)",
             vortex_button_name(evt.button),
             (evt.type == VORTEX_BTN_EVT_PRESSED) ? "PRESSED" : "RELEASED",
             s_press_cnt[evt.button], (long long)(evt.timestamp_us / 1000LL));

    ui_update_pill(evt.button, evt.type == VORTEX_BTN_EVT_PRESSED,
                   s_press_cnt[evt.button]);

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
    } else if (evt.button == VORTEX_BTN_ACTION &&
               evt.type == VORTEX_BTN_EVT_PRESSED) {
      handle_action_press();
    }
  }
}

static void heartbeat_task(void *pvParameters) {
  (void)pvParameters;
  uint32_t count = 0;
  for (;;) {
    count++;
    ESP_LOGI(TAG, "Heartbeat : %" PRIu32, count);
    if (s_heartbeat_lbl && lvgl_port_lock(100)) {
      lv_label_set_text_fmt(s_heartbeat_lbl, "Vortex M8  |  HB: %" PRIu32,
                            count);
      lvgl_port_unlock();
    }
    vTaskDelay(pdMS_TO_TICKS(5000));
  }
}

/* ── Application entry point ─────────────────────────────────────────────── */

void app_main(void) {
  printf("\n========================================\n");
  printf("   VORTEX ONE — M8 VOICE & HITL SYSTEM\n");
  printf("========================================\n\n");

  init_nvs();
  report_boot_info();

  s_state_mux = xSemaphoreCreateMutex();
  s_net_queue = xQueueCreate(4, sizeof(net_job_type_t));

  if (init_display_and_lvgl() != NULL) {
    create_vortex_ui();
  } else {
    ESP_LOGE(TAG, "Display/LVGL init failed — continuing headless");
  }

  bool mic_ready = (vortex_audio_init() == ESP_OK);
  if (!mic_ready) {
    ESP_LOGW(TAG,
             "vortex_audio_init failed — buttons will run without mic capture");
  }

  ESP_ERROR_CHECK(vortex_buttons_init());

  xTaskCreate(net_worker_task, "vortex_net", 10240, NULL, tskIDLE_PRIORITY + 2,
              NULL);
  xTaskCreate(app_control_task, "vortex_ctrl", 6144,
              (void *)(uintptr_t)mic_ready, tskIDLE_PRIORITY + 3, NULL);
  xTaskCreate(heartbeat_task, "heartbeat", 3072, NULL, tskIDLE_PRIORITY + 1,
              NULL);

  enqueue_net_job(NET_JOB_INIT);
  ESP_LOGI(TAG, "Vortex One M8 initialized.");
}
