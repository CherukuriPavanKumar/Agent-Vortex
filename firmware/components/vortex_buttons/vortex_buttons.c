/*
 * =============================================================================
 * Agent Vortex Handheld (Vortex One) — Physical Button Component
 * =============================================================================
 */

#include "vortex_buttons.h"
#include "board_pins.h"

#include <string.h>

#include "driver/gpio.h"
#include "esp_check.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/task.h"

static const char *TAG = "VORTEX_BTN";

typedef struct {
    vortex_button_id_t id;
    gpio_num_t         gpio;
    const char        *name;
    bool               stable_pressed;
    bool               last_raw_pressed;
    uint8_t            stable_cnt;
} btn_state_t;

/* Ordered so VORTEX_BTN_CANCEL is always scanned & queued ahead of others */
static btn_state_t s_btns[VORTEX_BTN_COUNT] = {
    { .id = VORTEX_BTN_CANCEL, .gpio = VORTEX_BTN_CANCEL_PIN, .name = "BTN_CANCEL" },
    { .id = VORTEX_BTN_TALK,   .gpio = VORTEX_BTN_TALK_PIN,   .name = "BTN_TALK"   },
    { .id = VORTEX_BTN_ACTION, .gpio = VORTEX_BTN_ACTION_PIN, .name = "BTN_ACTION" },
};

static bool          s_initialized = false;
static QueueHandle_t s_evt_queue   = NULL;
static TaskHandle_t  s_poll_task   = NULL;

static void button_poll_task(void *arg)
{
    (void)arg;
    TickType_t last_wake = xTaskGetTickCount();

    for (;;) {
        vTaskDelayUntil(&last_wake, pdMS_TO_TICKS(VORTEX_BUTTONS_SCAN_MS));

        for (size_t i = 0; i < VORTEX_BTN_COUNT; i++) {
            btn_state_t *b = &s_btns[i];
            /* Active-low: 0 = pressed, 1 = released */
            bool raw_pressed = (gpio_get_level(b->gpio) == 0);

            if (raw_pressed != b->last_raw_pressed) {
                b->last_raw_pressed = raw_pressed;
                b->stable_cnt = 1;
                continue;
            }

            if (b->stable_cnt < VORTEX_BUTTONS_DEBOUNCE_TICKS) {
                b->stable_cnt++;
            }

            if (b->stable_cnt >= VORTEX_BUTTONS_DEBOUNCE_TICKS &&
                raw_pressed != b->stable_pressed) {
                b->stable_pressed = raw_pressed;

                vortex_button_event_t evt = {
                    .button       = b->id,
                    .type         = raw_pressed ? VORTEX_BTN_EVT_PRESSED
                                                : VORTEX_BTN_EVT_RELEASED,
                    .timestamp_us = esp_timer_get_time(),
                };

                if (xQueueSend(s_evt_queue, &evt, 0) != pdTRUE) {
                    ESP_LOGW(TAG, "Button event queue full — dropped %s", b->name);
                }
            }
        }
    }
}

esp_err_t vortex_buttons_init(void)
{
    if (s_initialized) {
        return ESP_OK;
    }

    s_evt_queue = xQueueCreate(VORTEX_BUTTONS_QUEUE_LEN, sizeof(vortex_button_event_t));
    ESP_RETURN_ON_FALSE(s_evt_queue != NULL, ESP_ERR_NO_MEM, TAG, "Queue alloc failed");

    uint64_t pin_mask = 0;
    for (size_t i = 0; i < VORTEX_BTN_COUNT; i++) {
        pin_mask |= (1ULL << s_btns[i].gpio);
    }

    gpio_config_t io_cfg = {
        .pin_bit_mask = pin_mask,
        .mode         = GPIO_MODE_INPUT,
        .pull_up_en   = GPIO_PULLUP_ENABLE,
        .pull_down_en = GPIO_PULLDOWN_DISABLE,
        .intr_type    = GPIO_INTR_DISABLE,
    };
    ESP_RETURN_ON_ERROR(gpio_config(&io_cfg), TAG, "gpio_config failed");

    /* Sample initial idle state before starting task */
    vTaskDelay(pdMS_TO_TICKS(5));
    for (size_t i = 0; i < VORTEX_BTN_COUNT; i++) {
        btn_state_t *b = &s_btns[i];
        int level = gpio_get_level(b->gpio);
        bool pressed = (level == 0);
        b->stable_pressed   = pressed;
        b->last_raw_pressed = pressed;
        b->stable_cnt       = VORTEX_BUTTONS_DEBOUNCE_TICKS;

        if (pressed) {
            ESP_LOGW(TAG, "  %-10s (GPIO %2d): idle level=%d (LOW — held at boot or check wiring!)",
                     b->name, (int)b->gpio, level);
        } else {
            ESP_LOGI(TAG, "  %-10s (GPIO %2d): idle level=%d (HIGH — pull-up OK)",
                     b->name, (int)b->gpio, level);
        }
    }

    BaseType_t ok = xTaskCreate(
        button_poll_task,
        "vortex_btn",
        2560,
        NULL,
        tskIDLE_PRIORITY + 3,
        &s_poll_task);
    if (ok != pdPASS) {
        vQueueDelete(s_evt_queue);
        s_evt_queue = NULL;
        return ESP_ERR_NO_MEM;
    }

    s_initialized = true;
    ESP_LOGI(TAG, "Buttons ready (poll=%u ms, debounce=%u ms, active-low internal pull-up)",
             (unsigned)VORTEX_BUTTONS_SCAN_MS,
             (unsigned)(VORTEX_BUTTONS_SCAN_MS * VORTEX_BUTTONS_DEBOUNCE_TICKS));
    return ESP_OK;
}

QueueHandle_t vortex_buttons_get_queue(void)
{
    return s_evt_queue;
}

bool vortex_buttons_receive(vortex_button_event_t *out_evt, TickType_t ticks_to_wait)
{
    if (!s_initialized || !s_evt_queue || !out_evt) {
        return false;
    }
    return xQueueReceive(s_evt_queue, out_evt, ticks_to_wait) == pdTRUE;
}

bool vortex_buttons_is_pressed(vortex_button_id_t id)
{
    for (size_t i = 0; i < VORTEX_BTN_COUNT; i++) {
        if (s_btns[i].id == id) {
            return s_btns[i].stable_pressed;
        }
    }
    return false;
}

const char *vortex_button_name(vortex_button_id_t id)
{
    for (size_t i = 0; i < VORTEX_BTN_COUNT; i++) {
        if (s_btns[i].id == id) {
            return s_btns[i].name;
        }
    }
    return "UNKNOWN";
}

