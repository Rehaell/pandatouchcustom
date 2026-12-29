#include "display_rgb.h"
#include "board_config.h"

#include <stdlib.h>
#include "driver/gpio.h"
#include "esp_heap_caps.h"
#include "esp_lcd_panel_rgb.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"

static const char *TAG = "display_rgb";

static esp_lcd_panel_handle_t s_panel_handle = NULL;
static lv_disp_t *s_lvgl_disp = NULL;
static lv_disp_draw_buf_t s_draw_buf;
static lv_disp_drv_t s_disp_drv;
static SemaphoreHandle_t s_lvgl_mux = NULL;

static void lvgl_tick_cb(void *arg)
{
    (void)arg;
    lv_tick_inc(PANDA_LVGL_TICK_MS);
}

static void lvgl_flush_cb(lv_disp_drv_t *drv, const lv_area_t *area, lv_color_t *color_map)
{
    esp_lcd_panel_handle_t panel = (esp_lcd_panel_handle_t)drv->user_data;
    int x1 = area->x1;
    int y1 = area->y1;
    int x2 = area->x2;
    int y2 = area->y2;

    esp_lcd_panel_draw_bitmap(panel, x1, y1, x2 + 1, y2 + 1, color_map);
    lv_disp_flush_ready(drv);
}

static void lvgl_task(void *arg)
{
    (void)arg;
    ESP_LOGI(TAG, "Starting LVGL task on core %d", xPortGetCoreID());

    while (1) {
        uint32_t delay_ms = 10;
        if (display_lvgl_lock(100)) {
            delay_ms = lv_timer_handler();
            display_lvgl_unlock();
        }
        if (delay_ms < 5) {
            delay_ms = 5;
        } else if (delay_ms > 50) {
            delay_ms = 50;
        }
        vTaskDelay(pdMS_TO_TICKS(delay_ms));
    }
}

static void lcd_hw_reset(void)
{
    if (PANDA_LCD_PIN_RST == GPIO_NUM_NC) {
        return;
    }
    gpio_config_t rst_cfg = {
        .pin_bit_mask = (1ULL << PANDA_LCD_PIN_RST),
        .mode         = GPIO_MODE_OUTPUT,
        .pull_up_en   = GPIO_PULLUP_DISABLE,
        .pull_down_en = GPIO_PULLDOWN_DISABLE,
        .intr_type    = GPIO_INTR_DISABLE,
    };
    gpio_config(&rst_cfg);
    gpio_set_level(PANDA_LCD_PIN_RST, 0);
    vTaskDelay(pdMS_TO_TICKS(20));
    gpio_set_level(PANDA_LCD_PIN_RST, 1);
    vTaskDelay(pdMS_TO_TICKS(50));
}

esp_err_t display_rgb_init(void)
{
    ESP_LOGI(TAG, "Initializing %dx%d 16-bit RGB LCD (PCLK=%d Hz)",
             PANDA_LCD_H_RES, PANDA_LCD_V_RES, PANDA_LCD_PCLK_HZ);

    lcd_hw_reset();

    esp_lcd_rgb_panel_config_t panel_cfg = {
        .clk_src = LCD_CLK_SRC_DEFAULT,
        .timings = {
            .pclk_hz            = PANDA_LCD_PCLK_HZ,
            .h_res              = PANDA_LCD_H_RES,
            .v_res              = PANDA_LCD_V_RES,
            .hsync_pulse_width  = PANDA_LCD_HSYNC_PULSE,
            .hsync_back_porch   = PANDA_LCD_HSYNC_BACK_PORCH,
            .hsync_front_porch  = PANDA_LCD_HSYNC_FRONT_PORCH,
            .vsync_pulse_width  = PANDA_LCD_VSYNC_PULSE,
            .vsync_back_porch   = PANDA_LCD_VSYNC_BACK_PORCH,
            .vsync_front_porch  = PANDA_LCD_VSYNC_FRONT_PORCH,
            .flags = {
                .pclk_active_neg = 1,
                .de_idle_high    = 0,
            },
        },
        .data_width             = 16,
        .bits_per_pixel         = 16,
        .num_fbs                = 2,
        .bounce_buffer_size_px  = PANDA_LCD_H_RES * PANDA_LCD_BOUNCE_LINES,
        .sram_trans_align       = 4,
        .psram_trans_align      = 64,
        .hsync_gpio_num         = PANDA_LCD_PIN_HSYNC,
        .vsync_gpio_num         = PANDA_LCD_PIN_VSYNC,
        .de_gpio_num            = PANDA_LCD_PIN_DE,
        .pclk_gpio_num          = PANDA_LCD_PIN_PCLK,
        .disp_gpio_num          = GPIO_NUM_NC,
        /* ESP-IDF RGB565 bit order: D0..D4 = Blue, D5..D10 = Green, D11..D15 = Red */
        .data_gpio_nums = {
            PANDA_LCD_PIN_B0, PANDA_LCD_PIN_B1, PANDA_LCD_PIN_B2, PANDA_LCD_PIN_B3, PANDA_LCD_PIN_B4,
            PANDA_LCD_PIN_G0, PANDA_LCD_PIN_G1, PANDA_LCD_PIN_G2, PANDA_LCD_PIN_G3, PANDA_LCD_PIN_G4, PANDA_LCD_PIN_G5,
            PANDA_LCD_PIN_R0, PANDA_LCD_PIN_R1, PANDA_LCD_PIN_R2, PANDA_LCD_PIN_R3, PANDA_LCD_PIN_R4,
        },
        .flags = {
            .fb_in_psram = 1,
        },
    };

    esp_err_t err = esp_lcd_new_rgb_panel(&panel_cfg, &s_panel_handle);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "esp_lcd_new_rgb_panel failed: %s", esp_err_to_name(err));
        return err;
    }

    ESP_ERROR_CHECK(esp_lcd_panel_reset(s_panel_handle));
    ESP_ERROR_CHECK(esp_lcd_panel_init(s_panel_handle));

    /* Initialize LVGL */
    lv_init();

    const size_t draw_buf_pixels = PANDA_LCD_H_RES * 80;
    lv_color_t *buf1 = heap_caps_malloc(draw_buf_pixels * sizeof(lv_color_t), MALLOC_CAP_SPIRAM);
    lv_color_t *buf2 = heap_caps_malloc(draw_buf_pixels * sizeof(lv_color_t), MALLOC_CAP_SPIRAM);
    if (!buf1 || !buf2) {
        ESP_LOGE(TAG, "Failed to allocate LVGL draw buffers in PSRAM");
        free(buf1);
        free(buf2);
        return ESP_ERR_NO_MEM;
    }

    lv_disp_draw_buf_init(&s_draw_buf, buf1, buf2, draw_buf_pixels);

    lv_disp_drv_init(&s_disp_drv);
    s_disp_drv.hor_res   = PANDA_LCD_H_RES;
    s_disp_drv.ver_res   = PANDA_LCD_V_RES;
    s_disp_drv.flush_cb  = lvgl_flush_cb;
    s_disp_drv.draw_buf  = &s_draw_buf;
    s_disp_drv.user_data = s_panel_handle;
    s_lvgl_disp = lv_disp_drv_register(&s_disp_drv);

    /* Periodic LVGL tick timer */
    const esp_timer_create_args_t tick_args = {
        .callback = lvgl_tick_cb,
        .name     = "lvgl_tick",
    };
    esp_timer_handle_t tick_timer = NULL;
    ESP_ERROR_CHECK(esp_timer_create(&tick_args, &tick_timer));
    ESP_ERROR_CHECK(esp_timer_start_periodic(tick_timer, PANDA_LVGL_TICK_MS * 1000));

    /* Mutex & LVGL task */
    s_lvgl_mux = xSemaphoreCreateRecursiveMutex();
    if (!s_lvgl_mux) {
        return ESP_ERR_NO_MEM;
    }

    BaseType_t ok = xTaskCreatePinnedToCore(
        lvgl_task,
        "lvgl_task",
        PANDA_LVGL_TASK_STACK,
        NULL,
        PANDA_LVGL_TASK_PRIO,
        NULL,
        PANDA_LVGL_TASK_CORE
    );
    if (ok != pdPASS) {
        ESP_LOGE(TAG, "Failed to create LVGL task");
        return ESP_FAIL;
    }

    ESP_LOGI(TAG, "RGB LCD and LVGL initialized successfully");
    return ESP_OK;
}

bool display_lvgl_lock(int timeout_ms)
{
    if (!s_lvgl_mux) {
        return false;
    }
    const TickType_t ticks = (timeout_ms < 0) ? portMAX_DELAY : pdMS_TO_TICKS(timeout_ms);
    return xSemaphoreTakeRecursive(s_lvgl_mux, ticks) == pdTRUE;
}

void display_lvgl_unlock(void)
{
    if (s_lvgl_mux) {
        xSemaphoreGiveRecursive(s_lvgl_mux);
    }
}

lv_disp_t *display_rgb_get_disp(void)
{
    return s_lvgl_disp;
}
