#pragma once

#include <stdbool.h>
#include <stdint.h>
#include "esp_err.h"
#include "esp_lcd_panel_ops.h"
#include "lvgl.h"

/**
 * Initialize the 800x480 16-bit RGB LCD panel, LVGL display driver,
 * LVGL tick timer, and background LVGL render task.
 */
esp_err_t display_rgb_init(void);

/**
 * Acquire the LVGL mutex before calling any LVGL API from outside the LVGL task.
 * Pass -1 to wait indefinitely.
 */
bool display_lvgl_lock(int timeout_ms);

/**
 * Release the LVGL mutex.
 */
void display_lvgl_unlock(void);

/**
 * Get the underlying LVGL display handle.
 */
lv_disp_t *display_rgb_get_disp(void);
