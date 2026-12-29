#pragma once

#include <stdint.h>
#include <stdbool.h>
#include "esp_err.h"

/**
 * Initialize LEDC PWM backlight on GPIO21 and restore timeout/sleep settings from NVS.
 */
esp_err_t backlight_init(void);

/**
 * Set backlight brightness percentage (snaps to 0, 5, or 100).
 */
esp_err_t backlight_set_percent(uint8_t percent, bool save_to_nvs);

/**
 * Get current target backlight brightness percentage (0, 5, or 100).
 */
uint8_t backlight_get_percent(void);

/**
 * Backlight dim timeout in minutes (100% -> 5%): 0 = Always on, 1, 5, 15, 30.
 */
esp_err_t backlight_set_timeout_min(uint8_t minutes);
uint8_t   backlight_get_timeout_min(void);

/**
 * Device screen-off sleep timeout in minutes when printer is not printing: 0 = OFF, 5, 15.
 * Turns the screen completely off (0%) and enables Wi-Fi modem sleep while keeping Web UI responsive.
 */
esp_err_t backlight_set_sleep_min(uint8_t minutes);
uint8_t   backlight_get_sleep_min(void);

/**
 * Notify backlight manager of touch/user activity (wakes screen back to 100%).
 * Returns true if the screen was dimmed (5%) or asleep (0%) prior to this call.
 */
bool backlight_notify_activity(void);

/**
 * Inform backlight manager whether the active printer is currently printing.
 */
void backlight_set_printing(bool is_printing);

/**
 * Returns true if the screen is currently turned off in idle sleep mode.
 */
bool backlight_is_sleeping(void);
