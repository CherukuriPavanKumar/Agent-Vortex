/*
 * =============================================================================
 * Agent Vortex Handheld (Vortex One) — Wi-Fi, Auth, STT & SSE Client (M7/M8)
 * =============================================================================
 */

#include "vortex_net.h"

#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "cJSON.h"
#include "esp_check.h"
#include "esp_event.h"
#include "esp_heap_caps.h"
#include "esp_http_client.h"
#include "esp_log.h"
#include "esp_netif.h"
#include "esp_wifi.h"
#include "freertos/FreeRTOS.h"
#include "freertos/event_groups.h"
#include "nvs.h"
#include "sdkconfig.h"

static const char *TAG = "VORTEX_NET";

#define WIFI_CONNECTED_BIT BIT0
#define WIFI_FAIL_BIT      BIT1
#define MAX_WIFI_RETRIES   10
#define SSE_LINE_CAP       8192
#define APPROVE_RESP_CAP   8192

static EventGroupHandle_t s_wifi_events = NULL;
static int                s_retry_cnt   = 0;
static bool               s_connected   = false;
static bool               s_wifi_inited = false;
static char               s_token[128]  = { 0 };
static volatile bool      s_cancel_req  = false;

static void *alloc_spiram_or_heap(size_t size)
{
    void *p = heap_caps_calloc(1, size, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!p) {
        p = calloc(1, size);
    }
    return p;
}

void vortex_net_request_cancel(void)
{
    s_cancel_req = true;
}

void vortex_net_clear_cancel(void)
{
    s_cancel_req = false;
}

bool vortex_net_was_cancelled(void)
{
    return s_cancel_req;
}

/* ── Wi-Fi STA ───────────────────────────────────────────────────────────── */

static void wifi_event_handler(void *arg, esp_event_base_t base, int32_t id, void *data)
{
    (void)arg;
    if (base == WIFI_EVENT && id == WIFI_EVENT_STA_START) {
        esp_wifi_connect();
    } else if (base == WIFI_EVENT && id == WIFI_EVENT_STA_DISCONNECTED) {
        s_connected = false;
        if (s_retry_cnt < MAX_WIFI_RETRIES) {
            s_retry_cnt++;
            ESP_LOGW(TAG, "Wi-Fi disconnected, retrying (%d/%d)...", s_retry_cnt, MAX_WIFI_RETRIES);
            esp_wifi_connect();
        } else {
            xEventGroupSetBits(s_wifi_events, WIFI_FAIL_BIT);
        }
    } else if (base == IP_EVENT && id == IP_EVENT_STA_GOT_IP) {
        ip_event_got_ip_t *ev = (ip_event_got_ip_t *)data;
        ESP_LOGI(TAG, "Wi-Fi connected! IP=" IPSTR, IP2STR(&ev->ip_info.ip));
        s_retry_cnt = 0;
        s_connected = true;
        xEventGroupSetBits(s_wifi_events, WIFI_CONNECTED_BIT);
    }
}

esp_err_t vortex_net_init_wifi(void)
{
    if (s_connected) {
        return ESP_OK;
    }

    if (!s_wifi_inited) {
        s_wifi_events = xEventGroupCreate();
        ESP_RETURN_ON_FALSE(s_wifi_events != NULL, ESP_ERR_NO_MEM, TAG, "EventGroup alloc failed");

        ESP_RETURN_ON_ERROR(esp_netif_init(), TAG, "netif init");
        ESP_RETURN_ON_ERROR(esp_event_loop_create_default(), TAG, "event loop");
        esp_netif_create_default_wifi_sta();

        wifi_init_config_t cfg = WIFI_INIT_CONFIG_DEFAULT();
        ESP_RETURN_ON_ERROR(esp_wifi_init(&cfg), TAG, "esp_wifi_init");

        ESP_RETURN_ON_ERROR(esp_event_handler_instance_register(
            WIFI_EVENT, ESP_EVENT_ANY_ID, &wifi_event_handler, NULL, NULL), TAG, "reg wifi");
        ESP_RETURN_ON_ERROR(esp_event_handler_instance_register(
            IP_EVENT, IP_EVENT_STA_GOT_IP, &wifi_event_handler, NULL, NULL), TAG, "reg ip");

        wifi_config_t wifi_cfg = { 0 };
        strncpy((char *)wifi_cfg.sta.ssid, CONFIG_VORTEX_WIFI_SSID, sizeof(wifi_cfg.sta.ssid) - 1);
        strncpy((char *)wifi_cfg.sta.password, CONFIG_VORTEX_WIFI_PASS, sizeof(wifi_cfg.sta.password) - 1);
        wifi_cfg.sta.threshold.authmode = WIFI_AUTH_WPA2_PSK;

        ESP_RETURN_ON_ERROR(esp_wifi_set_mode(WIFI_MODE_STA), TAG, "set_mode");
        ESP_RETURN_ON_ERROR(esp_wifi_set_config(WIFI_IF_STA, &wifi_cfg), TAG, "set_config");
        ESP_RETURN_ON_ERROR(esp_wifi_start(), TAG, "wifi_start");
        s_wifi_inited = true;
    } else {
        s_retry_cnt = 0;
        xEventGroupClearBits(s_wifi_events, WIFI_CONNECTED_BIT | WIFI_FAIL_BIT);
        ESP_ERROR_CHECK_WITHOUT_ABORT(esp_wifi_connect());
    }

    ESP_LOGI(TAG, "Connecting to Wi-Fi SSID: %s ...", CONFIG_VORTEX_WIFI_SSID);
    EventBits_t bits = xEventGroupWaitBits(
        s_wifi_events, WIFI_CONNECTED_BIT | WIFI_FAIL_BIT,
        pdFALSE, pdFALSE, pdMS_TO_TICKS(25000));

    if (bits & WIFI_CONNECTED_BIT) {
        return ESP_OK;
    }
    ESP_LOGE(TAG, "Wi-Fi connection failed/timed out");
    return ESP_FAIL;
}

bool vortex_net_is_connected(void)
{
    return s_connected;
}

/* ── HTTP helper ─────────────────────────────────────────────────────────── */

typedef struct {
    char  *buf;
    size_t len;
    size_t cap;
} resp_buf_t;

static esp_err_t http_buf_event(esp_http_client_event_t *evt)
{
    if (s_cancel_req) {
        return ESP_FAIL;
    }
    resp_buf_t *rb = (resp_buf_t *)evt->user_data;
    if (evt->event_id == HTTP_EVENT_ON_DATA && rb && evt->data_len > 0) {
        size_t copy = (rb->len + (size_t)evt->data_len < rb->cap)
                          ? (size_t)evt->data_len
                          : (rb->cap - 1 - rb->len);
        if (copy > 0) {
            memcpy(rb->buf + rb->len, evt->data, copy);
            rb->len += copy;
            rb->buf[rb->len] = '\0';
        }
    }
    return ESP_OK;
}

static void set_auth_header(esp_http_client_handle_t client)
{
    if (s_token[0] != '\0') {
        char hdr[160];
        snprintf(hdr, sizeof(hdr), "Bearer %s", s_token);
        esp_http_client_set_header(client, "Authorization", hdr);
    }
}

/* ── Auth & Conversations ────────────────────────────────────────────────── */

esp_err_t vortex_net_auth(void)
{
    char url[192];
    snprintf(url, sizeof(url), "%s/api/auth", CONFIG_VORTEX_BACKEND_URL);

    char body[160];
    snprintf(body, sizeof(body), "{\"password\":\"%s\"}", CONFIG_VORTEX_BACKEND_PASSWORD);

    char resp[512] = { 0 };
    resp_buf_t rb = { .buf = resp, .len = 0, .cap = sizeof(resp) };

    esp_http_client_config_t cfg = {
        .url           = url,
        .method        = HTTP_METHOD_POST,
        .timeout_ms    = 8000,
        .event_handler = http_buf_event,
        .user_data     = &rb,
    };
    esp_http_client_handle_t client = esp_http_client_init(&cfg);
    esp_http_client_set_header(client, "Content-Type", "application/json");
    esp_http_client_set_post_field(client, body, strlen(body));

    esp_err_t err = esp_http_client_perform(client);
    int status = esp_http_client_get_status_code(client);
    esp_http_client_cleanup(client);

    if (err != ESP_OK || status != 200) {
        ESP_LOGE(TAG, "Auth failed: err=%s status=%d", esp_err_to_name(err), status);
        return ESP_FAIL;
    }

    cJSON *root = cJSON_Parse(resp);
    if (root) {
        cJSON *tok = cJSON_GetObjectItem(root, "token");
        if (cJSON_IsString(tok) && tok->valuestring) {
            strncpy(s_token, tok->valuestring, sizeof(s_token) - 1);
        } else {
            strncpy(s_token, CONFIG_VORTEX_BACKEND_PASSWORD, sizeof(s_token) - 1);
        }
        cJSON_Delete(root);
    }
    ESP_LOGI(TAG, "Authenticated with Agent Vortex backend");
    return ESP_OK;
}

esp_err_t vortex_net_create_conversation(char *out_id, size_t max_len)
{
    char url[192];
    snprintf(url, sizeof(url), "%s/api/conversations", CONFIG_VORTEX_BACKEND_URL);

    char resp[256] = { 0 };
    resp_buf_t rb = { .buf = resp, .len = 0, .cap = sizeof(resp) };

    esp_http_client_config_t cfg = {
        .url           = url,
        .method        = HTTP_METHOD_POST,
        .timeout_ms    = 8000,
        .event_handler = http_buf_event,
        .user_data     = &rb,
    };
    esp_http_client_handle_t client = esp_http_client_init(&cfg);
    set_auth_header(client);

    esp_err_t err = esp_http_client_perform(client);
    int status = esp_http_client_get_status_code(client);
    esp_http_client_cleanup(client);

    if (err != ESP_OK || status != 200) {
        ESP_LOGE(TAG, "Create conversation failed: err=%s status=%d", esp_err_to_name(err), status);
        return ESP_FAIL;
    }

    cJSON *root = cJSON_Parse(resp);
    if (!root) return ESP_FAIL;
    cJSON *id = cJSON_GetObjectItem(root, "id");
    if (!cJSON_IsString(id) || !id->valuestring) {
        cJSON_Delete(root);
        return ESP_FAIL;
    }
    strncpy(out_id, id->valuestring, max_len - 1);
    out_id[max_len - 1] = '\0';
    cJSON_Delete(root);

    ESP_LOGI(TAG, "Created conversation id=%s", out_id);
    return ESP_OK;
}

/* ── WAV Upload & STT ────────────────────────────────────────────────────── */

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

esp_err_t vortex_net_transcribe_wav(const int16_t *pcm16,
                                    size_t sample_count,
                                    char *out_text,
                                    size_t max_len)
{
    ESP_RETURN_ON_FALSE(pcm16 && sample_count > 0 && out_text && max_len > 0,
                        ESP_ERR_INVALID_ARG, TAG, "Invalid STT args");

    uint32_t data_bytes = (uint32_t)(sample_count * sizeof(int16_t));
    uint32_t wav_bytes  = 44u + data_bytes;

    uint8_t *wav = heap_caps_malloc(wav_bytes, MALLOC_CAP_SPIRAM);
    if (!wav) {
        ESP_LOGE(TAG, "PSRAM alloc failed for %u-byte WAV", (unsigned)wav_bytes);
        return ESP_ERR_NO_MEM;
    }

    memcpy(wav + 0,  "RIFF", 4);
    write_le32(wav + 4, 36u + data_bytes);
    memcpy(wav + 8,  "WAVE", 4);
    memcpy(wav + 12, "fmt ", 4);
    write_le32(wav + 16, 16u);
    write_le16(wav + 20, 1u);
    write_le16(wav + 22, 1u);
    write_le32(wav + 24, 16000u);
    write_le32(wav + 28, 32000u);
    write_le16(wav + 32, 2u);
    write_le16(wav + 34, 16u);
    memcpy(wav + 36, "data", 4);
    write_le32(wav + 40, data_bytes);
    memcpy(wav + 44, pcm16, data_bytes);

    char url[192];
    snprintf(url, sizeof(url), "%s/api/audio/transcribe", CONFIG_VORTEX_BACKEND_URL);

    char resp[2048] = { 0 };
    resp_buf_t rb = { .buf = resp, .len = 0, .cap = sizeof(resp) };

    esp_http_client_config_t cfg = {
        .url           = url,
        .method        = HTTP_METHOD_POST,
        .timeout_ms    = 30000,
        .event_handler = http_buf_event,
        .user_data     = &rb,
    };
    esp_http_client_handle_t client = esp_http_client_init(&cfg);
    set_auth_header(client);
    esp_http_client_set_header(client, "Content-Type", "audio/wav");
    esp_http_client_set_post_field(client, (const char *)wav, (int)wav_bytes);

    ESP_LOGI(TAG, "Uploading %" PRIu32 " bytes WAV to /api/audio/transcribe ...", wav_bytes);
    esp_err_t err = esp_http_client_perform(client);
    int status = esp_http_client_get_status_code(client);
    esp_http_client_cleanup(client);
    free(wav);

    if (s_cancel_req) {
        ESP_LOGI(TAG, "STT upload cancelled by user");
        return ESP_ERR_INVALID_STATE;
    }

    if (err != ESP_OK || status != 200) {
        ESP_LOGE(TAG, "STT failed: err=%s status=%d resp=%s", esp_err_to_name(err), status, resp);
        return ESP_FAIL;
    }

    cJSON *root = cJSON_Parse(resp);
    if (!root) return ESP_FAIL;
    cJSON *txt = cJSON_GetObjectItem(root, "text");
    if (!cJSON_IsString(txt) || !txt->valuestring) {
        cJSON_Delete(root);
        return ESP_FAIL;
    }
    strncpy(out_text, txt->valuestring, max_len - 1);
    out_text[max_len - 1] = '\0';
    cJSON_Delete(root);

    ESP_LOGI(TAG, "Transcribed: \"%s\"", out_text);
    return ESP_OK;
}

/* ── SSE Streaming Chat ──────────────────────────────────────────────────── */

typedef struct {
    vortex_sse_cb_t cb;
    void           *user_ctx;
    bool            terminal_emitted;
    char            line[SSE_LINE_CAP];
    size_t          line_len;
} sse_ctx_t;

static void dispatch_sse_line(sse_ctx_t *sc)
{
    if (strncmp(sc->line, "data: ", 6) != 0) {
        return;
    }
    cJSON *root = cJSON_Parse(sc->line + 6);
    if (!root) {
        ESP_LOGW(TAG, "Failed to parse SSE JSON (len=%zu)", sc->line_len);
        return;
    }

    cJSON *type = cJSON_GetObjectItem(root, "type");
    cJSON *content = cJSON_GetObjectItem(root, "content");
    const char *tstr = cJSON_IsString(type) ? type->valuestring : "";
    const char *cstr = cJSON_IsString(content) ? content->valuestring : "";

    if (strcmp(tstr, "token") == 0 && sc->cb) {
        sc->cb(VORTEX_SSE_TOKEN, cstr, sc->user_ctx);
    } else if (strcmp(tstr, "done") == 0 && sc->cb) {
        sc->terminal_emitted = true;
        sc->cb(VORTEX_SSE_DONE, cstr, sc->user_ctx);
    } else if (strcmp(tstr, "interrupt") == 0 && sc->cb) {
        sc->terminal_emitted = true;
        sc->cb(VORTEX_SSE_INTERRUPT, sc->line + 6, sc->user_ctx);
    } else if (strcmp(tstr, "error") == 0 && sc->cb) {
        sc->terminal_emitted = true;
        sc->cb(VORTEX_SSE_ERROR, cstr, sc->user_ctx);
    }
    cJSON_Delete(root);
}

static esp_err_t sse_http_event(esp_http_client_event_t *evt)
{
    if (s_cancel_req) {
        return ESP_FAIL;
    }
    sse_ctx_t *sc = (sse_ctx_t *)evt->user_data;
    if (evt->event_id != HTTP_EVENT_ON_DATA || !sc || evt->data_len <= 0) {
        return ESP_OK;
    }

    const char *p = (const char *)evt->data;
    for (int i = 0; i < evt->data_len; i++) {
        char ch = p[i];
        if (ch == '\r') continue;
        if (ch == '\n') {
            sc->line[sc->line_len] = '\0';
            if (sc->line_len > 0) {
                dispatch_sse_line(sc);
                sc->line_len = 0;
            }
        } else if (sc->line_len < sizeof(sc->line) - 1) {
            sc->line[sc->line_len++] = ch;
        }
    }
    return ESP_OK;
}

esp_err_t vortex_net_chat_stream(const char *convo_id,
                                 const char *message,
                                 vortex_sse_cb_t cb,
                                 void *user_ctx)
{
    char url[256];
    snprintf(url, sizeof(url), "%s/api/chat/%s/stream", CONFIG_VORTEX_BACKEND_URL, convo_id);

    cJSON *req = cJSON_CreateObject();
    cJSON_AddStringToObject(req, "message", message);
    char *body = cJSON_PrintUnformatted(req);
    cJSON_Delete(req);
    if (!body) return ESP_ERR_NO_MEM;

    sse_ctx_t *sc = alloc_spiram_or_heap(sizeof(sse_ctx_t));
    if (!sc) {
        free(body);
        return ESP_ERR_NO_MEM;
    }
    sc->cb       = cb;
    sc->user_ctx = user_ctx;

    esp_http_client_config_t cfg = {
        .url           = url,
        .method        = HTTP_METHOD_POST,
        .timeout_ms    = 90000,
        .event_handler = sse_http_event,
        .user_data     = sc,
    };
    esp_http_client_handle_t client = esp_http_client_init(&cfg);
    set_auth_header(client);
    esp_http_client_set_header(client, "Content-Type", "application/json");
    esp_http_client_set_post_field(client, body, strlen(body));

    esp_err_t err = esp_http_client_perform(client);
    int status = esp_http_client_get_status_code(client);
    esp_http_client_cleanup(client);

    if (!s_cancel_req && sc->line_len > 0) {
        sc->line[sc->line_len] = '\0';
        dispatch_sse_line(sc);
    }

    bool emitted = sc->terminal_emitted;
    free(sc);
    free(body);

    if (s_cancel_req) {
        ESP_LOGI(TAG, "Chat stream aborted by user");
        return ESP_ERR_INVALID_STATE;
    }

    if (err != ESP_OK || status != 200) {
        ESP_LOGE(TAG, "Chat stream failed: err=%s status=%d", esp_err_to_name(err), status);
        if (!emitted && cb) {
            char msg[96];
            snprintf(msg, sizeof(msg), "Stream failed (%s, HTTP %d)", esp_err_to_name(err), status);
            cb(VORTEX_SSE_ERROR, msg, user_ctx);
        }
        return ESP_FAIL;
    }

    return ESP_OK;
}

/* ── HITL Approval & Result Dispatch ─────────────────────────────────────── */

esp_err_t vortex_net_approve(const char *convo_id,
                             bool approved,
                             vortex_sse_cb_t cb,
                             void *user_ctx)
{
    char url[256];
    snprintf(url, sizeof(url), "%s/api/approve/%s", CONFIG_VORTEX_BACKEND_URL, convo_id);

    const char *body = approved ? "{\"approved\":true}" : "{\"approved\":false}";
    char *resp = alloc_spiram_or_heap(APPROVE_RESP_CAP);
    if (!resp) return ESP_ERR_NO_MEM;

    resp_buf_t rb = { .buf = resp, .len = 0, .cap = APPROVE_RESP_CAP };

    esp_http_client_config_t cfg = {
        .url           = url,
        .method        = HTTP_METHOD_POST,
        .timeout_ms    = 90000,
        .event_handler = http_buf_event,
        .user_data     = &rb,
    };
    esp_http_client_handle_t client = esp_http_client_init(&cfg);
    set_auth_header(client);
    esp_http_client_set_header(client, "Content-Type", "application/json");
    esp_http_client_set_post_field(client, body, strlen(body));

    esp_err_t err = esp_http_client_perform(client);
    int status = esp_http_client_get_status_code(client);
    esp_http_client_cleanup(client);

    ESP_LOGI(TAG, "HITL approve=%s -> err=%s status=%d len=%zu",
             approved ? "true" : "false", esp_err_to_name(err), status, rb.len);

    if (s_cancel_req) {
        free(resp);
        return ESP_ERR_INVALID_STATE;
    }

    if (err != ESP_OK || status != 200) {
        ESP_LOGE(TAG, "HITL approve failed: resp=%s", resp);
        if (cb) {
            char msg[128];
            snprintf(msg, sizeof(msg), "Approval failed (%s, HTTP %d)", esp_err_to_name(err), status);
            cb(VORTEX_SSE_ERROR, msg, user_ctx);
        }
        free(resp);
        return ESP_FAIL;
    }

    cJSON *root = cJSON_Parse(resp);
    if (!root) {
        if (cb) cb(VORTEX_SSE_ERROR, "Invalid JSON from /api/approve", user_ctx);
        free(resp);
        return ESP_FAIL;
    }

    cJSON *st = cJSON_GetObjectItem(root, "status");
    const char *st_str = cJSON_IsString(st) ? st->valuestring : "";

    if (strcmp(st_str, "interrupt") == 0) {
        ESP_LOGW(TAG, "HITL resume triggered nested interrupt: %s", resp);
        if (cb) cb(VORTEX_SSE_INTERRUPT, resp, user_ctx);
    } else if (strcmp(st_str, "error") == 0) {
        cJSON *er = cJSON_GetObjectItem(root, "error");
        const char *er_str = (cJSON_IsString(er) && er->valuestring[0]) ? er->valuestring : "Backend error";
        ESP_LOGE(TAG, "HITL resume error: %s", er_str);
        if (cb) cb(VORTEX_SSE_ERROR, er_str, user_ctx);
    } else {
        cJSON *msg = cJSON_GetObjectItem(root, "message");
        const char *mstr = (cJSON_IsString(msg) && msg->valuestring) ? msg->valuestring : "";
        if (mstr[0] != '\0') {
            ESP_LOGI(TAG, "HITL resume reply: %s", mstr);
            if (cb) cb(VORTEX_SSE_DONE, mstr, user_ctx);
        } else {
            ESP_LOGW(TAG, "HITL resume returned empty message (raw=%s)", resp);
            if (cb) {
                cb(VORTEX_SSE_DONE,
                   approved ? "Completed (backend returned empty reply — try CXL for New Chat)."
                            : "Action cancelled.",
                   user_ctx);
            }
        }
    }

    cJSON_Delete(root);
    free(resp);
    return ESP_OK;
}
