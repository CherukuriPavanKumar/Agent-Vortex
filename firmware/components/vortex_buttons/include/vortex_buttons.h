/*
 * =============================================================================
 * Agent Vortex Handheld (Vortex One) — Physical Button Component
 *
 * Modular, LVGL-independent GPIO input driver for the three control buttons:
 *   - BTN_TALK   (VORTEX_BTN_TALK_PIN   = GPIO 1)  : Push-to-talk
 *   - BTN_ACTION (VORTEX_BTN_ACTION_PIN = GPIO 2)  : Scoped HITL confirmation / Scroll
 *   - BTN_CANCEL (VORTEX_BTN_CANCEL_PIN = GPIO 38) : Priority cancel/interrupt / New Chat
 *
 * Electrical configuration:
 *   - Normally-open momentary switches wired GPIO <-> GND
 *   - Internal pull-ups enabled; active-low logic (LOW = pressed, HIGH = released)
 *   - ~30 ms software debounce (10 ms scan period x 3 consecutive stable samples)
 *   - Non-blocking FreeRTOS queue event delivery
 * =============================================================================
 */

#pragma once

#include <stdbool.h>
#include <stdint.h>
#include "esp_err.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"

#ifdef __cplusplus
extern "C" {
#endif

#define VORTEX_BUTTONS_SCAN_MS        10u
#define VORTEX_BUTTONS_DEBOUNCE_TICKS 3u   /* 3 x 10 ms = 30 ms stable debounce */
#define VORTEX_BUTTONS_QUEUE_LEN      16u

typedef enum {
    VORTEX_BTN_CANCEL = 0, /* Ordered highest priority first */
    VORTEX_BTN_TALK,
    VORTEX_BTN_ACTION,
    VORTEX_BTN_COUNT
} vortex_button_id_t;

typedef enum {
    VORTEX_BTN_EVT_PRESSED = 0,
    VORTEX_BTN_EVT_RELEASED,
} vortex_button_event_type_t;

typedef struct {
    vortex_button_id_t         button;
    vortex_button_event_type_t type;
    int64_t                    timestamp_us;
} vortex_button_event_t;

/**
 * @brief Initialize GPIOs (input + internal pull-up), event queue, and debounce task.
 */
esp_err_t vortex_buttons_init(void);

/**
 * @brief Return the FreeRTOS queue receiving debounced vortex_button_event_t items.
 */
QueueHandle_t vortex_buttons_get_queue(void);

/**
 * @brief Non-blocking or timed wait for the next debounced button event.
 */
bool vortex_buttons_receive(vortex_button_event_t *out_evt, TickType_t ticks_to_wait);

/**
 * @brief Query current debounced pressed state (true = pressed / active-low).
 */
bool vortex_buttons_is_pressed(vortex_button_id_t id);

/**
 * @brief Human-readable button name ("BTN_TALK", "BTN_CANCEL", "BTN_ACTION").
 */
const char *vortex_button_name(vortex_button_id_t id);

#ifdef __cplusplus
}
#endif

