#include "ui_dashboard.h"
#include "board_config.h"
#include "drivers/backlight.h"
#include "drivers/display_rgb.h"
#include "drivers/sensor_aht30.h"
#include "drivers/touch_gt911.h"
#include "drivers/wifi_manager.h"

#include <stdio.h>
#include <string.h>
#include "esp_chip_info.h"
#include "esp_flash.h"
#include "esp_heap_caps.h"
#include "esp_idf_version.h"
#include "esp_log.h"
#include "esp_psram.h"
#include "esp_system.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "lvgl.h"

static const char *TAG = "ui_dash";

/* Theme palette */
#define COL_BG          lv_color_hex(0x11141B)
#define COL_SURFACE     lv_color_hex(0x1B202B)
#define COL_SURFACE_ALT lv_color_hex(0x232A38)
#define COL_BORDER      lv_color_hex(0x2E3748)
#define COL_ACCENT      lv_color_hex(0x38BDF8)
#define COL_GREEN       lv_color_hex(0x22C55E)
#define COL_AMBER       lv_color_hex(0xF59E0B)
#define COL_RED         lv_color_hex(0xEF4444)
#define COL_TEXT        lv_color_hex(0xF1F5F9)
#define COL_MUTED       lv_color_hex(0x94A3B8)

/* Dynamic UI widget references */
static lv_obj_t *s_lbl_top_sensor   = NULL;
static lv_obj_t *s_lbl_top_wifi     = NULL;
static lv_obj_t *s_lbl_top_uptime   = NULL;

/* Overview tab */
static lv_obj_t *s_lbl_sys_info     = NULL;
static lv_obj_t *s_lbl_mem_info     = NULL;
static lv_obj_t *s_lbl_env_temp     = NULL;
static lv_obj_t *s_lbl_env_hum      = NULL;
static lv_obj_t *s_lbl_env_status   = NULL;
static lv_obj_t *s_lbl_i2c_scan     = NULL;
static lv_obj_t *s_lbl_touch_info   = NULL;
static lv_obj_t *s_slider_quick_bl  = NULL;
static lv_obj_t *s_lbl_quick_bl     = NULL;

/* Display & Touch tab */
static lv_obj_t *s_slider_disp_bl   = NULL;
static lv_obj_t *s_lbl_disp_bl      = NULL;
static lv_obj_t *s_touch_dot        = NULL;
static lv_obj_t *s_lbl_touch_pad    = NULL;

/* Wi-Fi tab */
static lv_obj_t *s_lbl_wifi_status  = NULL;
static lv_obj_t *s_wifi_list        = NULL;
static lv_obj_t *s_btn_wifi_scan    = NULL;
static lv_obj_t *s_wifi_modal       = NULL;
static lv_obj_t *s_ta_wifi_pass     = NULL;
static char      s_selected_ssid[33] = {0};
static bool      s_wifi_list_dirty  = false;
static bool      s_prev_scanning    = false;

/* Shared latest AHT30 reading updated by background sensor task */
static aht30_reading_t s_latest_env = {0};

/* ---------------- Helper: Styled Card ---------------- */
static lv_obj_t *create_card(lv_obj_t *parent, const char *title, lv_coord_t w, lv_coord_t h)
{
    lv_obj_t *card = lv_obj_create(parent);
    lv_obj_set_size(card, w, h);
    lv_obj_set_style_bg_color(card, COL_SURFACE, 0);
    lv_obj_set_style_bg_opa(card, LV_OPA_COVER, 0);
    lv_obj_set_style_border_color(card, COL_BORDER, 0);
    lv_obj_set_style_border_width(card, 1, 0);
    lv_obj_set_style_radius(card, 10, 0);
    lv_obj_set_style_pad_all(card, 12, 0);
    lv_obj_clear_flag(card, LV_OBJ_FLAG_SCROLLABLE);

    if (title && title[0] != '\0') {
        lv_obj_t *lbl = lv_label_create(card);
        lv_label_set_text(lbl, title);
        lv_obj_set_style_text_font(lbl, &lv_font_montserrat_16, 0);
        lv_obj_set_style_text_color(lbl, COL_ACCENT, 0);
        lv_obj_align(lbl, LV_ALIGN_TOP_LEFT, 0, 0);
    }
    return card;
}

/* ---------------- Backlight Sync ---------------- */
static void apply_brightness(uint8_t pct, bool save_nvs)
{
    if (pct < 5) pct = 5;
    if (pct > 100) pct = 100;
    backlight_set_percent(pct, save_nvs);

    char buf[16];
    snprintf(buf, sizeof(buf), "%u%%", pct);
    if (s_slider_quick_bl) lv_slider_set_value(s_slider_quick_bl, pct, LV_ANIM_OFF);
    if (s_lbl_quick_bl)    lv_label_set_text(s_lbl_quick_bl, buf);
    if (s_slider_disp_bl)  lv_slider_set_value(s_slider_disp_bl, pct, LV_ANIM_OFF);
    if (s_lbl_disp_bl)     lv_label_set_text(s_lbl_disp_bl, buf);
}

static void on_bl_slider_event(lv_event_t *e)
{
    lv_event_code_t code = lv_event_get_code(e);
    lv_obj_t *slider = lv_event_get_target(e);
    int32_t val = lv_slider_get_value(slider);
    if (code == LV_EVENT_VALUE_CHANGED) {
        apply_brightness((uint8_t)val, false);
    } else if (code == LV_EVENT_RELEASED) {
        apply_brightness((uint8_t)val, true);
    }
}

static void on_bl_preset_click(lv_event_t *e)
{
    uintptr_t pct = (uintptr_t)lv_event_get_user_data(e);
    apply_brightness((uint8_t)pct, true);
}

/* ---------------- I2C1 Scan Button ---------------- */
static void on_i2c_scan_click(lv_event_t *e)
{
    (void)e;
    uint8_t addrs[16] = {0};
    size_t count = sensor_i2c_scan(addrs, 16);

    char buf[128];
    if (count == 0) {
        snprintf(buf, sizeof(buf), "I2C1 scan: no devices found");
    } else {
        int pos = snprintf(buf, sizeof(buf), "I2C1 (%u):", (unsigned)count);
        for (size_t i = 0; i < count && pos < (int)sizeof(buf) - 6; i++) {
            pos += snprintf(buf + pos, sizeof(buf) - pos, " 0x%02X", addrs[i]);
        }
    }
    if (s_lbl_i2c_scan) {
        lv_label_set_text(s_lbl_i2c_scan, buf);
    }
}

/* ---------------- Touch Test Pad ---------------- */
static void on_touch_pad_event(lv_event_t *e)
{
    lv_obj_t *pad = lv_event_get_target(e);
    lv_indev_t *indev = lv_indev_get_act();
    if (!indev) return;

    lv_point_t pt;
    lv_indev_get_point(indev, &pt);

    lv_area_t area;
    lv_obj_get_coords(pad, &area);
    lv_coord_t rel_x = pt.x - area.x1;
    lv_coord_t rel_y = pt.y - area.y1;

    if (rel_x < 0) rel_x = 0;
    if (rel_y < 0) rel_y = 0;
    if (rel_x > lv_obj_get_width(pad) - 16)  rel_x = lv_obj_get_width(pad) - 16;
    if (rel_y > lv_obj_get_height(pad) - 16) rel_y = lv_obj_get_height(pad) - 16;

    if (s_touch_dot) {
        lv_obj_clear_flag(s_touch_dot, LV_OBJ_FLAG_HIDDEN);
        lv_obj_set_pos(s_touch_dot, rel_x, rel_y);
    }
    if (s_lbl_touch_pad) {
        char buf[64];
        snprintf(buf, sizeof(buf), "Screen (%d, %d)  |  Pad (%d, %d)",
                 (int)pt.x, (int)pt.y, (int)rel_x, (int)rel_y);
        lv_label_set_text(s_lbl_touch_pad, buf);
    }
}

/* ---------------- Wi-Fi Modal & Actions ---------------- */
static void close_wifi_modal(void)
{
    if (s_wifi_modal) {
        lv_obj_del(s_wifi_modal);
        s_wifi_modal = NULL;
        s_ta_wifi_pass = NULL;
    }
}

static void on_wifi_modal_cancel(lv_event_t *e)
{
    (void)e;
    close_wifi_modal();
}

static void on_wifi_modal_connect(lv_event_t *e)
{
    (void)e;
    if (s_ta_wifi_pass && s_selected_ssid[0] != '\0') {
        const char *pass = lv_textarea_get_text(s_ta_wifi_pass);
        wifi_manager_connect(s_selected_ssid, pass);
    }
    close_wifi_modal();
}

static void on_wifi_kb_event(lv_event_t *e)
{
    lv_event_code_t code = lv_event_get_code(e);
    if (code == LV_EVENT_READY) {
        on_wifi_modal_connect(e);
    } else if (code == LV_EVENT_CANCEL) {
        close_wifi_modal();
    }
}

static void open_wifi_connect_modal(const char *ssid)
{
    close_wifi_modal();
    strncpy(s_selected_ssid, ssid, sizeof(s_selected_ssid) - 1);
    s_selected_ssid[sizeof(s_selected_ssid) - 1] = '\0';

    s_wifi_modal = lv_obj_create(lv_layer_top());
    lv_obj_set_size(s_wifi_modal, PANDA_LCD_H_RES, PANDA_LCD_V_RES);
    lv_obj_set_style_bg_color(s_wifi_modal, lv_color_black(), 0);
    lv_obj_set_style_bg_opa(s_wifi_modal, LV_OPA_70, 0);
    lv_obj_set_style_border_width(s_wifi_modal, 0, 0);
    lv_obj_set_style_pad_all(s_wifi_modal, 0, 0);

    lv_obj_t *box = lv_obj_create(s_wifi_modal);
    lv_obj_set_size(box, 540, 175);
    lv_obj_align(box, LV_ALIGN_TOP_MID, 0, 20);
    lv_obj_set_style_bg_color(box, COL_SURFACE, 0);
    lv_obj_set_style_border_color(box, COL_ACCENT, 0);
    lv_obj_set_style_border_width(box, 2, 0);
    lv_obj_set_style_radius(box, 10, 0);
    lv_obj_clear_flag(box, LV_OBJ_FLAG_SCROLLABLE);

    char title[64];
    snprintf(title, sizeof(title), "Connect to: %s", s_selected_ssid);
    lv_obj_t *lbl = lv_label_create(box);
    lv_label_set_text(lbl, title);
    lv_obj_set_style_text_font(lbl, &lv_font_montserrat_20, 0);
    lv_obj_set_style_text_color(lbl, COL_TEXT, 0);
    lv_obj_align(lbl, LV_ALIGN_TOP_LEFT, 0, 0);

    s_ta_wifi_pass = lv_textarea_create(box);
    lv_textarea_set_one_line(s_ta_wifi_pass, true);
    lv_textarea_set_password_mode(s_ta_wifi_pass, true);
    lv_textarea_set_placeholder_text(s_ta_wifi_pass, "Enter Wi-Fi password...");
    lv_obj_set_size(s_ta_wifi_pass, 500, 44);
    lv_obj_align(s_ta_wifi_pass, LV_ALIGN_TOP_LEFT, 0, 38);

    lv_obj_t *btn_cancel = lv_btn_create(box);
    lv_obj_set_size(btn_cancel, 120, 40);
    lv_obj_align(btn_cancel, LV_ALIGN_BOTTOM_LEFT, 0, 0);
    lv_obj_set_style_bg_color(btn_cancel, COL_SURFACE_ALT, 0);
    lv_obj_add_event_cb(btn_cancel, on_wifi_modal_cancel, LV_EVENT_CLICKED, NULL);
    lv_obj_t *lc = lv_label_create(btn_cancel);
    lv_label_set_text(lc, "Cancel");
    lv_obj_center(lc);

    lv_obj_t *btn_ok = lv_btn_create(box);
    lv_obj_set_size(btn_ok, 140, 40);
    lv_obj_align(btn_ok, LV_ALIGN_BOTTOM_RIGHT, 0, 0);
    lv_obj_set_style_bg_color(btn_ok, COL_ACCENT, 0);
    lv_obj_add_event_cb(btn_ok, on_wifi_modal_connect, LV_EVENT_CLICKED, NULL);
    lv_obj_t *lo = lv_label_create(btn_ok);
    lv_label_set_text(lo, "Connect");
    lv_obj_set_style_text_color(lo, COL_BG, 0);
    lv_obj_center(lo);

    lv_obj_t *kb = lv_keyboard_create(s_wifi_modal);
    lv_obj_set_size(kb, PANDA_LCD_H_RES - 20, 250);
    lv_obj_align(kb, LV_ALIGN_BOTTOM_MID, 0, -8);
    lv_keyboard_set_textarea(kb, s_ta_wifi_pass);
    lv_obj_add_event_cb(kb, on_wifi_kb_event, LV_EVENT_ALL, NULL);
}

static void on_ap_item_click(lv_event_t *e)
{
    const char *ssid = (const char *)lv_event_get_user_data(e);
    if (ssid && ssid[0] != '\0') {
        open_wifi_connect_modal(ssid);
    }
}

static void on_wifi_scan_click(lv_event_t *e)
{
    (void)e;
    wifi_manager_start_scan();
    if (s_btn_wifi_scan) {
        lv_obj_t *lbl = lv_obj_get_child(s_btn_wifi_scan, 0);
        if (lbl) lv_label_set_text(lbl, "Scanning...");
    }
}

static void on_wifi_disconnect_click(lv_event_t *e)
{
    (void)e;
    wifi_manager_disconnect();
}

static void on_reboot_click(lv_event_t *e)
{
    (void)e;
    ESP_LOGW(TAG, "Reboot requested from UI");
    esp_restart();
}

/* ---------------- Rebuild Wi-Fi AP List ---------------- */
static void populate_wifi_list(const wifi_mgr_status_t *st)
{
    if (!s_wifi_list) return;
    lv_obj_clean(s_wifi_list);

    if (st->ap_count == 0) {
        lv_list_add_text(s_wifi_list, "No networks scanned yet. Tap 'Scan Networks'.");
        return;
    }

    static char s_ssid_cache[WIFI_MGR_MAX_APS][33];
    for (size_t i = 0; i < st->ap_count; i++) {
        strncpy(s_ssid_cache[i], st->aps[i].ssid, 32);
        s_ssid_cache[i][32] = '\0';

        char row[80];
        const char *sec = (st->aps[i].authmode == WIFI_AUTH_OPEN) ? "Open" : "Secured";
        snprintf(row, sizeof(row), "%s   [Ch %u | %d dBm | %s]",
                 s_ssid_cache[i][0] ? s_ssid_cache[i] : "<Hidden>",
                 st->aps[i].channel, st->aps[i].rssi, sec);

        lv_obj_t *btn = lv_list_add_btn(s_wifi_list, LV_SYMBOL_WIFI, row);
        lv_obj_set_style_bg_color(btn, COL_SURFACE_ALT, 0);
        lv_obj_set_style_text_color(btn, COL_TEXT, 0);
        lv_obj_add_event_cb(btn, on_ap_item_click, LV_EVENT_CLICKED, s_ssid_cache[i]);
    }
}

/* ---------------- Periodic UI Refresh (1 Hz) ---------------- */
static void ui_refresh_timer_cb(lv_timer_t *timer)
{
    (void)timer;
    char buf[192];

    /* Uptime */
    uint64_t up_s = (uint64_t)(esp_timer_get_time() / 1000000ULL);
    uint32_t hh = (uint32_t)(up_s / 3600ULL);
    uint32_t mm = (uint32_t)((up_s % 3600ULL) / 60ULL);
    uint32_t ss = (uint32_t)(up_s % 60ULL);
    snprintf(buf, sizeof(buf), "%02lu:%02lu:%02lu", (unsigned long)hh, (unsigned long)mm, (unsigned long)ss);
    lv_label_set_text(s_lbl_top_uptime, buf);

    /* Memory */
    size_t free_int   = heap_caps_get_free_size(MALLOC_CAP_INTERNAL);
    size_t free_psram = heap_caps_get_free_size(MALLOC_CAP_SPIRAM);
    size_t min_heap   = esp_get_minimum_free_heap_size();
    snprintf(buf, sizeof(buf),
             "Internal SRAM Free: %u KB\n"
             "Octal PSRAM Free:   %u KB\n"
             "Min Free Heap:      %u KB",
             (unsigned)(free_int / 1024),
             (unsigned)(free_psram / 1024),
             (unsigned)(min_heap / 1024));
    lv_label_set_text(s_lbl_mem_info, buf);

    /* Panda Sense (AHT30) */
    if (s_latest_env.valid) {
        snprintf(buf, sizeof(buf), "%.1f C", s_latest_env.temperature_c);
        lv_label_set_text(s_lbl_env_temp, buf);
        snprintf(buf, sizeof(buf), "%.1f %%", s_latest_env.humidity_rh);
        lv_label_set_text(s_lbl_env_hum, buf);
        lv_label_set_text(s_lbl_env_status, "Panda Sense (AHT30 @ 0x38) OK");
        lv_obj_set_style_text_color(s_lbl_env_status, COL_GREEN, 0);

        snprintf(buf, sizeof(buf), "%.1f C | %.0f%% RH",
                 s_latest_env.temperature_c, s_latest_env.humidity_rh);
        lv_label_set_text(s_lbl_top_sensor, buf);
    } else {
        lv_label_set_text(s_lbl_env_temp, "--.- C");
        lv_label_set_text(s_lbl_env_hum, "--.- %");
        lv_label_set_text(s_lbl_env_status, "No AHT30 on I2C1 (GPIO3/4)");
        lv_obj_set_style_text_color(s_lbl_env_status, COL_MUTED, 0);
        lv_label_set_text(s_lbl_top_sensor, "Sense: N/A");
    }

    /* GT911 Touch diagnostics */
    touch_gt911_info_t tinfo;
    touch_gt911_get_info(&tinfo);
    if (tinfo.detected) {
        snprintf(buf, sizeof(buf),
                 "GT911 @ 0x%02X (ID: %s, FW: 0x%04X)\n"
                 "Last: (%u, %u)  |  Taps: %lu",
                 tinfo.i2c_addr, tinfo.product_id, tinfo.fw_version,
                 tinfo.last_x, tinfo.last_y, (unsigned long)tinfo.touch_count);
    } else {
        snprintf(buf, sizeof(buf), "GT911 not detected on I2C0 (GPIO1/2)");
    }
    lv_label_set_text(s_lbl_touch_info, buf);

    /* Wi-Fi status */
    wifi_mgr_status_t wst;
    wifi_manager_get_status(&wst);

    if (s_prev_scanning && !wst.scanning) {
        s_wifi_list_dirty = true;
        if (s_btn_wifi_scan) {
            lv_obj_t *lbl = lv_obj_get_child(s_btn_wifi_scan, 0);
            if (lbl) lv_label_set_text(lbl, "Scan Networks");
        }
    }
    s_prev_scanning = wst.scanning;

    if (s_wifi_list_dirty) {
        s_wifi_list_dirty = false;
        populate_wifi_list(&wst);
    }

    if (wst.state == WIFI_STATE_CONNECTED) {
        snprintf(buf, sizeof(buf), LV_SYMBOL_WIFI " %s (%d dBm)", wst.ip_str, wst.rssi);
        lv_label_set_text(s_lbl_top_wifi, buf);
        lv_obj_set_style_text_color(s_lbl_top_wifi, COL_GREEN, 0);

        snprintf(buf, sizeof(buf), "Connected to %s  |  IP: %s  |  RSSI: %d dBm  |  MAC: %s",
                 wst.ssid, wst.ip_str, wst.rssi, wst.mac_str);
    } else if (wst.state == WIFI_STATE_CONNECTING) {
        lv_label_set_text(s_lbl_top_wifi, LV_SYMBOL_WIFI " Connecting...");
        lv_obj_set_style_text_color(s_lbl_top_wifi, COL_AMBER, 0);
        snprintf(buf, sizeof(buf), "Connecting to %s...  |  MAC: %s", wst.ssid, wst.mac_str);
    } else {
        lv_label_set_text(s_lbl_top_wifi, LV_SYMBOL_WIFI " Offline");
        lv_obj_set_style_text_color(s_lbl_top_wifi, COL_MUTED, 0);
        snprintf(buf, sizeof(buf), "Not connected  |  MAC: %s", wst.mac_str);
    }
    lv_label_set_text(s_lbl_wifi_status, buf);
}

/* ---------------- Background Sensor Polling Task ---------------- */
static void sensor_poll_task(void *arg)
{
    (void)arg;
    while (1) {
        aht30_reading_t r = {0};
        if (sensor_aht30_read(&r) == ESP_OK && r.valid) {
            s_latest_env = r;
        } else {
            s_latest_env.valid = false;
        }
        vTaskDelay(pdMS_TO_TICKS(2000));
    }
}

/* ---------------- Tab Builders ---------------- */
static void build_overview_tab(lv_obj_t *tab)
{
    lv_obj_set_style_pad_all(tab, 12, 0);
    lv_obj_clear_flag(tab, LV_OBJ_FLAG_SCROLLABLE);

    /* Card 1: System Info */
    lv_obj_t *c_sys = create_card(tab, "Hardware & SDK", 378, 170);
    lv_obj_align(c_sys, LV_ALIGN_TOP_LEFT, 0, 0);

    esp_chip_info_t chip;
    esp_chip_info(&chip);
    uint32_t flash_bytes = 0;
    esp_flash_get_size(NULL, &flash_bytes);
    size_t psram_bytes = esp_psram_get_size();

    char sys_buf[220];
    snprintf(sys_buf, sizeof(sys_buf),
             "MCU:   ESP32-S3 (%d cores, rev %d.%d)\n"
             "Flash: %lu MB DIO  |  PSRAM: %u MB Octal\n"
             "LCD:   800x480 16-bit RGB565 (DE mode)\n"
             "SDK:   ESP-IDF %s  |  LVGL %d.%d.%d",
             chip.cores, chip.revision / 100, chip.revision % 100,
             (unsigned long)(flash_bytes / (1024 * 1024)),
             (unsigned)(psram_bytes / (1024 * 1024)),
             esp_get_idf_version(),
             lv_version_major(), lv_version_minor(), lv_version_patch());

    s_lbl_sys_info = lv_label_create(c_sys);
    lv_label_set_text(s_lbl_sys_info, sys_buf);
    lv_obj_set_style_text_font(s_lbl_sys_info, &lv_font_montserrat_14, 0);
    lv_obj_set_style_text_color(s_lbl_sys_info, COL_TEXT, 0);
    lv_obj_set_style_text_line_space(s_lbl_sys_info, 6, 0);
    lv_obj_align(s_lbl_sys_info, LV_ALIGN_TOP_LEFT, 0, 30);

    /* Card 2: Memory Diagnostics */
    lv_obj_t *c_mem = create_card(tab, "Memory", 378, 170);
    lv_obj_align(c_mem, LV_ALIGN_TOP_RIGHT, 0, 0);

    s_lbl_mem_info = lv_label_create(c_mem);
    lv_label_set_text(s_lbl_mem_info, "Loading...");
    lv_obj_set_style_text_font(s_lbl_mem_info, &lv_font_montserrat_16, 0);
    lv_obj_set_style_text_color(s_lbl_mem_info, COL_TEXT, 0);
    lv_obj_set_style_text_line_space(s_lbl_mem_info, 10, 0);
    lv_obj_align(s_lbl_mem_info, LV_ALIGN_TOP_LEFT, 0, 34);

    /* Card 3: Panda Sense (AHT30) */
    lv_obj_t *c_env = create_card(tab, "Environment (Panda Sense)", 378, 176);
    lv_obj_align(c_env, LV_ALIGN_BOTTOM_LEFT, 0, 0);

    s_lbl_env_temp = lv_label_create(c_env);
    lv_label_set_text(s_lbl_env_temp, "--.- C");
    lv_obj_set_style_text_font(s_lbl_env_temp, &lv_font_montserrat_32, 0);
    lv_obj_set_style_text_color(s_lbl_env_temp, COL_TEXT, 0);
    lv_obj_align(s_lbl_env_temp, LV_ALIGN_TOP_LEFT, 4, 34);

    s_lbl_env_hum = lv_label_create(c_env);
    lv_label_set_text(s_lbl_env_hum, "--.- %");
    lv_obj_set_style_text_font(s_lbl_env_hum, &lv_font_montserrat_32, 0);
    lv_obj_set_style_text_color(s_lbl_env_hum, COL_ACCENT, 0);
    lv_obj_align(s_lbl_env_hum, LV_ALIGN_TOP_RIGHT, -4, 34);

    s_lbl_env_status = lv_label_create(c_env);
    lv_label_set_text(s_lbl_env_status, "Polling I2C1...");
    lv_obj_set_style_text_font(s_lbl_env_status, &lv_font_montserrat_14, 0);
    lv_obj_set_style_text_color(s_lbl_env_status, COL_MUTED, 0);
    lv_obj_align(s_lbl_env_status, LV_ALIGN_TOP_LEFT, 0, 84);

    lv_obj_t *btn_scan = lv_btn_create(c_env);
    lv_obj_set_size(btn_scan, 108, 34);
    lv_obj_align(btn_scan, LV_ALIGN_BOTTOM_LEFT, 0, 0);
    lv_obj_set_style_bg_color(btn_scan, COL_SURFACE_ALT, 0);
    lv_obj_add_event_cb(btn_scan, on_i2c_scan_click, LV_EVENT_CLICKED, NULL);
    lv_obj_t *ls = lv_label_create(btn_scan);
    lv_label_set_text(ls, "Scan I2C1");
    lv_obj_center(ls);

    s_lbl_i2c_scan = lv_label_create(c_env);
    lv_label_set_text(s_lbl_i2c_scan, "GPIO3 SCL / GPIO4 SDA");
    lv_obj_set_style_text_font(s_lbl_i2c_scan, &lv_font_montserrat_14, 0);
    lv_obj_set_style_text_color(s_lbl_i2c_scan, COL_MUTED, 0);
    lv_obj_align(s_lbl_i2c_scan, LV_ALIGN_BOTTOM_LEFT, 118, -8);

    /* Card 4: Touch & Quick Brightness */
    lv_obj_t *c_tch = create_card(tab, "Touch & Brightness", 378, 176);
    lv_obj_align(c_tch, LV_ALIGN_BOTTOM_RIGHT, 0, 0);

    s_lbl_touch_info = lv_label_create(c_tch);
    lv_label_set_text(s_lbl_touch_info, "Checking GT911...");
    lv_obj_set_style_text_font(s_lbl_touch_info, &lv_font_montserrat_14, 0);
    lv_obj_set_style_text_color(s_lbl_touch_info, COL_TEXT, 0);
    lv_obj_set_style_text_line_space(s_lbl_touch_info, 6, 0);
    lv_obj_align(s_lbl_touch_info, LV_ALIGN_TOP_LEFT, 0, 32);

    lv_obj_t *bl_title = lv_label_create(c_tch);
    lv_label_set_text(bl_title, "Backlight:");
    lv_obj_set_style_text_font(bl_title, &lv_font_montserrat_14, 0);
    lv_obj_set_style_text_color(bl_title, COL_MUTED, 0);
    lv_obj_align(bl_title, LV_ALIGN_BOTTOM_LEFT, 0, -34);

    s_lbl_quick_bl = lv_label_create(c_tch);
    lv_obj_set_style_text_font(s_lbl_quick_bl, &lv_font_montserrat_16, 0);
    lv_obj_set_style_text_color(s_lbl_quick_bl, COL_ACCENT, 0);
    lv_obj_align(s_lbl_quick_bl, LV_ALIGN_BOTTOM_RIGHT, 0, -34);

    s_slider_quick_bl = lv_slider_create(c_tch);
    lv_slider_set_range(s_slider_quick_bl, 5, 100);
    lv_obj_set_size(s_slider_quick_bl, 344, 14);
    lv_obj_align(s_slider_quick_bl, LV_ALIGN_BOTTOM_MID, 0, -6);
    lv_obj_add_event_cb(s_slider_quick_bl, on_bl_slider_event, LV_EVENT_ALL, NULL);
}

static void build_display_tab(lv_obj_t *tab)
{
    lv_obj_set_style_pad_all(tab, 12, 0);
    lv_obj_clear_flag(tab, LV_OBJ_FLAG_SCROLLABLE);

    /* Left Card: Backlight & RGB565 Color Test */
    lv_obj_t *c_bl = create_card(tab, "Backlight & RGB565 Color Check", 378, 358);
    lv_obj_align(c_bl, LV_ALIGN_TOP_LEFT, 0, 0);

    s_lbl_disp_bl = lv_label_create(c_bl);
    lv_obj_set_style_text_font(s_lbl_disp_bl, &lv_font_montserrat_24, 0);
    lv_obj_set_style_text_color(s_lbl_disp_bl, COL_ACCENT, 0);
    lv_obj_align(s_lbl_disp_bl, LV_ALIGN_TOP_RIGHT, 0, 28);

    lv_obj_t *lbl_pwm = lv_label_create(c_bl);
    lv_label_set_text(lbl_pwm, "PWM Brightness (GPIO21)");
    lv_obj_set_style_text_color(lbl_pwm, COL_TEXT, 0);
    lv_obj_align(lbl_pwm, LV_ALIGN_TOP_LEFT, 0, 34);

    s_slider_disp_bl = lv_slider_create(c_bl);
    lv_slider_set_range(s_slider_disp_bl, 5, 100);
    lv_obj_set_size(s_slider_disp_bl, 344, 16);
    lv_obj_align(s_slider_disp_bl, LV_ALIGN_TOP_MID, 0, 72);
    lv_obj_add_event_cb(s_slider_disp_bl, on_bl_slider_event, LV_EVENT_ALL, NULL);

    /* Preset buttons */
    const uint8_t presets[4] = { 20, 50, 80, 100 };
    for (int i = 0; i < 4; i++) {
        lv_obj_t *btn = lv_btn_create(c_bl);
        lv_obj_set_size(btn, 78, 38);
        lv_obj_align(btn, LV_ALIGN_TOP_LEFT, i * 88, 108);
        lv_obj_set_style_bg_color(btn, COL_SURFACE_ALT, 0);
        lv_obj_add_event_cb(btn, on_bl_preset_click, LV_EVENT_CLICKED, (void *)(uintptr_t)presets[i]);
        lv_obj_t *l = lv_label_create(btn);
        char pbuf[8];
        snprintf(pbuf, sizeof(pbuf), "%u%%", presets[i]);
        lv_label_set_text(l, pbuf);
        lv_obj_center(l);
    }

    /* RGB565 Swatch Bar to verify Red/Green/Blue channel order */
    lv_obj_t *lbl_rgb = lv_label_create(c_bl);
    lv_label_set_text(lbl_rgb, "Channel Verification (Red / Green / Blue / White):");
    lv_obj_set_style_text_font(lbl_rgb, &lv_font_montserrat_14, 0);
    lv_obj_set_style_text_color(lbl_rgb, COL_MUTED, 0);
    lv_obj_align(lbl_rgb, LV_ALIGN_TOP_LEFT, 0, 174);

    const lv_color_t swatches[4] = {
        lv_color_hex(0xFF0000),
        lv_color_hex(0x00FF00),
        lv_color_hex(0x0000FF),
        lv_color_hex(0xFFFFFF),
    };
    const char *names[4] = { "RED", "GREEN", "BLUE", "WHITE" };
    for (int i = 0; i < 4; i++) {
        lv_obj_t *sw = lv_obj_create(c_bl);
        lv_obj_set_size(sw, 80, 96);
        lv_obj_align(sw, LV_ALIGN_TOP_LEFT, i * 88, 204);
        lv_obj_set_style_bg_color(sw, swatches[i], 0);
        lv_obj_set_style_border_width(sw, 0, 0);
        lv_obj_set_style_radius(sw, 6, 0);
        lv_obj_clear_flag(sw, LV_OBJ_FLAG_SCROLLABLE);

        lv_obj_t *l = lv_label_create(sw);
        lv_label_set_text(l, names[i]);
        lv_obj_set_style_text_font(l, &lv_font_montserrat_14, 0);
        lv_obj_set_style_text_color(l, (i == 1 || i == 3) ? lv_color_black() : lv_color_white(), 0);
        lv_obj_center(l);
    }

    /* Right Card: Interactive Touch Test Pad */
    lv_obj_t *c_pad = create_card(tab, "Touch Test Pad (Drag Finger)", 378, 358);
    lv_obj_align(c_pad, LV_ALIGN_TOP_RIGHT, 0, 0);

    lv_obj_t *pad = lv_obj_create(c_pad);
    lv_obj_set_size(pad, 350, 266);
    lv_obj_align(pad, LV_ALIGN_TOP_MID, 0, 30);
    lv_obj_set_style_bg_color(pad, COL_BG, 0);
    lv_obj_set_style_border_color(pad, COL_ACCENT, 0);
    lv_obj_set_style_border_width(pad, 1, 0);
    lv_obj_set_style_radius(pad, 8, 0);
    lv_obj_set_style_pad_all(pad, 0, 0);
    lv_obj_clear_flag(pad, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_event_cb(pad, on_touch_pad_event, LV_EVENT_PRESSING, NULL);
    lv_obj_add_event_cb(pad, on_touch_pad_event, LV_EVENT_PRESSED, NULL);

    s_touch_dot = lv_obj_create(pad);
    lv_obj_set_size(s_touch_dot, 16, 16);
    lv_obj_set_style_radius(s_touch_dot, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_bg_color(s_touch_dot, COL_ACCENT, 0);
    lv_obj_set_style_border_width(s_touch_dot, 0, 0);
    lv_obj_add_flag(s_touch_dot, LV_OBJ_FLAG_HIDDEN);

    s_lbl_touch_pad = lv_label_create(c_pad);
    lv_label_set_text(s_lbl_touch_pad, "Touch anywhere inside the box");
    lv_obj_set_style_text_font(s_lbl_touch_pad, &lv_font_montserrat_14, 0);
    lv_obj_set_style_text_color(s_lbl_touch_pad, COL_MUTED, 0);
    lv_obj_align(s_lbl_touch_pad, LV_ALIGN_BOTTOM_MID, 0, -2);
}

static void build_wifi_tab(lv_obj_t *tab)
{
    lv_obj_set_style_pad_all(tab, 12, 0);
    lv_obj_clear_flag(tab, LV_OBJ_FLAG_SCROLLABLE);

    /* Top control bar */
    s_lbl_wifi_status = lv_label_create(tab);
    lv_label_set_text(s_lbl_wifi_status, "Wi-Fi initializing...");
    lv_obj_set_style_text_font(s_lbl_wifi_status, &lv_font_montserrat_14, 0);
    lv_obj_set_style_text_color(s_lbl_wifi_status, COL_TEXT, 0);
    lv_obj_align(s_lbl_wifi_status, LV_ALIGN_TOP_LEFT, 0, 10);

    s_btn_wifi_scan = lv_btn_create(tab);
    lv_obj_set_size(s_btn_wifi_scan, 145, 38);
    lv_obj_align(s_btn_wifi_scan, LV_ALIGN_TOP_RIGHT, -130, 0);
    lv_obj_set_style_bg_color(s_btn_wifi_scan, COL_ACCENT, 0);
    lv_obj_add_event_cb(s_btn_wifi_scan, on_wifi_scan_click, LV_EVENT_CLICKED, NULL);
    lv_obj_t *ls = lv_label_create(s_btn_wifi_scan);
    lv_label_set_text(ls, "Scan Networks");
    lv_obj_set_style_text_color(ls, COL_BG, 0);
    lv_obj_center(ls);

    lv_obj_t *btn_disc = lv_btn_create(tab);
    lv_obj_set_size(btn_disc, 118, 38);
    lv_obj_align(btn_disc, LV_ALIGN_TOP_RIGHT, 0, 0);
    lv_obj_set_style_bg_color(btn_disc, COL_SURFACE_ALT, 0);
    lv_obj_add_event_cb(btn_disc, on_wifi_disconnect_click, LV_EVENT_CLICKED, NULL);
    lv_obj_t *ld = lv_label_create(btn_disc);
    lv_label_set_text(ld, "Disconnect");
    lv_obj_center(ld);

    /* Scrollable AP list */
    s_wifi_list = lv_list_create(tab);
    lv_obj_set_size(s_wifi_list, 772, 304);
    lv_obj_align(s_wifi_list, LV_ALIGN_BOTTOM_MID, 0, 0);
    lv_obj_set_style_bg_color(s_wifi_list, COL_SURFACE, 0);
    lv_obj_set_style_border_color(s_wifi_list, COL_BORDER, 0);
    lv_list_add_text(s_wifi_list, "Tap 'Scan Networks' to discover 2.4 GHz Wi-Fi APs.");
}

static void build_system_tab(lv_obj_t *tab)
{
    lv_obj_set_style_pad_all(tab, 12, 0);
    lv_obj_clear_flag(tab, LV_OBJ_FLAG_SCROLLABLE);

    lv_obj_t *c_pins = create_card(tab, "Panda Touch Verified GPIO Pinout", 540, 358);
    lv_obj_align(c_pins, LV_ALIGN_TOP_LEFT, 0, 0);

    lv_obj_t *lbl = lv_label_create(c_pins);
    lv_label_set_text(lbl,
        "RGB LCD (DE Mode, 800x480 @ 14.8 MHz)\n"
        "  PCLK: GPIO5   |  DE: GPIO38   |  RST: GPIO46\n"
        "  R[0..4]: GPIO 6, 7, 8, 9, 10\n"
        "  G[0..5]: GPIO 11, 12, 13, 14, 15, 16\n"
        "  B[0..4]: GPIO 17, 18, 48, 47, 39\n"
        "\n"
        "Backlight PWM (LEDC):   GPIO21 (5 kHz, 10-bit)\n"
        "GT911 Touch (I2C0):     SCL=GPIO1, SDA=GPIO2, INT=40, RST=41\n"
        "Panda Sense (I2C1):     SCL=GPIO3, SDA=GPIO4 (AHT30 @ 0x38)\n"
        "USB-A Host (OTG):       D-=GPIO19, D+=GPIO20\n"
        "USB-C Flash/Serial:     CH340K -> UART0 (115200 bps)"
    );
    lv_obj_set_style_text_font(lbl, &lv_font_montserrat_14, 0);
    lv_obj_set_style_text_color(lbl, COL_TEXT, 0);
    lv_obj_set_style_text_line_space(lbl, 6, 0);
    lv_obj_align(lbl, LV_ALIGN_TOP_LEFT, 0, 34);

    lv_obj_t *c_act = create_card(tab, "Actions", 216, 358);
    lv_obj_align(c_act, LV_ALIGN_TOP_RIGHT, 0, 0);

    lv_obj_t *btn_reb = lv_btn_create(c_act);
    lv_obj_set_size(btn_reb, 184, 48);
    lv_obj_align(btn_reb, LV_ALIGN_TOP_MID, 0, 42);
    lv_obj_set_style_bg_color(btn_reb, COL_RED, 0);
    lv_obj_add_event_cb(btn_reb, on_reboot_click, LV_EVENT_CLICKED, NULL);
    lv_obj_t *lr = lv_label_create(btn_reb);
    lv_label_set_text(lr, LV_SYMBOL_POWER "  Reboot Device");
    lv_obj_center(lr);

    lv_obj_t *note = lv_label_create(c_act);
    lv_label_set_text(note,
        "Custom ESP-IDF v5\nstarter firmware.\n\n"
        "Edit ui_dashboard.c\nand board_config.h\nto build your own\nPanda Touch app.");
    lv_obj_set_style_text_font(note, &lv_font_montserrat_14, 0);
    lv_obj_set_style_text_color(note, COL_MUTED, 0);
    lv_obj_set_style_text_line_space(note, 4, 0);
    lv_obj_align(note, LV_ALIGN_BOTTOM_LEFT, 0, -6);
}

/* ---------------- Public Entrypoint ---------------- */
esp_err_t ui_dashboard_init(void)
{
    if (!display_lvgl_lock(2000)) {
        return ESP_ERR_TIMEOUT;
    }

    lv_obj_t *scr = lv_scr_act();
    lv_obj_set_style_bg_color(scr, COL_BG, 0);
    lv_obj_set_style_bg_opa(scr, LV_OPA_COVER, 0);
    lv_obj_clear_flag(scr, LV_OBJ_FLAG_SCROLLABLE);

    /* Top Status Bar */
    lv_obj_t *bar = lv_obj_create(scr);
    lv_obj_set_size(bar, PANDA_LCD_H_RES, 44);
    lv_obj_align(bar, LV_ALIGN_TOP_MID, 0, 0);
    lv_obj_set_style_bg_color(bar, COL_SURFACE, 0);
    lv_obj_set_style_border_width(bar, 0, 0);
    lv_obj_set_style_radius(bar, 0, 0);
    lv_obj_set_style_pad_hor(bar, 14, 0);
    lv_obj_set_style_pad_ver(bar, 0, 0);
    lv_obj_clear_flag(bar, LV_OBJ_FLAG_SCROLLABLE);

    lv_obj_t *lbl_brand = lv_label_create(bar);
    lv_label_set_text(lbl_brand, PANDA_FW_NAME " v" PANDA_FW_VERSION);
    lv_obj_set_style_text_font(lbl_brand, &lv_font_montserrat_16, 0);
    lv_obj_set_style_text_color(lbl_brand, COL_ACCENT, 0);
    lv_obj_align(lbl_brand, LV_ALIGN_LEFT_MID, 0, 0);

    s_lbl_top_sensor = lv_label_create(bar);
    lv_label_set_text(s_lbl_top_sensor, "Sense: N/A");
    lv_obj_set_style_text_font(s_lbl_top_sensor, &lv_font_montserrat_14, 0);
    lv_obj_set_style_text_color(s_lbl_top_sensor, COL_TEXT, 0);
    lv_obj_align(s_lbl_top_sensor, LV_ALIGN_CENTER, -30, 0);

    s_lbl_top_wifi = lv_label_create(bar);
    lv_label_set_text(s_lbl_top_wifi, LV_SYMBOL_WIFI " Offline");
    lv_obj_set_style_text_font(s_lbl_top_wifi, &lv_font_montserrat_14, 0);
    lv_obj_set_style_text_color(s_lbl_top_wifi, COL_MUTED, 0);
    lv_obj_align(s_lbl_top_wifi, LV_ALIGN_RIGHT_MID, -88, 0);

    s_lbl_top_uptime = lv_label_create(bar);
    lv_label_set_text(s_lbl_top_uptime, "00:00:00");
    lv_obj_set_style_text_font(s_lbl_top_uptime, &lv_font_montserrat_14, 0);
    lv_obj_set_style_text_color(s_lbl_top_uptime, COL_MUTED, 0);
    lv_obj_align(s_lbl_top_uptime, LV_ALIGN_RIGHT_MID, 0, 0);

    /* Main TabView */
    lv_obj_t *tv = lv_tabview_create(scr, LV_DIR_TOP, 52);
    lv_obj_set_size(tv, PANDA_LCD_H_RES, PANDA_LCD_V_RES - 44);
    lv_obj_align(tv, LV_ALIGN_BOTTOM_MID, 0, 0);
    lv_obj_set_style_bg_color(tv, COL_BG, 0);

    lv_obj_t *tab_btns = lv_tabview_get_tab_btns(tv);
    lv_obj_set_style_bg_color(tab_btns, COL_SURFACE_ALT, 0);
    lv_obj_set_style_text_color(tab_btns, COL_MUTED, 0);
    lv_obj_set_style_text_color(tab_btns, COL_ACCENT, LV_PART_ITEMS | LV_STATE_CHECKED);
    lv_obj_set_style_border_color(tab_btns, COL_ACCENT, LV_PART_ITEMS | LV_STATE_CHECKED);
    lv_obj_set_style_border_side(tab_btns, LV_BORDER_SIDE_BOTTOM, LV_PART_ITEMS | LV_STATE_CHECKED);
    lv_obj_set_style_border_width(tab_btns, 3, LV_PART_ITEMS | LV_STATE_CHECKED);
    lv_obj_set_style_text_font(tab_btns, &lv_font_montserrat_16, 0);

    lv_obj_t *t_overview = lv_tabview_add_tab(tv, "Overview");
    lv_obj_t *t_display  = lv_tabview_add_tab(tv, "Display & Touch");
    lv_obj_t *t_wifi     = lv_tabview_add_tab(tv, "Wi-Fi");
    lv_obj_t *t_system   = lv_tabview_add_tab(tv, "System");

    build_overview_tab(t_overview);
    build_display_tab(t_display);
    build_wifi_tab(t_wifi);
    build_system_tab(t_system);

    /* Sync initial brightness sliders */
    apply_brightness(backlight_get_percent(), false);

    /* 1 Hz UI refresh timer */
    lv_timer_create(ui_refresh_timer_cb, 1000, NULL);

    display_lvgl_unlock();

    /* Start background sensor polling task (keeps 85ms I2C wait off the LVGL thread) */
    xTaskCreatePinnedToCore(sensor_poll_task, "aht30_poll", 3072, NULL, 3, NULL, 0);

    ESP_LOGI(TAG, "Starter dashboard UI ready");
    return ESP_OK;
}
