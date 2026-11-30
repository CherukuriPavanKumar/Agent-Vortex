/*
 * =============================================================================
 * Agent Vortex Handheld (Vortex One) — Wi-Fi, Auth, STT & SSE Client (M7/M8)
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

typedef enum {
    VORTEX_SSE_TOKEN = 0,
    VORTEX_SSE_DONE,
    VORTEX_SSE_INTERRUPT,
    VORTEX_SSE_ERROR,
} vortex_sse_type_t;

typedef void (*vortex_sse_cb_t)(vortex_sse_type_t type, const char *text, void *user_ctx);

esp_err_t vortex_net_init_wifi(void);
bool      vortex_net_is_connected(void);

esp_err_t vortex_net_auth(void);
esp_err_t vortex_net_create_conversation(char *out_id, size_t max_len);

esp_err_t vortex_net_transcribe_wav(const int16_t *pcm16,
                                    size_t sample_count,
                                    char *out_text,
                                    size_t max_len);

esp_err_t vortex_net_chat_stream(const char *convo_id,
                                 const char *message,
                                 vortex_sse_cb_t cb,
                                 void *user_ctx);

esp_err_t vortex_net_approve(const char *convo_id,
                             bool approved,
                             vortex_sse_cb_t cb,
                             void *user_ctx);

void      vortex_net_request_cancel(void);
void      vortex_net_clear_cancel(void);
bool      vortex_net_was_cancelled(void);

#ifdef __cplusplus
}
#endif
