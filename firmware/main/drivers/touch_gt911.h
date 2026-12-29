#pragma once

#include <stdbool.h>
#include <stdint.h>
#include "esp_err.h"
#include "lvgl.h"

typedef struct {
    bool     detected;
    uint8_t  i2c_addr;
    char     product_id[5];
    uint16_t fw_version;
    bool     pressed;
    uint16_t last_x;
    uint16_t last_y;
    uint32_t touch_count;
} touch_gt911_info_t;

/**
 * Initialize I2C0 and the Goodix GT911 capacitive touch controller,
 * and register it as an LVGL pointer input device.
 */
esp_err_t touch_gt911_init(void);

/**
 * Retrieve diagnostic info and last touch state.
 */
void touch_gt911_get_info(touch_gt911_info_t *out);
