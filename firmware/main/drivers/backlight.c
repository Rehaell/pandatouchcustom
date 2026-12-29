#include "backlight.h"
#include "board_config.h"
#include "esp_log.h"
#include "nvs.h"

static const char *TAG = "backlight";
static uint8_t s_brightness_pct = PANDA_BL_DEFAULT_PCT;

static uint32_t pct_to_duty(uint8_t pct)
{
    if (pct > 100) {
        pct = 100;
    }
    const uint32_t max_duty = (1U << PANDA_BL_LEDC_RES) - 1U;
    return (max_duty * pct) / 100U;
}

esp_err_t backlight_init(void)
{
    ledc_timer_config_t timer_cfg = {
        .speed_mode       = PANDA_BL_LEDC_MODE,
        .duty_resolution  = PANDA_BL_LEDC_RES,
        .timer_num        = PANDA_BL_LEDC_TIMER,
        .freq_hz          = PANDA_BL_LEDC_FREQ_HZ,
        .clk_cfg          = LEDC_AUTO_CLK,
    };
    esp_err_t err = ledc_timer_config(&timer_cfg);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "ledc_timer_config failed: %s", esp_err_to_name(err));
        return err;
    }

    /* Restore brightness from NVS if present */
    nvs_handle_t nvs;
    if (nvs_open("panda_cfg", NVS_READONLY, &nvs) == ESP_OK) {
        uint8_t saved = PANDA_BL_DEFAULT_PCT;
        if (nvs_get_u8(nvs, "bl_pct", &saved) == ESP_OK && saved >= 5 && saved <= 100) {
            s_brightness_pct = saved;
        }
        nvs_close(nvs);
    }

    ledc_channel_config_t ch_cfg = {
        .gpio_num       = PANDA_BL_PIN,
        .speed_mode     = PANDA_BL_LEDC_MODE,
        .channel        = PANDA_BL_LEDC_CHANNEL,
        .intr_type      = LEDC_INTR_DISABLE,
        .timer_sel      = PANDA_BL_LEDC_TIMER,
        .duty           = pct_to_duty(s_brightness_pct),
        .hpoint         = 0,
    };
    err = ledc_channel_config(&ch_cfg);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "ledc_channel_config failed: %s", esp_err_to_name(err));
        return err;
    }

    ESP_LOGI(TAG, "Backlight initialized on GPIO%d (%u%%)", PANDA_BL_PIN, s_brightness_pct);
    return ESP_OK;
}

esp_err_t backlight_set_percent(uint8_t percent, bool save_to_nvs)
{
    if (percent > 100) {
        percent = 100;
    }
    s_brightness_pct = percent;

    esp_err_t err = ledc_set_duty(PANDA_BL_LEDC_MODE, PANDA_BL_LEDC_CHANNEL, pct_to_duty(percent));
    if (err == ESP_OK) {
        err = ledc_update_duty(PANDA_BL_LEDC_MODE, PANDA_BL_LEDC_CHANNEL);
    }

    if (err == ESP_OK && save_to_nvs) {
        nvs_handle_t nvs;
        if (nvs_open("panda_cfg", NVS_READWRITE, &nvs) == ESP_OK) {
            nvs_set_u8(nvs, "bl_pct", percent);
            nvs_commit(nvs);
            nvs_close(nvs);
        }
    }
    return err;
}

uint8_t backlight_get_percent(void)
{
    return s_brightness_pct;
}
