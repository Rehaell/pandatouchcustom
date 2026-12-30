#include "backlight.h"
#include "board_config.h"

#include "esp_log.h"
#include "esp_timer.h"
#include "esp_wifi.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "nvs.h"

static const char *TAG = "backlight";

typedef enum {
    BL_STATE_ACTIVE = 0, /* s_active_pct (10..100%) */
    BL_STATE_DIM,        /* 5% brightness */
    BL_STATE_SLEEP,      /* 0% (screen off, Wi-Fi modem sleep, Web UI responsive) */
} bl_state_t;

static SemaphoreHandle_t s_lock            = NULL;
static uint8_t           s_active_pct      = PANDA_BL_DEFAULT_PCT;
static uint8_t           s_saved_pct       = PANDA_BL_DEFAULT_PCT;
static bool              s_nvs_dirty       = false;
static int64_t           s_last_pct_ms     = 0;
static uint8_t           s_target_pct      = PANDA_BL_DEFAULT_PCT;
static uint8_t           s_current_pct     = PANDA_BL_DEFAULT_PCT;
static bl_state_t        s_state           = BL_STATE_ACTIVE;
static uint8_t           s_bl_timeout_min  = 0; /* 0=Always on, 1, 5, 15, 30 */
static uint8_t           s_sleep_min       = 0; /* 0=OFF, 5, 15 */
static bool              s_is_printing     = false;
static int64_t           s_last_act_ms     = 0;
static int64_t           s_idle_since_ms   = 0;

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

static uint8_t sanitize_bl_timeout(uint8_t m)
{
    if (m == 1 || m == 5 || m == 15 || m == 30) return m;
    return 0; /* Always on */
}

static uint8_t sanitize_sleep_timeout(uint8_t m)
{
    if (m == 5 || m == 15) return m;
    return 0; /* OFF */
}

/* Evaluates backlight dim (active -> 5%) and idle screen-off sleep (0%) timeouts,
 * smoothly slews PWM duty, and debounces NVS brightness commits off UI/HTTP threads. */
static void backlight_task(void *arg)
{
    (void)arg;
    while (1) {
        uint8_t step_pct = 0;
        bool do_hw = false;
        bool do_nvs = false;
        uint8_t nvs_val = 0;
        int ps_change = 0; /* 1 = enter modem sleep, -1 = exit modem sleep */

        int64_t now_ms = esp_timer_get_time() / 1000;

        xSemaphoreTake(s_lock, portMAX_DELAY);

        int64_t touch_idle_ms = now_ms - s_last_act_ms;
        if (touch_idle_ms < 0) touch_idle_ms = 0;

        if (s_is_printing) {
            s_idle_since_ms = now_ms;
        }
        int64_t printer_idle_ms = now_ms - s_idle_since_ms;
        if (printer_idle_ms < 0) printer_idle_ms = 0;

        bl_state_t desired = BL_STATE_ACTIVE;
        if (!s_is_printing && s_sleep_min > 0 &&
            touch_idle_ms   >= (int64_t)s_sleep_min * 60000LL &&
            printer_idle_ms >= (int64_t)s_sleep_min * 60000LL) {
            desired = BL_STATE_SLEEP;
        } else if (s_bl_timeout_min > 0 && touch_idle_ms >= (int64_t)s_bl_timeout_min * 60000LL) {
            desired = BL_STATE_DIM;
        }

        if (desired != s_state) {
            if (desired == BL_STATE_SLEEP && s_state != BL_STATE_SLEEP) {
                ps_change = 1;
                ESP_LOGI(TAG, "Entering screen-off idle sleep (Web UI stays responsive)");
            } else if (desired != BL_STATE_SLEEP && s_state == BL_STATE_SLEEP) {
                ps_change = -1;
                ESP_LOGI(TAG, "Waking from screen-off idle sleep");
            }
            s_state = desired;
        }

        if (s_state == BL_STATE_ACTIVE)     s_target_pct = s_active_pct;
        else if (s_state == BL_STATE_DIM)   s_target_pct = 5;
        else                                s_target_pct = 0;

        if (s_current_pct != s_target_pct) {
            int diff = (int)s_target_pct - (int)s_current_pct;
            if (diff > 5)       s_current_pct += 5;
            else if (diff < -5) s_current_pct -= 5;
            else                s_current_pct = s_target_pct;
            step_pct = s_current_pct;
            do_hw = true;
        }

        if (s_nvs_dirty && (now_ms - s_last_pct_ms) >= 2000) {
            s_nvs_dirty = false;
            if (s_active_pct != s_saved_pct) {
                nvs_val = s_active_pct;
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
        if (ps_change == 1) {
            esp_wifi_set_ps(WIFI_PS_MIN_MODEM);
        } else if (ps_change == -1) {
            esp_wifi_set_ps(WIFI_PS_NONE);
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

    /* Restore brightness, timeout, and sleep settings from NVS */
    nvs_handle_t nvs;
    if (nvs_open("panda_cfg", NVS_READONLY, &nvs) == ESP_OK) {
        uint8_t val = 0;
        if (nvs_get_u8(nvs, "bl_pct", &val) == ESP_OK && val >= 10 && val <= 100) {
            s_active_pct = val;
            s_saved_pct  = val;
        }
        if (nvs_get_u8(nvs, "bl_tmo", &val) == ESP_OK) {
            s_bl_timeout_min = sanitize_bl_timeout(val);
        }
        if (nvs_get_u8(nvs, "slp_tmo", &val) == ESP_OK) {
            s_sleep_min = sanitize_sleep_timeout(val);
        }
        nvs_close(nvs);
    }

    s_state         = BL_STATE_ACTIVE;
    s_target_pct    = s_active_pct;
    s_current_pct   = 10; /* Ramp up smoothly on boot */
    s_last_act_ms   = esp_timer_get_time() / 1000;
    s_idle_since_ms = s_last_act_ms;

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
    ESP_LOGI(TAG, "Backlight initialized on GPIO%d (%u%% @ %u Hz, timeout=%umin, sleep=%umin)",
             PANDA_BL_PIN, s_active_pct, PANDA_BL_LEDC_FREQ_HZ, s_bl_timeout_min, s_sleep_min);
    return ESP_OK;
}

esp_err_t backlight_set_percent(uint8_t percent, bool save_to_nvs)
{
    if (percent < 10)  percent = 10;
    if (percent > 100) percent = 100;
    if (!s_lock) return ESP_ERR_INVALID_STATE;

    xSemaphoreTake(s_lock, portMAX_DELAY);
    s_active_pct  = percent;
    s_state       = BL_STATE_ACTIVE;
    s_target_pct  = s_active_pct;
    s_last_act_ms = esp_timer_get_time() / 1000;
    if (save_to_nvs) {
        s_nvs_dirty   = true;
        s_last_pct_ms = s_last_act_ms;
    }
    xSemaphoreGive(s_lock);
    return ESP_OK;
}

uint8_t backlight_get_percent(void)
{
    return s_active_pct;
}

esp_err_t backlight_set_timeout_min(uint8_t minutes)
{
    uint8_t v = sanitize_bl_timeout(minutes);
    if (s_lock) {
        xSemaphoreTake(s_lock, portMAX_DELAY);
        s_bl_timeout_min = v;
        s_last_act_ms    = esp_timer_get_time() / 1000;
        s_state          = BL_STATE_ACTIVE;
        s_target_pct     = s_active_pct;
        xSemaphoreGive(s_lock);
    }

    nvs_handle_t nvs;
    esp_err_t err = nvs_open("panda_cfg", NVS_READWRITE, &nvs);
    if (err == ESP_OK) {
        nvs_set_u8(nvs, "bl_tmo", v);
        err = nvs_commit(nvs);
        nvs_close(nvs);
    }
    return err;
}

uint8_t backlight_get_timeout_min(void)
{
    return s_bl_timeout_min;
}

esp_err_t backlight_set_sleep_min(uint8_t minutes)
{
    uint8_t v = sanitize_sleep_timeout(minutes);
    if (s_lock) {
        xSemaphoreTake(s_lock, portMAX_DELAY);
        s_sleep_min   = v;
        s_last_act_ms = esp_timer_get_time() / 1000;
        s_state       = BL_STATE_ACTIVE;
        s_target_pct  = s_active_pct;
        xSemaphoreGive(s_lock);
    }

    nvs_handle_t nvs;
    esp_err_t err = nvs_open("panda_cfg", NVS_READWRITE, &nvs);
    if (err == ESP_OK) {
        nvs_set_u8(nvs, "slp_tmo", v);
        err = nvs_commit(nvs);
        nvs_close(nvs);
    }
    return err;
}

uint8_t backlight_get_sleep_min(void)
{
    return s_sleep_min;
}

bool backlight_notify_activity(void)
{
    bool was_dim_or_sleep = false;
    if (s_lock) {
        xSemaphoreTake(s_lock, portMAX_DELAY);
        was_dim_or_sleep = (s_state != BL_STATE_ACTIVE);
        s_last_act_ms    = esp_timer_get_time() / 1000;
        if (was_dim_or_sleep) {
            s_state      = BL_STATE_ACTIVE;
            s_target_pct = s_active_pct;
        }
        xSemaphoreGive(s_lock);
    }
    return was_dim_or_sleep;
}

void backlight_set_printing(bool is_printing)
{
    if (!s_lock) return;
    int64_t now_ms = esp_timer_get_time() / 1000;
    xSemaphoreTake(s_lock, portMAX_DELAY);
    bool started = (!s_is_printing && is_printing);
    bool ended   = (s_is_printing && !is_printing);
    s_is_printing = is_printing;
    if (is_printing || ended) {
        /* While active (or right as printer becomes idle), reset idle-sleep countdown */
        s_idle_since_ms = now_ms;
    }
    if (started && s_state == BL_STATE_SLEEP) {
        s_last_act_ms = now_ms;
        s_state       = BL_STATE_ACTIVE;
        s_target_pct  = s_active_pct;
    }
    xSemaphoreGive(s_lock);
}

bool backlight_is_sleeping(void)
{
    return (s_state == BL_STATE_SLEEP);
}
