#include "touch_gt911.h"
#include "backlight.h"
#include "board_config.h"
#include "display_rgb.h"

#include <string.h>
#include "driver/gpio.h"
#include "driver/i2c.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

static const char *TAG = "touch_gt911";

#define GT911_REG_PRODUCT_ID   0x8140
#define GT911_REG_FW_VERSION   0x8144
#define GT911_REG_STATUS       0x814E
#define GT911_REG_POINT1       0x8150

static touch_gt911_info_t s_info = {0};
static lv_indev_drv_t s_indev_drv;
static bool s_swallow_wake = false;

static esp_err_t gt911_read_reg(uint8_t addr, uint16_t reg, uint8_t *buf, size_t len)
{
    uint8_t reg_buf[2] = { (uint8_t)(reg >> 8), (uint8_t)(reg & 0xFF) };
    return i2c_master_write_read_device(
        PANDA_TOUCH_I2C_PORT,
        addr,
        reg_buf, sizeof(reg_buf),
        buf, len,
        pdMS_TO_TICKS(50)
    );
}

static esp_err_t gt911_write_reg_u8(uint8_t addr, uint16_t reg, uint8_t val)
{
    uint8_t data[3] = { (uint8_t)(reg >> 8), (uint8_t)(reg & 0xFF), val };
    return i2c_master_write_to_device(
        PANDA_TOUCH_I2C_PORT,
        addr,
        data, sizeof(data),
        pdMS_TO_TICKS(50)
    );
}

static void gt911_hw_reset(void)
{
    /* Standard GT911 power-on strapping sequence:
     * INT = LOW during RST rising edge selects I2C address 0x5D. */
    gpio_config_t io_cfg = {
        .pin_bit_mask = (1ULL << PANDA_TOUCH_PIN_RST) | (1ULL << PANDA_TOUCH_PIN_INT),
        .mode         = GPIO_MODE_OUTPUT,
        .pull_up_en   = GPIO_PULLUP_DISABLE,
        .pull_down_en = GPIO_PULLDOWN_DISABLE,
        .intr_type    = GPIO_INTR_DISABLE,
    };
    gpio_config(&io_cfg);

    gpio_set_level(PANDA_TOUCH_PIN_RST, 0);
    gpio_set_level(PANDA_TOUCH_PIN_INT, 0);
    vTaskDelay(pdMS_TO_TICKS(15));

    gpio_set_level(PANDA_TOUCH_PIN_RST, 1);
    vTaskDelay(pdMS_TO_TICKS(10));

    /* Switch INT to floating input after address strapping */
    gpio_set_direction(PANDA_TOUCH_PIN_INT, GPIO_MODE_INPUT);
    vTaskDelay(pdMS_TO_TICKS(60));
}

static void lvgl_touch_read_cb(lv_indev_drv_t *drv, lv_indev_data_t *data)
{
    (void)drv;
    if (!s_info.detected) {
        data->state = LV_INDEV_STATE_RELEASED;
        return;
    }

    uint8_t status = 0;
    if (gt911_read_reg(s_info.i2c_addr, GT911_REG_STATUS, &status, 1) != ESP_OK) {
        data->state = LV_INDEV_STATE_RELEASED;
        return;
    }

    bool buffer_ready = (status & 0x80) != 0;
    uint8_t num_points = status & 0x0F;

    if (buffer_ready) {
        if (num_points > 0 && num_points <= 5) {
            uint8_t pt[4] = {0};
            if (gt911_read_reg(s_info.i2c_addr, GT911_REG_POINT1, pt, sizeof(pt)) == ESP_OK) {
                uint16_t x = (uint16_t)pt[0] | ((uint16_t)pt[1] << 8);
                uint16_t y = (uint16_t)pt[2] | ((uint16_t)pt[3] << 8);
                if (x >= PANDA_LCD_H_RES) x = PANDA_LCD_H_RES - 1;
                if (y >= PANDA_LCD_V_RES) y = PANDA_LCD_V_RES - 1;

                if (!s_info.pressed) {
                    s_info.touch_count++;
                    if (backlight_notify_activity()) {
                        s_swallow_wake = true;
                    }
                } else {
                    backlight_notify_activity();
                }
                s_info.pressed = true;
                s_info.last_x = x;
                s_info.last_y = y;
            }
        } else {
            s_info.pressed = false;
            s_swallow_wake = false;
        }
        /* Always clear status register after reading */
        gt911_write_reg_u8(s_info.i2c_addr, GT911_REG_STATUS, 0x00);
    }

    data->point.x = s_info.last_x;
    data->point.y = s_info.last_y;
    data->state = (s_info.pressed && !s_swallow_wake) ? LV_INDEV_STATE_PRESSED : LV_INDEV_STATE_RELEASED;
}

esp_err_t touch_gt911_init(void)
{
    memset(&s_info, 0, sizeof(s_info));

    gt911_hw_reset();

    i2c_config_t i2c_cfg = {
        .mode             = I2C_MODE_MASTER,
        .sda_io_num       = PANDA_TOUCH_I2C_SDA,
        .scl_io_num       = PANDA_TOUCH_I2C_SCL,
        .sda_pullup_en    = GPIO_PULLUP_ENABLE,
        .scl_pullup_en    = GPIO_PULLUP_ENABLE,
        .master.clk_speed = PANDA_TOUCH_I2C_FREQ_HZ,
    };
    esp_err_t err = i2c_param_config(PANDA_TOUCH_I2C_PORT, &i2c_cfg);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "i2c_param_config failed: %s", esp_err_to_name(err));
        return err;
    }
    err = i2c_driver_install(PANDA_TOUCH_I2C_PORT, I2C_MODE_MASTER, 0, 0, 0);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "i2c_driver_install failed: %s", esp_err_to_name(err));
        return err;
    }

    /* Probe primary (0x5D) then secondary (0x14) address */
    const uint8_t addrs[2] = { PANDA_TOUCH_ADDR_PRIMARY, PANDA_TOUCH_ADDR_SECONDARY };
    for (int i = 0; i < 2; i++) {
        uint8_t id[4] = {0};
        if (gt911_read_reg(addrs[i], GT911_REG_PRODUCT_ID, id, sizeof(id)) == ESP_OK) {
            s_info.detected = true;
            s_info.i2c_addr = addrs[i];
            memcpy(s_info.product_id, id, 4);
            s_info.product_id[4] = '\0';

            uint8_t fw[2] = {0};
            if (gt911_read_reg(addrs[i], GT911_REG_FW_VERSION, fw, sizeof(fw)) == ESP_OK) {
                s_info.fw_version = (uint16_t)fw[0] | ((uint16_t)fw[1] << 8);
            }
            gt911_write_reg_u8(addrs[i], GT911_REG_STATUS, 0x00);
            break;
        }
    }

    if (s_info.detected) {
        ESP_LOGI(TAG, "GT911 detected at 0x%02X (Product ID: %s, FW: 0x%04X)",
                 s_info.i2c_addr, s_info.product_id, s_info.fw_version);
    } else {
        ESP_LOGW(TAG, "GT911 not detected on I2C0 (SCL=GPIO%d, SDA=GPIO%d)",
                 PANDA_TOUCH_I2C_SCL, PANDA_TOUCH_I2C_SDA);
    }

    /* Register with LVGL */
    if (display_lvgl_lock(1000)) {
        lv_indev_drv_init(&s_indev_drv);
        s_indev_drv.type    = LV_INDEV_TYPE_POINTER;
        s_indev_drv.disp    = display_rgb_get_disp();
        s_indev_drv.read_cb = lvgl_touch_read_cb;
        lv_indev_drv_register(&s_indev_drv);
        display_lvgl_unlock();
    }

    return s_info.detected ? ESP_OK : ESP_ERR_NOT_FOUND;
}

void touch_gt911_get_info(touch_gt911_info_t *out)
{
    if (out) {
        *out = s_info;
    }
}
