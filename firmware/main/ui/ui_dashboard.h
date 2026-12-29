#pragma once

#include "esp_err.h"

/**
 * Create the 800x480 LVGL hardware bring-up & starter dashboard UI.
 * Must be called after display_rgb_init() and touch_gt911_init().
 */
esp_err_t ui_dashboard_init(void);
