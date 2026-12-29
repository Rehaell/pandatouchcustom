#pragma once

#include <stdint.h>
#include <stdbool.h>
#include "esp_err.h"

/**
 * Initialize LEDC PWM backlight on GPIO21 and restore saved brightness from NVS.
 */
esp_err_t backlight_init(void);

/**
 * Set backlight brightness percentage (0..100).
 * Optionally persists the value to NVS.
 */
esp_err_t backlight_set_percent(uint8_t percent, bool save_to_nvs);

/**
 * Get current backlight brightness percentage (0..100).
 */
uint8_t backlight_get_percent(void);
