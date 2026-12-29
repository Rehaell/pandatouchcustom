#include "backlight.h"
#include "board_config.h"

#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "nvs.h"

static const char *TAG = "backlight";

static SemaphoreHandle_t s_lock         = NULL;
static uint8_t           s_target_pct   = PANDA_BL_DEFAULT_PCT;
static uint8_t           s_current_pct  = PANDA_BL_DEFAULT_PCT;
static uint8_t           s_saved_pct    = PANDA_BL_DEFAULT_PCT;
static bool              s_nvs_dirty    = false;
static int64_t           s_last_set_ms  = 0;

static uint32_t pct_to_duty(uint8_t pct)
{
    if (pct > 100) pct = 100;
    const uint32_t max_duty = (1U << PANDA_BL_LEDC_RES) - 1U;
    return (max_duty * pct) / 100U;
}

static void apply_duty_hw(uint8_t pct)
{
    ledc_set_duty(PANDA_BL_LEDC_MODE, PANDA_BL_LEDC_CHANNEL, pct_to_duty(pct));
    ledc_update_duty(PANDA_BL_LEDC_MODE, PANDA_BL_LEDC_CHANNEL);
}

/* Smoothly ramps PWM duty to avoid boost-converter inrush spikes, and
 * debounces NVS flash commits (2 s after last change) off the UI/HTTP threads. */
static void backlight_task(void *arg)
{
    (void)arg;
    while (1) {
        uint8_t step_pct = 0;
        bool do_hw = false;
        bool do_nvs = false;
        uint8_t nvs_val = 0;

        int64_t now_ms = esp_timer_get_time() / 1000;

        xSemaphoreTake(s_lock, portMAX_DELAY);
        if (s_current_pct != s_target_pct) {
            int diff = (int)s_target_pct - (int)s_current_pct;
            if (diff > 5)       s_current_pct += 5;
            else if (diff < -5) s_current_pct -= 5;
            else                s_current_pct = s_target_pct;
            step_pct = s_current_pct;
            do_hw = true;
        }
        if (s_nvs_dirty && (now_ms - s_last_set_ms) >= 2000) {
            s_nvs_dirty = false;
            if (s_target_pct != s_saved_pct) {
                nvs_val = s_target_pct;
                do_nvs = true;
            }
        }
        xSemaphoreGive(s_lock);

        if (do_hw) {
            apply_duty_hw(step_pct);
        }
        if (do_nvs) {
            nvs_handle_t nvs;
            if (nvs_open("panda_cfg", NVS_READWRITE, &nvs) == ESP_OK) {
                if (nvs_set_u8(nvs, "bl_pct", nvs_val) == ESP_OK && nvs_commit(nvs) == ESP_OK) {
                    xSemaphoreTake(s_lock, portMAX_DELAY);
                    s_saved_pct = nvs_val;
                    xSemaphoreGive(s_lock);
                }
                nvs_close(nvs);
            }
        }

        vTaskDelay(pdMS_TO_TICKS(do_hw ? 15 : 100));
    }
}

esp_err_t backlight_init(void)
{
    s_lock = xSemaphoreCreateMutex();
    if (!s_lock) {
        return ESP_ERR_NO_MEM;
    }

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
            s_target_pct = saved;
            s_saved_pct  = saved;
        }
        nvs_close(nvs);
    }

    /* Start at 10% and let backlight_task ramp smoothly up to saved brightness */
    s_current_pct = 10;
    ledc_channel_config_t ch_cfg = {
        .gpio_num       = PANDA_BL_PIN,
        .speed_mode     = PANDA_BL_LEDC_MODE,
        .channel        = PANDA_BL_LEDC_CHANNEL,
        .intr_type      = LEDC_INTR_DISABLE,
        .timer_sel      = PANDA_BL_LEDC_TIMER,
        .duty           = pct_to_duty(s_current_pct),
        .hpoint         = 0,
    };
    err = ledc_channel_config(&ch_cfg);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "ledc_channel_config failed: %s", esp_err_to_name(err));
        return err;
    }

    xTaskCreatePinnedToCore(backlight_task, "backlight", 3072, NULL, 3, NULL, 0);
    ESP_LOGI(TAG, "Backlight initialized on GPIO%d (target %u%%)", PANDA_BL_PIN, s_target_pct);
    return ESP_OK;
}

esp_err_t backlight_set_percent(uint8_t percent, bool save_to_nvs)
{
    if (percent < 5)   percent = 5;
    if (percent > 100) percent = 100;

    if (s_lock) {
        xSemaphoreTake(s_lock, portMAX_DELAY);
        s_target_pct = percent;
        if (save_to_nvs) {
            s_nvs_dirty   = true;
            s_last_set_ms = esp_timer_get_time() / 1000;
        }
        xSemaphoreGive(s_lock);
    }
    return ESP_OK;
}

uint8_t backlight_get_percent(void)
{
    return s_target_pct;
}
