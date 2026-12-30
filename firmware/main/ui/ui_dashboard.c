#include "ui_dashboard.h"
#include "board_config.h"
#include "bambu/bambu_discovery.h"
#include "bambu/bambu_mqtt.h"
#include "bambu/bambu_store.h"
#include "bambu/bambu_thumb.h"
#include "bambu/bambuddy_client.h"
#include "bambu/branch_client.h"
#include "bambu/cam_snaps.h"
#include "drivers/backlight.h"
#include "drivers/display_rgb.h"
#include "drivers/ota_server.h"
#include "drivers/sensor_aht30.h"
#include "drivers/touch_gt911.h"
#include "drivers/wifi_manager.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include "esp_chip_info.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_psram.h"
#include "esp_system.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "lvgl.h"

static const char *TAG = "ui_dash";

/* Theme palette (Bambu / Panda Touch dark theme) */
#define COL_BG          lv_color_hex(0x0E1117)
#define COL_SURFACE     lv_color_hex(0x181D27)
#define COL_SURFACE_ALT lv_color_hex(0x222938)
#define COL_BORDER      lv_color_hex(0x2D3648)
#define COL_ACCENT      lv_color_hex(0x00AE42) /* Bambu Green */
#define COL_BLUE        lv_color_hex(0x38BDF8)
#define COL_AMBER       lv_color_hex(0xF59E0B)
#define COL_RED         lv_color_hex(0xEF4444)
#define COL_TEXT        lv_color_hex(0xF1F5F9)
#define COL_MUTED       lv_color_hex(0x94A3B8)

#define NUM_PAGES 8

/* Navigation & top bar */
static lv_obj_t *s_pages[NUM_PAGES]     = {0};
static lv_obj_t *s_nav_btns[NUM_PAGES]  = {0};
static int       s_active_page          = 0;

static lv_obj_t *s_lbl_top_printer      = NULL;
static lv_obj_t *s_lbl_top_notif        = NULL;
static lv_obj_t *s_lbl_top_sys          = NULL;
static lv_obj_t *s_lbl_top_wifi         = NULL;
static lv_obj_t *s_lbl_top_clock        = NULL;

/* Home page */
static lv_obj_t *s_lbl_job_name         = NULL;
static lv_obj_t *s_lbl_job_state        = NULL;
static lv_obj_t *s_bar_progress         = NULL;
static lv_obj_t *s_lbl_progress_pct     = NULL;
static lv_obj_t *s_lbl_job_meta         = NULL;
static lv_obj_t *s_btn_pause_resume     = NULL;
static lv_obj_t *s_spd_btns[4]          = {0};
static lv_obj_t *s_img_thumb            = NULL;
static lv_obj_t *s_lbl_home_nozzle      = NULL;
static lv_obj_t *s_lbl_home_bed         = NULL;
static lv_obj_t *s_lbl_home_amb_temp    = NULL;
static lv_obj_t *s_lbl_home_amb_hum     = NULL;
static lv_obj_t *s_sw_light             = NULL;

/* Embedded chibi cyberpunk panda idle mascot (160x160 PNG in Flash DROM) */
extern const uint8_t panda_idle_png_start[] asm("_binary_panda_idle_png_start");
extern const uint8_t panda_idle_png_end[]   asm("_binary_panda_idle_png_end");
static lv_img_dsc_t  s_idle_png_dsc     = {0};

/* Cached LVGL PNG current-layer image */
static uint8_t      *s_lv_png_buf       = NULL;
static lv_img_dsc_t  s_lv_png_dsc       = {0};
static uint32_t      s_lv_thumb_ver     = 0;
static bool          s_showing_idle     = false;

/* Control page */
static float     s_jog_step_mm          = 10.0f;
static lv_obj_t *s_step_btns[3]         = {0};
static lv_obj_t *s_lbl_ctrl_nozzle      = NULL;
static lv_obj_t *s_lbl_ctrl_bed         = NULL;
static lv_obj_t *s_sl_fan_part          = NULL;
static lv_obj_t *s_sl_fan_aux           = NULL;
static lv_obj_t *s_sl_fan_ch            = NULL;
static lv_obj_t *s_lbl_fan_part         = NULL;
static lv_obj_t *s_lbl_fan_aux          = NULL;
static lv_obj_t *s_lbl_fan_ch           = NULL;
static int       s_target_nozzle_cache  = 0;
static int       s_target_bed_cache     = 0;

/* Home page filaments card (4 AMS slots + Ext) */
static lv_obj_t *s_home_fil_btn[5]      = {0};
static lv_obj_t *s_home_fil_spool[5]    = {0};
static lv_obj_t *s_home_fil_mat[5]      = {0};

/* AMS page */
static lv_obj_t *s_lbl_ams_hdr          = NULL;
static lv_obj_t *s_ams_cards[4]         = {0};
static lv_obj_t *s_ams_swatch[4]        = {0};
static lv_obj_t *s_ams_mat[4]           = {0};
static lv_obj_t *s_ams_rem[4]           = {0};
static lv_obj_t *s_lbl_ext_spool        = NULL;

/* Printers page */
static lv_obj_t *s_saved_list           = NULL;
static lv_obj_t *s_disc_list            = NULL;
static lv_obj_t *s_lbl_web_hint         = NULL;
static size_t    s_last_disc_count      = 999;

/* Printer edit modal */
static lv_obj_t *s_pmodal               = NULL;
static lv_obj_t *s_ta_pname             = NULL;
static lv_obj_t *s_ta_pip               = NULL;
static lv_obj_t *s_ta_pserial           = NULL;
static lv_obj_t *s_ta_pcode             = NULL;
static lv_obj_t *s_pkb                  = NULL;
static size_t    s_edit_slot            = 0;
static size_t    s_delete_slot          = 0;

/* Filament edit modal */
static lv_obj_t *s_fmodal               = NULL;
static int       s_fil_ams_id           = 0;
static int       s_fil_tray_id          = 0;
static int       s_fil_mat_idx          = 0;
static int       s_fil_col_idx          = 0;
static lv_obj_t *s_fil_mat_btns[8]      = {0};
static lv_obj_t *s_fil_col_btns[12]     = {0};

/* Notification detail modal */
static lv_obj_t *s_nmodal               = NULL;

/* Buddy (Bambuddy) page & config modal */
static lv_obj_t *s_lbl_buddy_hdr        = NULL;
static lv_obj_t *s_lbl_buddy_stats      = NULL;
static lv_obj_t *s_lbl_buddy_printers   = NULL;
static lv_obj_t *s_lbl_buddy_queue      = NULL;
static lv_obj_t *s_lbl_buddy_archives   = NULL;
static lv_obj_t *s_bmodal               = NULL;
static lv_obj_t *s_ta_bhost             = NULL;
static lv_obj_t *s_ta_bkey              = NULL;
static lv_obj_t *s_bkb                  = NULL;

/* Branch Plus page & config modal */
static lv_obj_t *s_lbl_branch_hdr       = NULL;
static lv_obj_t *s_br_usb_btn[5]        = {0};
static lv_obj_t *s_br_usb_st[5]         = {0};
static lv_obj_t *s_br_usb_warn[5]       = {0};
static lv_obj_t *s_br_mx_btn[5]         = {0};
static lv_obj_t *s_br_mx_st[5]          = {0};
static lv_obj_t *s_br_mx_warn[5]        = {0};
static lv_obj_t *s_brmodal              = NULL;
static lv_obj_t *s_ta_brhost            = NULL;
static lv_obj_t *s_brkb                 = NULL;
static lv_obj_t *s_br_btn_direct        = NULL;
static lv_obj_t *s_br_btn_esphome       = NULL;
static branch_mode_t s_br_edit_mode     = BRANCH_MODE_DIRECT;

/* Cam Snaps page, lightbox & config modal */
static lv_obj_t *s_lbl_snaps_hdr        = NULL;
static lv_obj_t *s_lbl_snaps_meta       = NULL;
static lv_obj_t *s_img_snaps_preview    = NULL;
static lv_obj_t *s_snap_lightbox        = NULL;
static lv_obj_t *s_img_snap_big         = NULL;
static lv_obj_t *s_lbl_snap_big_hdr     = NULL;
static lv_obj_t *s_csmodal              = NULL;
static lv_obj_t *s_ta_csurl             = NULL;
static lv_obj_t *s_cskb                 = NULL;
static lv_obj_t *s_cs_iv_btns[4]        = {0};
static lv_obj_t *s_cs_btn_http          = NULL;
static lv_obj_t *s_cs_btn_rtsp          = NULL;
static lv_obj_t *s_cs_lbl_note          = NULL;
static cam_snaps_mode_t s_cs_edit_mode  = CAM_SNAPS_MODE_HTTP;
static uint16_t  s_cs_edit_iv           = 5;
static uint8_t  *s_lv_snap_buf          = NULL;
static lv_img_dsc_t s_lv_snap_dsc       = {0};
static uint32_t  s_lv_snap_ver          = 0;
static uint16_t  s_lv_snap_w            = 0;
static uint16_t  s_lv_snap_h            = 0;
static bool      s_showing_camsnap      = false;

/* Settings page */
static lv_obj_t *s_card_wifi            = NULL;
static lv_obj_t *s_card_power           = NULL;
static lv_obj_t *s_lbl_wifi_status      = NULL;
static lv_obj_t *s_wifi_list            = NULL;
static lv_obj_t *s_btn_wifi_scan        = NULL;
static lv_obj_t *s_lbl_bri_hdr          = NULL;
static lv_obj_t *s_lbl_bri_val          = NULL;
static lv_obj_t *s_slider_bl            = NULL;
static lv_obj_t *s_lbl_bl_hdr           = NULL;
static lv_obj_t *s_lbl_sleep_hdr        = NULL;
static lv_obj_t *s_bl_tmo_btns[5]       = {0};
static lv_obj_t *s_sleep_btns[3]        = {0};
static int       s_wifi_layout_mode     = -1; /* -1=unset, 0=expanded wifi, 1=compact wifi */
static lv_obj_t *s_lbl_sys_hw           = NULL;
static lv_obj_t *s_lbl_ota_info         = NULL;
static lv_obj_t *s_btn_switch_slot      = NULL;
static lv_obj_t *s_wifi_modal           = NULL;
static lv_obj_t *s_ta_wifi_pass         = NULL;
static char      s_selected_ssid[33]    = {0};
static bool      s_prev_scanning        = false;
static bool      s_wifi_list_dirty      = false;

/* Shared state */
static aht30_reading_t s_latest_env     = {0};
static bool            s_auto_connected = false;
static bool            s_syncing_ui     = false;

/* Forward declarations */
static void refresh_saved_printers_list(void);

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
    lv_obj_set_style_pad_all(card, 10, 0);
    lv_obj_clear_flag(card, LV_OBJ_FLAG_SCROLLABLE);

    if (title && title[0] != '\0') {
        lv_obj_t *lbl = lv_label_create(card);
        lv_label_set_text(lbl, title);
        lv_obj_set_style_text_font(lbl, &lv_font_montserrat_14, 0);
        lv_obj_set_style_text_color(lbl, COL_MUTED, 0);
        lv_obj_align(lbl, LV_ALIGN_TOP_LEFT, 0, 0);
    }
    return card;
}

static lv_obj_t *create_btn(lv_obj_t *parent, const char *text, lv_coord_t w, lv_coord_t h,
                            lv_color_t bg, lv_color_t fg, lv_event_cb_t cb, void *user_data)
{
    lv_obj_t *btn = lv_btn_create(parent);
    lv_obj_set_size(btn, w, h);
    lv_obj_set_style_bg_color(btn, bg, 0);
    lv_obj_set_style_radius(btn, 8, 0);
    lv_obj_set_style_shadow_width(btn, 0, 0);
    if (cb) {
        lv_obj_add_event_cb(btn, cb, LV_EVENT_CLICKED, user_data);
    }
    lv_obj_t *lbl = lv_label_create(btn);
    lv_label_set_text(lbl, text);
    lv_obj_set_style_text_color(lbl, fg, 0);
    lv_obj_set_style_text_font(lbl, &lv_font_montserrat_14, 0);
    lv_obj_center(lbl);
    return btn;
}

/* ---------------- Page Switching ---------------- */
static void select_page(int idx)
{
    if (idx < 0 || idx >= NUM_PAGES) return;
    s_active_page = idx;
    for (int i = 0; i < NUM_PAGES; i++) {
        if (s_pages[i]) {
            if (i == idx) lv_obj_clear_flag(s_pages[i], LV_OBJ_FLAG_HIDDEN);
            else          lv_obj_add_flag(s_pages[i], LV_OBJ_FLAG_HIDDEN);
        }
        if (s_nav_btns[i]) {
            lv_obj_set_style_bg_color(s_nav_btns[i], (i == idx) ? COL_ACCENT : COL_SURFACE, 0);
            lv_obj_t *lbl = lv_obj_get_child(s_nav_btns[i], 0);
            if (lbl) lv_obj_set_style_text_color(lbl, (i == idx) ? COL_BG : COL_MUTED, 0);
        }
    }
}

static void on_nav_click(lv_event_t *e)
{
    int idx = (int)(intptr_t)lv_event_get_user_data(e);
    select_page(idx);
}

/* ---------------- Home Callbacks ---------------- */
static void on_pause_resume_click(lv_event_t *e)
{
    (void)e;
    bambu_telemetry_t tel;
    bambu_mqtt_get_telemetry(&tel);
    if (strcmp(tel.gcode_state, "PAUSE") == 0) {
        bambu_mqtt_resume();
    } else {
        bambu_mqtt_pause();
    }
}

static void on_stop_confirm_cb(lv_event_t *e)
{
    lv_obj_t *mbox = lv_event_get_current_target(e);
    const char *txt = lv_msgbox_get_active_btn_text(mbox);
    if (txt && strcmp(txt, "Stop") == 0) {
        bambu_mqtt_stop();
    }
    lv_msgbox_close(mbox);
}

static void on_stop_click(lv_event_t *e)
{
    (void)e;
    static const char *btns[] = { "Cancel", "Stop", "" };
    lv_obj_t *mbox = lv_msgbox_create(NULL, "Stop Print?", "Cancel the current print job?", btns, false);
    lv_obj_center(mbox);
    lv_obj_add_event_cb(mbox, on_stop_confirm_cb, LV_EVENT_VALUE_CHANGED, NULL);
}

static void on_speed_click(lv_event_t *e)
{
    int lvl = (int)(intptr_t)lv_event_get_user_data(e);
    bambu_mqtt_set_speed(lvl);
}

static void on_light_toggle(lv_event_t *e)
{
    if (s_syncing_ui) return;
    lv_obj_t *sw = lv_event_get_target(e);
    bool on = lv_obj_has_state(sw, LV_STATE_CHECKED);
    bambu_mqtt_set_chamber_light(on);
}

static void on_thermal_btn_click(lv_event_t *e)
{
    (void)e;
    select_page(1); /* Jump to Control screen */
}

static void on_open_ams_click(lv_event_t *e)
{
    (void)e;
    select_page(2); /* Jump to AMS screen */
}

/* ---------------- Control Callbacks ---------------- */
static void on_step_click(lv_event_t *e)
{
    int idx = (int)(intptr_t)lv_event_get_user_data(e);
    const float steps[3] = { 1.0f, 10.0f, 50.0f };
    s_jog_step_mm = steps[idx];
    for (int i = 0; i < 3; i++) {
        if (s_step_btns[i]) {
            lv_obj_set_style_bg_color(s_step_btns[i], (i == idx) ? COL_ACCENT : COL_SURFACE_ALT, 0);
            lv_obj_t *l = lv_obj_get_child(s_step_btns[i], 0);
            if (l) lv_obj_set_style_text_color(l, (i == idx) ? COL_BG : COL_TEXT, 0);
        }
    }
}

static void on_jog_click(lv_event_t *e)
{
    int code = (int)(intptr_t)lv_event_get_user_data(e);
    switch (code) {
        case 1: bambu_mqtt_jog('Y', +s_jog_step_mm); break;
        case 2: bambu_mqtt_jog('Y', -s_jog_step_mm); break;
        case 3: bambu_mqtt_jog('X', -s_jog_step_mm); break;
        case 4: bambu_mqtt_jog('X', +s_jog_step_mm); break;
        case 5: bambu_mqtt_jog('Z', +s_jog_step_mm); break;
        case 6: bambu_mqtt_jog('Z', -s_jog_step_mm); break;
        case 7: bambu_mqtt_home_all();               break;
        case 8: bambu_mqtt_extrude(+10.0f);          break;
        case 9: bambu_mqtt_extrude(-10.0f);          break;
        default: break;
    }
}

static void on_temp_nudge(lv_event_t *e)
{
    int code = (int)(intptr_t)lv_event_get_user_data(e);
    /* code: 100+delta = nozzle, 200+delta = bed, 1000 = nozzle off, 2000 = bed off */
    if (code == 1000) {
        s_target_nozzle_cache = 0;
        bambu_mqtt_set_nozzle_temp(0);
    } else if (code == 2000) {
        s_target_bed_cache = 0;
        bambu_mqtt_set_bed_temp(0);
    } else if (code >= 100 && code < 200) {
        int delta = code - 150;
        s_target_nozzle_cache += delta;
        if (s_target_nozzle_cache < 0) s_target_nozzle_cache = 0;
        if (s_target_nozzle_cache > 300) s_target_nozzle_cache = 300;
        bambu_mqtt_set_nozzle_temp(s_target_nozzle_cache);
    } else if (code >= 200 && code < 300) {
        int delta = code - 250;
        s_target_bed_cache += delta;
        if (s_target_bed_cache < 0) s_target_bed_cache = 0;
        if (s_target_bed_cache > 120) s_target_bed_cache = 120;
        bambu_mqtt_set_bed_temp(s_target_bed_cache);
    }
}

static void on_fan_slider_event(lv_event_t *e)
{
    if (s_syncing_ui) return;
    lv_event_code_t code = lv_event_get_code(e);
    int fan_id = (int)(intptr_t)lv_event_get_user_data(e);
    lv_obj_t *sl = lv_event_get_target(e);
    int val = (int)lv_slider_get_value(sl);

    char buf[16];
    snprintf(buf, sizeof(buf), "%d%%", val);
    if (fan_id == 1 && s_lbl_fan_part) lv_label_set_text(s_lbl_fan_part, buf);
    if (fan_id == 2 && s_lbl_fan_aux)  lv_label_set_text(s_lbl_fan_aux, buf);
    if (fan_id == 3 && s_lbl_fan_ch)   lv_label_set_text(s_lbl_fan_ch, buf);

    if (code == LV_EVENT_RELEASED) {
        bambu_mqtt_set_fan(fan_id, val);
    }
}

/* ---------------- AMS Callbacks ---------------- */
static void on_ams_load_click(lv_event_t *e)
{
    int slot = (int)(intptr_t)lv_event_get_user_data(e);
    bambu_telemetry_t tel;
    bambu_mqtt_get_telemetry(&tel);
    int temp = 220;
    if (slot == 254) {
        if (tel.vt_tray.temp_max >= 180) temp = tel.vt_tray.temp_max;
    } else if (slot >= 0 && slot < 4 && tel.ams[0].trays[slot].temp_max >= 180) {
        temp = tel.ams[0].trays[slot].temp_max;
    }
    bambu_mqtt_ams_load(slot, temp);
}

static void on_ams_unload_click(lv_event_t *e)
{
    (void)e;
    bambu_mqtt_ams_unload();
}

/* ---------------- Filament Type & Color Popup ---------------- */
static const char *s_fil_materials[8] = {
    "PLA", "PETG", "ABS", "ASA", "TPU", "PA-CF", "PC", "PVA"
};
static const uint32_t s_fil_colors[12] = {
    0xFFFFFF, 0x161616, 0x8E9089, 0xC12E1F,
    0xFF6A13, 0xF4EE2A, 0x00AE42, 0x00B1B7,
    0x0A2989, 0x5E43B7, 0xF55A74, 0x7D4E2D
};

static void close_filament_modal(void)
{
    if (s_fmodal) {
        lv_obj_del(s_fmodal);
        s_fmodal = NULL;
    }
}

static void update_filament_modal_highlights(void)
{
    for (int i = 0; i < 8; i++) {
        if (!s_fil_mat_btns[i]) continue;
        bool sel = (i == s_fil_mat_idx);
        lv_obj_set_style_bg_color(s_fil_mat_btns[i], sel ? COL_ACCENT : COL_SURFACE_ALT, 0);
        lv_obj_t *l = lv_obj_get_child(s_fil_mat_btns[i], 0);
        if (l) lv_obj_set_style_text_color(l, sel ? COL_BG : COL_TEXT, 0);
    }
    for (int i = 0; i < 12; i++) {
        if (!s_fil_col_btns[i]) continue;
        bool sel = (i == s_fil_col_idx);
        lv_obj_set_style_border_color(s_fil_col_btns[i], sel ? COL_ACCENT : COL_BORDER, 0);
        lv_obj_set_style_border_width(s_fil_col_btns[i], sel ? 4 : 2, 0);
    }
}

static void on_fil_mat_click(lv_event_t *e)
{
    s_fil_mat_idx = (int)(intptr_t)lv_event_get_user_data(e);
    update_filament_modal_highlights();
}

static void on_fil_col_click(lv_event_t *e)
{
    s_fil_col_idx = (int)(intptr_t)lv_event_get_user_data(e);
    update_filament_modal_highlights();
}

static void on_fil_cancel(lv_event_t *e)
{
    (void)e;
    close_filament_modal();
}

static void on_fil_apply(lv_event_t *e)
{
    (void)e;
    bambu_mqtt_ams_set_filament(s_fil_ams_id, s_fil_tray_id,
                                s_fil_materials[s_fil_mat_idx],
                                s_fil_colors[s_fil_col_idx]);
    close_filament_modal();
}

static void open_filament_modal(int ams_id, int tray_id)
{
    close_filament_modal();
    s_fil_ams_id  = ams_id;
    s_fil_tray_id = tray_id;
    s_fil_mat_idx = 0;
    s_fil_col_idx = 0;

    bambu_telemetry_t tel;
    bambu_mqtt_get_telemetry(&tel);
    const bambu_ams_tray_t *tr = (tray_id == 254) ? &tel.vt_tray
                                : (tray_id >= 0 && tray_id < 4 ? &tel.ams[0].trays[tray_id] : NULL);
    if (tr && tr->present) {
        for (int i = 0; i < 8; i++) {
            if (strcmp(tr->material, s_fil_materials[i]) == 0) {
                s_fil_mat_idx = i;
                break;
            }
        }
        for (int i = 0; i < 12; i++) {
            if ((tr->color_rgb & 0xFFFFFF) == s_fil_colors[i]) {
                s_fil_col_idx = i;
                break;
            }
        }
    }

    s_fmodal = lv_obj_create(lv_layer_top());
    lv_obj_set_size(s_fmodal, PANDA_LCD_H_RES, PANDA_LCD_V_RES);
    lv_obj_set_style_bg_color(s_fmodal, lv_color_black(), 0);
    lv_obj_set_style_bg_opa(s_fmodal, LV_OPA_70, 0);
    lv_obj_set_style_border_width(s_fmodal, 0, 0);
    lv_obj_set_style_pad_all(s_fmodal, 0, 0);

    lv_obj_t *box = lv_obj_create(s_fmodal);
    lv_obj_set_size(box, 540, 344);
    lv_obj_center(box);
    lv_obj_set_style_bg_color(box, COL_SURFACE, 0);
    lv_obj_set_style_border_color(box, COL_ACCENT, 0);
    lv_obj_set_style_border_width(box, 2, 0);
    lv_obj_set_style_radius(box, 12, 0);
    lv_obj_set_style_pad_all(box, 16, 0);
    lv_obj_clear_flag(box, LV_OBJ_FLAG_SCROLLABLE);

    char hdr[48];
    if (tray_id == 254) snprintf(hdr, sizeof(hdr), "External Spool — Type & Color");
    else                snprintf(hdr, sizeof(hdr), "AMS Slot A%d — Type & Color", tray_id + 1);
    lv_obj_t *lbl = lv_label_create(box);
    lv_label_set_text(lbl, hdr);
    lv_obj_set_style_text_font(lbl, &lv_font_montserrat_20, 0);
    lv_obj_set_style_text_color(lbl, COL_TEXT, 0);
    lv_obj_align(lbl, LV_ALIGN_TOP_LEFT, 0, 0);

    /* Material Grid (2 rows x 4 cols) */
    for (int i = 0; i < 8; i++) {
        int r = i / 4, c = i % 4;
        s_fil_mat_btns[i] = create_btn(box, s_fil_materials[i], 116, 38,
                                       COL_SURFACE_ALT, COL_TEXT,
                                       on_fil_mat_click, (void *)(intptr_t)i);
        lv_obj_align(s_fil_mat_btns[i], LV_ALIGN_TOP_LEFT, c * 126, 38 + r * 46);
    }

    /* Color Swatches (2 rows x 6 cols) */
    for (int i = 0; i < 12; i++) {
        int r = i / 6, c = i % 6;
        lv_obj_t *sw = lv_btn_create(box);
        lv_obj_set_size(sw, 66, 44);
        lv_obj_set_style_radius(sw, 8, 0);
        lv_obj_set_style_bg_color(sw, lv_color_hex(s_fil_colors[i]), 0);
        lv_obj_set_style_shadow_width(sw, 0, 0);
        lv_obj_align(sw, LV_ALIGN_TOP_LEFT, c * 84 + 4, 144 + r * 54);
        lv_obj_add_event_cb(sw, on_fil_col_click, LV_EVENT_CLICKED, (void *)(intptr_t)i);
        s_fil_col_btns[i] = sw;
    }

    lv_obj_t *bc = create_btn(box, "Cancel", 120, 42, COL_SURFACE_ALT, COL_TEXT, on_fil_cancel, NULL);
    lv_obj_align(bc, LV_ALIGN_BOTTOM_LEFT, 0, 0);
    lv_obj_t *ba = create_btn(box, "Apply", 150, 42, COL_ACCENT, COL_BG, on_fil_apply, NULL);
    lv_obj_align(ba, LV_ALIGN_BOTTOM_RIGHT, 0, 0);

    update_filament_modal_highlights();
}

static void on_ams_slot_card_click(lv_event_t *e)
{
    int tray_id = (int)(intptr_t)lv_event_get_user_data(e);
    open_filament_modal(tray_id == 254 ? 255 : 0, tray_id);
}

/* ---------------- Notification Detail Popup ---------------- */
static void close_notif_modal(void)
{
    if (s_nmodal) {
        lv_obj_del(s_nmodal);
        s_nmodal = NULL;
    }
}

static void on_notif_close(lv_event_t *e)
{
    (void)e;
    close_notif_modal();
}

static void on_notif_clear(lv_event_t *e)
{
    (void)e;
    bambu_mqtt_clear_error();
    close_notif_modal();
}

/* ---------------- Bambuddy Config Modal ---------------- */
static void close_buddy_modal(void)
{
    if (s_bmodal) {
        lv_obj_del(s_bmodal);
        s_bmodal = NULL;
        s_ta_bhost = s_ta_bkey = s_bkb = NULL;
    }
}

static void on_bta_focus(lv_event_t *e)
{
    if (s_bkb) lv_keyboard_set_textarea(s_bkb, lv_event_get_target(e));
}

static void on_buddy_save(lv_event_t *e)
{
    (void)e;
    if (s_ta_bhost && s_ta_bkey) {
        bambuddy_client_set_config(lv_textarea_get_text(s_ta_bhost),
                                   lv_textarea_get_text(s_ta_bkey));
    }
    close_buddy_modal();
}

static void on_buddy_cancel(lv_event_t *e)
{
    (void)e;
    close_buddy_modal();
}

static void on_buddy_refresh_click(lv_event_t *e)
{
    (void)e;
    bambuddy_client_refresh();
}

static void on_buddy_cog_click(lv_event_t *e)
{
    (void)e;
    close_buddy_modal();

    bambuddy_cfg_t cfg = {0};
    bambuddy_client_get_config(&cfg);

    s_bmodal = lv_obj_create(lv_layer_top());
    lv_obj_set_size(s_bmodal, PANDA_LCD_H_RES, PANDA_LCD_V_RES);
    lv_obj_set_style_bg_color(s_bmodal, lv_color_black(), 0);
    lv_obj_set_style_bg_opa(s_bmodal, LV_OPA_70, 0);
    lv_obj_set_style_border_width(s_bmodal, 0, 0);
    lv_obj_set_style_pad_all(s_bmodal, 0, 0);

    lv_obj_t *box = lv_obj_create(s_bmodal);
    lv_obj_set_size(box, 740, 218);
    lv_obj_align(box, LV_ALIGN_TOP_MID, 0, 8);
    lv_obj_set_style_bg_color(box, COL_SURFACE, 0);
    lv_obj_set_style_border_color(box, COL_ACCENT, 0);
    lv_obj_set_style_border_width(box, 2, 0);
    lv_obj_set_style_radius(box, 10, 0);
    lv_obj_clear_flag(box, LV_OBJ_FLAG_SCROLLABLE);

    lv_obj_t *lbl = lv_label_create(box);
    lv_label_set_text(lbl, "Bambuddy Configuration");
    lv_obj_set_style_text_font(lbl, &lv_font_montserrat_16, 0);
    lv_obj_set_style_text_color(lbl, COL_ACCENT, 0);
    lv_obj_align(lbl, LV_ALIGN_TOP_LEFT, 0, 0);

    s_ta_bhost = lv_textarea_create(box);
    lv_textarea_set_one_line(s_ta_bhost, true);
    lv_textarea_set_placeholder_text(s_ta_bhost, "Bambuddy IP / Host (e.g. 192.168.1.50:8000)");
    lv_textarea_set_text(s_ta_bhost, cfg.host);
    lv_obj_set_size(s_ta_bhost, 710, 38);
    lv_obj_align(s_ta_bhost, LV_ALIGN_TOP_LEFT, 0, 28);
    lv_obj_add_event_cb(s_ta_bhost, on_bta_focus, LV_EVENT_FOCUSED, NULL);

    s_ta_bkey = lv_textarea_create(box);
    lv_textarea_set_one_line(s_ta_bkey, true);
    lv_textarea_set_placeholder_text(s_ta_bkey, "Bambuddy API Key (X-API-Key, e.g. bb_...)");
    lv_textarea_set_text(s_ta_bkey, cfg.api_key);
    lv_obj_set_size(s_ta_bkey, 710, 38);
    lv_obj_align(s_ta_bkey, LV_ALIGN_TOP_LEFT, 0, 74);
    lv_obj_add_event_cb(s_ta_bkey, on_bta_focus, LV_EVENT_FOCUSED, NULL);

    lv_obj_t *note = lv_label_create(box);
    lv_label_set_text(note, "Note: It is much easier to configure the IP and API key via the Web UI.");
    lv_obj_set_style_text_font(note, &lv_font_montserrat_14, 0);
    lv_obj_set_style_text_color(note, COL_AMBER, 0);
    lv_obj_align(note, LV_ALIGN_TOP_LEFT, 2, 118);

    lv_obj_t *bc = create_btn(box, "Cancel", 120, 38, COL_SURFACE_ALT, COL_TEXT, on_buddy_cancel, NULL);
    lv_obj_align(bc, LV_ALIGN_BOTTOM_LEFT, 0, 0);
    lv_obj_t *bs = create_btn(box, "Save", 140, 38, COL_ACCENT, COL_BG, on_buddy_save, NULL);
    lv_obj_align(bs, LV_ALIGN_BOTTOM_RIGHT, 0, 0);

    s_bkb = lv_keyboard_create(s_bmodal);
    lv_obj_set_size(s_bkb, PANDA_LCD_H_RES - 16, 240);
    lv_obj_align(s_bkb, LV_ALIGN_BOTTOM_MID, 0, -6);
    lv_keyboard_set_textarea(s_bkb, cfg.host[0] ? s_ta_bkey : s_ta_bhost);
}

static void on_top_notif_click(lv_event_t *e)
{
    (void)e;
    bambu_telemetry_t tel;
    bambu_mqtt_get_telemetry(&tel);
    if (tel.notif_level <= 0 || tel.notification[0] == '\0') {
        return;
    }

    close_notif_modal();
    s_nmodal = lv_obj_create(lv_layer_top());
    lv_obj_set_size(s_nmodal, PANDA_LCD_H_RES, PANDA_LCD_V_RES);
    lv_obj_set_style_bg_color(s_nmodal, lv_color_black(), 0);
    lv_obj_set_style_bg_opa(s_nmodal, LV_OPA_70, 0);
    lv_obj_set_style_border_width(s_nmodal, 0, 0);
    lv_obj_set_style_pad_all(s_nmodal, 0, 0);

    lv_obj_t *box = lv_obj_create(s_nmodal);
    lv_obj_set_size(box, 540, 260);
    lv_obj_center(box);
    lv_obj_set_style_bg_color(box, COL_SURFACE, 0);
    lv_obj_set_style_border_color(box, tel.notif_level >= 2 ? COL_RED : COL_BLUE, 0);
    lv_obj_set_style_border_width(box, 2, 0);
    lv_obj_set_style_radius(box, 12, 0);
    lv_obj_set_style_pad_all(box, 18, 0);
    lv_obj_clear_flag(box, LV_OBJ_FLAG_SCROLLABLE);

    lv_obj_t *l_title = lv_label_create(box);
    lv_label_set_text(l_title, tel.notif_level >= 2 ? LV_SYMBOL_WARNING "  Printer Alert" : LV_SYMBOL_BELL "  Printer Notification");
    lv_obj_set_style_text_font(l_title, &lv_font_montserrat_20, 0);
    lv_obj_set_style_text_color(l_title, tel.notif_level >= 2 ? COL_RED : COL_BLUE, 0);
    lv_obj_align(l_title, LV_ALIGN_TOP_LEFT, 0, 0);

    lv_obj_t *l_code = lv_label_create(box);
    lv_label_set_text(l_code, tel.notif_code[0] ? tel.notif_code : tel.notification);
    lv_obj_set_style_text_font(l_code, &lv_font_montserrat_16, 0);
    lv_obj_set_style_text_color(l_code, COL_AMBER, 0);
    lv_obj_align(l_code, LV_ALIGN_TOP_LEFT, 0, 38);

    lv_obj_t *l_body = lv_label_create(box);
    lv_label_set_text(l_body, tel.notif_detail[0] ? tel.notif_detail : tel.notification);
    lv_obj_set_style_text_font(l_body, &lv_font_montserrat_16, 0);
    lv_obj_set_style_text_color(l_body, COL_TEXT, 0);
    lv_obj_set_style_text_line_space(l_body, 6, 0);
    lv_obj_set_width(l_body, 500);
    lv_label_set_long_mode(l_body, LV_LABEL_LONG_WRAP);
    lv_obj_align(l_body, LV_ALIGN_TOP_LEFT, 0, 74);

    lv_obj_t *bcl = create_btn(box, "Clear Error", 140, 40, COL_RED, COL_TEXT, on_notif_clear, NULL);
    lv_obj_align(bcl, LV_ALIGN_BOTTOM_LEFT, 0, 0);

    lv_obj_t *bc = create_btn(box, "Close", 120, 40, COL_SURFACE_ALT, COL_TEXT, on_notif_close, NULL);
    lv_obj_align(bc, LV_ALIGN_BOTTOM_RIGHT, 0, 0);
}

/* ---------------- Printer Edit Modal ---------------- */
static void close_printer_modal(void)
{
    if (s_pmodal) {
        lv_obj_del(s_pmodal);
        s_pmodal = NULL;
        s_ta_pname = s_ta_pip = s_ta_pserial = s_ta_pcode = s_pkb = NULL;
    }
}

static void on_ta_focus(lv_event_t *e)
{
    if (s_pkb) {
        lv_keyboard_set_textarea(s_pkb, lv_event_get_target(e));
    }
}

static void on_pmodal_save(lv_event_t *e)
{
    (void)e;
    bambu_printer_cfg_t cfg = {0};
    strncpy(cfg.name,        lv_textarea_get_text(s_ta_pname),   sizeof(cfg.name) - 1);
    strncpy(cfg.ip,          lv_textarea_get_text(s_ta_pip),     sizeof(cfg.ip) - 1);
    strncpy(cfg.serial,      lv_textarea_get_text(s_ta_pserial), sizeof(cfg.serial) - 1);
    strncpy(cfg.access_code, lv_textarea_get_text(s_ta_pcode),   sizeof(cfg.access_code) - 1);

    if (cfg.ip[0] != '\0' && cfg.serial[0] != '\0') {
        bambu_store_set(s_edit_slot, &cfg);
        bambu_store_set_active_index(s_edit_slot);
        bambu_printer_cfg_t saved = {0};
        bambu_store_get(s_edit_slot, &saved);
        bambu_mqtt_connect(&saved);
        refresh_saved_printers_list();
    }
    close_printer_modal();
}

static void on_pmodal_cancel(lv_event_t *e)
{
    (void)e;
    close_printer_modal();
}

static void open_printer_modal(size_t slot, const bambu_printer_cfg_t *prefill)
{
    close_printer_modal();
    s_edit_slot = slot;

    s_pmodal = lv_obj_create(lv_layer_top());
    lv_obj_set_size(s_pmodal, PANDA_LCD_H_RES, PANDA_LCD_V_RES);
    lv_obj_set_style_bg_color(s_pmodal, lv_color_black(), 0);
    lv_obj_set_style_bg_opa(s_pmodal, LV_OPA_70, 0);
    lv_obj_set_style_border_width(s_pmodal, 0, 0);
    lv_obj_set_style_pad_all(s_pmodal, 0, 0);

    lv_obj_t *box = lv_obj_create(s_pmodal);
    lv_obj_set_size(box, 760, 214);
    lv_obj_align(box, LV_ALIGN_TOP_MID, 0, 8);
    lv_obj_set_style_bg_color(box, COL_SURFACE, 0);
    lv_obj_set_style_border_color(box, COL_ACCENT, 0);
    lv_obj_set_style_border_width(box, 2, 0);
    lv_obj_set_style_radius(box, 10, 0);
    lv_obj_clear_flag(box, LV_OBJ_FLAG_SCROLLABLE);

    char hdr[48];
    snprintf(hdr, sizeof(hdr), "Configure Bambu Printer (Slot %u)", (unsigned)(slot + 1));
    lv_obj_t *lbl = lv_label_create(box);
    lv_label_set_text(lbl, hdr);
    lv_obj_set_style_text_font(lbl, &lv_font_montserrat_16, 0);
    lv_obj_set_style_text_color(lbl, COL_ACCENT, 0);
    lv_obj_align(lbl, LV_ALIGN_TOP_LEFT, 0, 0);

    s_ta_pname = lv_textarea_create(box);
    lv_textarea_set_one_line(s_ta_pname, true);
    lv_textarea_set_placeholder_text(s_ta_pname, "Name (e.g. P1S)");
    lv_obj_set_size(s_ta_pname, 350, 38);
    lv_obj_align(s_ta_pname, LV_ALIGN_TOP_LEFT, 0, 30);
    lv_obj_add_event_cb(s_ta_pname, on_ta_focus, LV_EVENT_FOCUSED, NULL);

    s_ta_pip = lv_textarea_create(box);
    lv_textarea_set_one_line(s_ta_pip, true);
    lv_textarea_set_placeholder_text(s_ta_pip, "IP (e.g. 192.168.1.50)");
    lv_obj_set_size(s_ta_pip, 350, 38);
    lv_obj_align(s_ta_pip, LV_ALIGN_TOP_RIGHT, 0, 30);
    lv_obj_add_event_cb(s_ta_pip, on_ta_focus, LV_EVENT_FOCUSED, NULL);

    s_ta_pserial = lv_textarea_create(box);
    lv_textarea_set_one_line(s_ta_pserial, true);
    lv_textarea_set_placeholder_text(s_ta_pserial, "Serial Number (15 chars)");
    lv_obj_set_size(s_ta_pserial, 350, 38);
    lv_obj_align(s_ta_pserial, LV_ALIGN_TOP_LEFT, 0, 78);
    lv_obj_add_event_cb(s_ta_pserial, on_ta_focus, LV_EVENT_FOCUSED, NULL);

    s_ta_pcode = lv_textarea_create(box);
    lv_textarea_set_one_line(s_ta_pcode, true);
    lv_textarea_set_placeholder_text(s_ta_pcode, "LAN Access Code (8 chars)");
    lv_obj_set_size(s_ta_pcode, 350, 38);
    lv_obj_align(s_ta_pcode, LV_ALIGN_TOP_RIGHT, 0, 78);
    lv_obj_add_event_cb(s_ta_pcode, on_ta_focus, LV_EVENT_FOCUSED, NULL);

    if (prefill) {
        lv_textarea_set_text(s_ta_pname, prefill->name);
        lv_textarea_set_text(s_ta_pip, prefill->ip);
        lv_textarea_set_text(s_ta_pserial, prefill->serial);
        lv_textarea_set_text(s_ta_pcode, prefill->access_code);
    }

    lv_obj_t *bc = create_btn(box, "Cancel", 120, 38, COL_SURFACE_ALT, COL_TEXT, on_pmodal_cancel, NULL);
    lv_obj_align(bc, LV_ALIGN_BOTTOM_LEFT, 0, 0);

    lv_obj_t *bs = create_btn(box, "Save & Connect", 160, 38, COL_ACCENT, COL_BG, on_pmodal_save, NULL);
    lv_obj_align(bs, LV_ALIGN_BOTTOM_RIGHT, 0, 0);

    s_pkb = lv_keyboard_create(s_pmodal);
    lv_obj_set_size(s_pkb, PANDA_LCD_H_RES - 16, 244);
    lv_obj_align(s_pkb, LV_ALIGN_BOTTOM_MID, 0, -6);
    lv_keyboard_set_textarea(s_pkb, prefill && prefill->ip[0] ? s_ta_pcode : s_ta_pip);
}

static void on_saved_printer_click(lv_event_t *e)
{
    size_t slot = (size_t)(uintptr_t)lv_event_get_user_data(e);
    bambu_printer_cfg_t cfg = {0};
    if (bambu_store_get(slot, &cfg) && cfg.configured) {
        bambu_store_set_active_index(slot);
        bambu_mqtt_connect(&cfg);
        refresh_saved_printers_list();
    } else {
        open_printer_modal(slot, NULL);
    }
}

static void on_edit_printer_click(lv_event_t *e)
{
    size_t slot = (size_t)(uintptr_t)lv_event_get_user_data(e);
    bambu_printer_cfg_t cfg = {0};
    bambu_store_get(slot, &cfg);
    open_printer_modal(slot, &cfg);
}

static void on_del_printer_confirm_cb(lv_event_t *e)
{
    lv_obj_t *mbox = lv_event_get_current_target(e);
    const char *txt = lv_msgbox_get_active_btn_text(mbox);
    if (txt && strcmp(txt, "Delete") == 0) {
        bambu_store_clear(s_delete_slot);
        if (s_delete_slot == bambu_store_get_active_index()) {
            bambu_mqtt_disconnect();
        }
        refresh_saved_printers_list();
    }
    lv_msgbox_close(mbox);
}

static void on_del_printer_click(lv_event_t *e)
{
    s_delete_slot = (size_t)(uintptr_t)lv_event_get_user_data(e);
    static const char *btns[] = { "Cancel", "Delete", "" };
    lv_obj_t *mbox = lv_msgbox_create(NULL, "Delete Printer?", "Remove this saved printer slot?", btns, false);
    lv_obj_center(mbox);
    lv_obj_add_event_cb(mbox, on_del_printer_confirm_cb, LV_EVENT_VALUE_CHANGED, NULL);
}

static void on_disc_printer_click(lv_event_t *e)
{
    size_t idx = (size_t)(uintptr_t)lv_event_get_user_data(e);
    bambu_discovered_t list[BAMBU_MAX_DISCOVERED];
    size_t n = bambu_discovery_get(list, BAMBU_MAX_DISCOVERED);
    if (idx >= n) return;

    /* Pick first free slot, or active slot */
    size_t target_slot = bambu_store_get_active_index();
    for (size_t i = 0; i < BAMBU_MAX_PRINTERS; i++) {
        bambu_printer_cfg_t tmp = {0};
        if (!bambu_store_get(i, &tmp)) {
            target_slot = i;
            break;
        }
    }

    bambu_printer_cfg_t pre = {0};
    strncpy(pre.name, list[idx].name, sizeof(pre.name) - 1);
    strncpy(pre.ip, list[idx].ip, sizeof(pre.ip) - 1);
    strncpy(pre.serial, list[idx].serial, sizeof(pre.serial) - 1);
    open_printer_modal(target_slot, &pre);
}

static void refresh_saved_printers_list(void)
{
    if (!s_saved_list) return;
    lv_obj_clean(s_saved_list);

    size_t active = bambu_store_get_active_index();
    for (size_t i = 0; i < BAMBU_MAX_PRINTERS; i++) {
        bambu_printer_cfg_t cfg = {0};
        bool ok = bambu_store_get(i, &cfg);

        lv_obj_t *row = lv_obj_create(s_saved_list);
        lv_obj_set_size(row, 310, 62);
        lv_obj_set_style_bg_color(row, (ok && i == active) ? COL_SURFACE_ALT : COL_BG, 0);
        lv_obj_set_style_border_color(row, (ok && i == active) ? COL_ACCENT : COL_BORDER, 0);
        lv_obj_set_style_border_width(row, (ok && i == active) ? 2 : 1, 0);
        lv_obj_set_style_radius(row, 8, 0);
        lv_obj_set_style_pad_all(row, 8, 0);
        lv_obj_clear_flag(row, LV_OBJ_FLAG_SCROLLABLE);
        lv_obj_add_event_cb(row, on_saved_printer_click, LV_EVENT_CLICKED, (void *)(uintptr_t)i);

        char tbuf[72];
        if (ok) {
            snprintf(tbuf, sizeof(tbuf), "%s%s\n%s", (i == active) ? "* " : "", cfg.name, cfg.ip);
        } else {
            snprintf(tbuf, sizeof(tbuf), "Slot %u (Empty)\nTap to add", (unsigned)(i + 1));
        }
        lv_obj_t *lbl = lv_label_create(row);
        lv_label_set_text(lbl, tbuf);
        lv_obj_set_style_text_font(lbl, &lv_font_montserrat_14, 0);
        lv_obj_set_style_text_color(lbl, ok ? COL_TEXT : COL_MUTED, 0);
        lv_obj_set_width(lbl, ok ? 186 : 230);
        lv_label_set_long_mode(lbl, LV_LABEL_LONG_DOT);
        lv_obj_align(lbl, LV_ALIGN_LEFT_MID, 0, 0);

        lv_obj_t *be = create_btn(row, "Edit", 52, 34, COL_SURFACE_ALT, COL_TEXT,
                                  on_edit_printer_click, (void *)(uintptr_t)i);
        lv_obj_align(be, LV_ALIGN_RIGHT_MID, ok ? -44 : 0, 0);

        if (ok) {
            lv_obj_t *bd = create_btn(row, LV_SYMBOL_TRASH, 38, 34, COL_RED, COL_TEXT,
                                      on_del_printer_click, (void *)(uintptr_t)i);
            lv_obj_align(bd, LV_ALIGN_RIGHT_MID, 0, 0);
        }
    }
}

static void refresh_discovered_list(void)
{
    if (!s_disc_list) return;
    bambu_discovered_t list[BAMBU_MAX_DISCOVERED];
    size_t n = bambu_discovery_get(list, BAMBU_MAX_DISCOVERED);
    if (n == s_last_disc_count) return;
    s_last_disc_count = n;

    lv_obj_clean(s_disc_list);
    if (n == 0) {
        lv_list_add_text(s_disc_list, "Listening for Bambu LAN SSDP broadcasts (UDP 2021)...");
        return;
    }
    for (size_t i = 0; i < n; i++) {
        char row[128];
        snprintf(row, sizeof(row), "%s (%s)\n%s | %s",
                 list[i].name, list[i].model[0] ? list[i].model : "Bambu",
                 list[i].ip, list[i].serial);
        lv_obj_t *btn = lv_list_add_btn(s_disc_list, LV_SYMBOL_PLUS, row);
        lv_obj_set_style_bg_color(btn, COL_SURFACE_ALT, 0);
        lv_obj_set_style_text_color(btn, COL_TEXT, 0);
        lv_obj_add_event_cb(btn, on_disc_printer_click, LV_EVENT_CLICKED, (void *)(uintptr_t)i);
    }
}

/* ---------------- Settings & Wi-Fi Callbacks ---------------- */
static const uint8_t s_bl_tmo_vals[5] = { 1, 5, 15, 30, 0 };
static const uint8_t s_sleep_vals[3]  = { 0, 5, 15 };

static void refresh_power_buttons(void)
{
    uint8_t cur_bl = backlight_get_timeout_min();
    for (int i = 0; i < 5; i++) {
        if (!s_bl_tmo_btns[i]) continue;
        bool sel = (cur_bl == s_bl_tmo_vals[i]);
        lv_obj_set_style_bg_color(s_bl_tmo_btns[i], sel ? COL_ACCENT : COL_SURFACE_ALT, 0);
        lv_obj_t *l = lv_obj_get_child(s_bl_tmo_btns[i], 0);
        if (l) lv_obj_set_style_text_color(l, sel ? COL_BG : COL_TEXT, 0);
    }

    uint8_t cur_slp = backlight_get_sleep_min();
    for (int i = 0; i < 3; i++) {
        if (!s_sleep_btns[i]) continue;
        bool sel = (cur_slp == s_sleep_vals[i]);
        lv_obj_set_style_bg_color(s_sleep_btns[i], sel ? COL_ACCENT : COL_SURFACE_ALT, 0);
        lv_obj_t *l = lv_obj_get_child(s_sleep_btns[i], 0);
        if (l) lv_obj_set_style_text_color(l, sel ? COL_BG : COL_TEXT, 0);
    }

    if (s_slider_bl && !lv_obj_has_state(s_slider_bl, LV_STATE_PRESSED)) {
        uint8_t pct = backlight_get_percent();
        lv_slider_set_value(s_slider_bl, pct, LV_ANIM_OFF);
        if (s_lbl_bri_val) {
            char bbuf[12];
            snprintf(bbuf, sizeof(bbuf), "%u%%", pct);
            lv_label_set_text(s_lbl_bri_val, bbuf);
        }
    }
}

static void update_settings_left_layout(bool wifi_connected)
{
    int mode = wifi_connected ? 1 : 0;
    if (mode == s_wifi_layout_mode || !s_card_wifi || !s_card_power || !s_wifi_list) {
        return;
    }
    s_wifi_layout_mode = mode;

    if (wifi_connected) {
        /* Compact Wi-Fi card & minimal list; expanded Display & Sleep controls */
        lv_obj_set_size(s_card_wifi, 336, 134);
        lv_obj_align(s_card_wifi, LV_ALIGN_TOP_LEFT, 0, 0);
        lv_obj_set_size(s_wifi_list, 314, 44);
        lv_obj_align(s_wifi_list, LV_ALIGN_BOTTOM_MID, 0, 0);

        lv_obj_set_size(s_card_power, 336, 270);
        lv_obj_align(s_card_power, LV_ALIGN_BOTTOM_LEFT, 0, 0);
        if (s_lbl_bri_hdr)   lv_obj_align(s_lbl_bri_hdr, LV_ALIGN_TOP_LEFT, 0, 20);
        if (s_lbl_bri_val)   lv_obj_align(s_lbl_bri_val, LV_ALIGN_TOP_RIGHT, 0, 20);
        if (s_slider_bl)     lv_obj_align(s_slider_bl, LV_ALIGN_TOP_MID, 0, 42);
        if (s_lbl_bl_hdr)    lv_obj_align(s_lbl_bl_hdr, LV_ALIGN_TOP_LEFT, 0, 70);
        for (int i = 0; i < 5; i++) {
            if (!s_bl_tmo_btns[i]) continue;
            lv_obj_set_size(s_bl_tmo_btns[i], 58, 50);
            lv_obj_align(s_bl_tmo_btns[i], LV_ALIGN_TOP_LEFT, i * 63, 92);
        }
        if (s_lbl_sleep_hdr) lv_obj_align(s_lbl_sleep_hdr, LV_ALIGN_TOP_LEFT, 0, 156);
        for (int i = 0; i < 3; i++) {
            if (!s_sleep_btns[i]) continue;
            lv_obj_set_size(s_sleep_btns[i], 100, 50);
            lv_obj_align(s_sleep_btns[i], LV_ALIGN_TOP_LEFT, i * 106, 178);
        }
    } else {
        /* Expanded Wi-Fi list for scanning; compact Display & Sleep controls */
        lv_obj_set_size(s_card_wifi, 336, 204);
        lv_obj_align(s_card_wifi, LV_ALIGN_TOP_LEFT, 0, 0);
        lv_obj_set_size(s_wifi_list, 314, 114);
        lv_obj_align(s_wifi_list, LV_ALIGN_BOTTOM_MID, 0, 0);

        lv_obj_set_size(s_card_power, 336, 200);
        lv_obj_align(s_card_power, LV_ALIGN_BOTTOM_LEFT, 0, 0);
        if (s_lbl_bri_hdr)   lv_obj_align(s_lbl_bri_hdr, LV_ALIGN_TOP_LEFT, 0, 18);
        if (s_lbl_bri_val)   lv_obj_align(s_lbl_bri_val, LV_ALIGN_TOP_RIGHT, 0, 18);
        if (s_slider_bl)     lv_obj_align(s_slider_bl, LV_ALIGN_TOP_MID, 0, 38);
        if (s_lbl_bl_hdr)    lv_obj_align(s_lbl_bl_hdr, LV_ALIGN_TOP_LEFT, 0, 60);
        for (int i = 0; i < 5; i++) {
            if (!s_bl_tmo_btns[i]) continue;
            lv_obj_set_size(s_bl_tmo_btns[i], 58, 30);
            lv_obj_align(s_bl_tmo_btns[i], LV_ALIGN_TOP_LEFT, i * 63, 78);
        }
        if (s_lbl_sleep_hdr) lv_obj_align(s_lbl_sleep_hdr, LV_ALIGN_TOP_LEFT, 0, 114);
        for (int i = 0; i < 3; i++) {
            if (!s_sleep_btns[i]) continue;
            lv_obj_set_size(s_sleep_btns[i], 100, 30);
            lv_obj_align(s_sleep_btns[i], LV_ALIGN_TOP_LEFT, i * 106, 132);
        }
    }
}

static void on_bl_slider_event(lv_event_t *e)
{
    lv_event_code_t code = lv_event_get_code(e);
    if (code != LV_EVENT_VALUE_CHANGED && code != LV_EVENT_RELEASED) {
        return;
    }
    int32_t val = lv_slider_get_value(lv_event_get_target(e));
    if (val < 10)  val = 10;
    if (val > 100) val = 100;
    backlight_set_percent((uint8_t)val, true);
    if (s_lbl_bri_val) {
        char buf[12];
        snprintf(buf, sizeof(buf), "%ld%%", (long)val);
        lv_label_set_text(s_lbl_bri_val, buf);
    }
}

static void on_bl_timeout_click(lv_event_t *e)
{
    uint8_t mins = (uint8_t)(uintptr_t)lv_event_get_user_data(e);
    backlight_set_timeout_min(mins);
    refresh_power_buttons();
}

static void on_sleep_timeout_click(lv_event_t *e)
{
    uint8_t mins = (uint8_t)(uintptr_t)lv_event_get_user_data(e);
    backlight_set_sleep_min(mins);
    refresh_power_buttons();
}

static void close_wifi_modal(void)
{
    if (s_wifi_modal) {
        lv_obj_del(s_wifi_modal);
        s_wifi_modal = NULL;
        s_ta_wifi_pass = NULL;
    }
}

static void on_wifi_modal_connect(lv_event_t *e)
{
    (void)e;
    if (s_ta_wifi_pass && s_selected_ssid[0]) {
        wifi_manager_connect(s_selected_ssid, lv_textarea_get_text(s_ta_wifi_pass));
    }
    close_wifi_modal();
}

static void on_wifi_modal_cancel(lv_event_t *e)
{
    (void)e;
    close_wifi_modal();
}

static void on_wifi_kb_event(lv_event_t *e)
{
    lv_event_code_t code = lv_event_get_code(e);
    if (code == LV_EVENT_READY) on_wifi_modal_connect(e);
    else if (code == LV_EVENT_CANCEL) close_wifi_modal();
}

static void open_wifi_modal(const char *ssid)
{
    close_wifi_modal();
    strncpy(s_selected_ssid, ssid, sizeof(s_selected_ssid) - 1);

    s_wifi_modal = lv_obj_create(lv_layer_top());
    lv_obj_set_size(s_wifi_modal, PANDA_LCD_H_RES, PANDA_LCD_V_RES);
    lv_obj_set_style_bg_color(s_wifi_modal, lv_color_black(), 0);
    lv_obj_set_style_bg_opa(s_wifi_modal, LV_OPA_70, 0);
    lv_obj_set_style_border_width(s_wifi_modal, 0, 0);
    lv_obj_set_style_pad_all(s_wifi_modal, 0, 0);

    lv_obj_t *box = lv_obj_create(s_wifi_modal);
    lv_obj_set_size(box, 520, 170);
    lv_obj_align(box, LV_ALIGN_TOP_MID, 0, 20);
    lv_obj_set_style_bg_color(box, COL_SURFACE, 0);
    lv_obj_set_style_border_color(box, COL_ACCENT, 0);
    lv_obj_set_style_border_width(box, 2, 0);
    lv_obj_set_style_radius(box, 10, 0);
    lv_obj_clear_flag(box, LV_OBJ_FLAG_SCROLLABLE);

    char title[64];
    snprintf(title, sizeof(title), "Wi-Fi: %s", s_selected_ssid);
    lv_obj_t *lbl = lv_label_create(box);
    lv_label_set_text(lbl, title);
    lv_obj_set_style_text_font(lbl, &lv_font_montserrat_16, 0);
    lv_obj_set_style_text_color(lbl, COL_TEXT, 0);
    lv_obj_align(lbl, LV_ALIGN_TOP_LEFT, 0, 0);

    s_ta_wifi_pass = lv_textarea_create(box);
    lv_textarea_set_one_line(s_ta_wifi_pass, true);
    lv_textarea_set_password_mode(s_ta_wifi_pass, true);
    lv_textarea_set_placeholder_text(s_ta_wifi_pass, "Password...");
    lv_obj_set_size(s_ta_wifi_pass, 480, 42);
    lv_obj_align(s_ta_wifi_pass, LV_ALIGN_TOP_LEFT, 0, 34);

    lv_obj_t *bc = create_btn(box, "Cancel", 110, 38, COL_SURFACE_ALT, COL_TEXT, on_wifi_modal_cancel, NULL);
    lv_obj_align(bc, LV_ALIGN_BOTTOM_LEFT, 0, 0);

    lv_obj_t *bo = create_btn(box, "Connect", 130, 38, COL_ACCENT, COL_BG, on_wifi_modal_connect, NULL);
    lv_obj_align(bo, LV_ALIGN_BOTTOM_RIGHT, 0, 0);

    lv_obj_t *kb = lv_keyboard_create(s_wifi_modal);
    lv_obj_set_size(kb, PANDA_LCD_H_RES - 16, 248);
    lv_obj_align(kb, LV_ALIGN_BOTTOM_MID, 0, -6);
    lv_keyboard_set_textarea(kb, s_ta_wifi_pass);
    lv_obj_add_event_cb(kb, on_wifi_kb_event, LV_EVENT_ALL, NULL);
}

static void on_ap_click(lv_event_t *e)
{
    const char *ssid = (const char *)lv_event_get_user_data(e);
    if (ssid && ssid[0]) open_wifi_modal(ssid);
}

static void on_wifi_scan_click(lv_event_t *e)
{
    (void)e;
    wifi_manager_start_scan();
    if (s_btn_wifi_scan) {
        lv_obj_t *l = lv_obj_get_child(s_btn_wifi_scan, 0);
        if (l) lv_label_set_text(l, "Scanning...");
    }
}

static void on_switch_slot_click(lv_event_t *e)
{
    (void)e;
    ota_server_switch_to_other_slot();
}

static void on_reboot_click(lv_event_t *e)
{
    (void)e;
    esp_restart();
}

static void on_buddy_toggle(lv_event_t *e)
{
    lv_obj_t *sw = lv_event_get_target(e);
    bool en = lv_obj_has_state(sw, LV_STATE_CHECKED);
    bambuddy_client_set_enabled(en);
    esp_restart();
}

static void on_branch_toggle(lv_event_t *e)
{
    lv_obj_t *sw = lv_event_get_target(e);
    bool en = lv_obj_has_state(sw, LV_STATE_CHECKED);
    branch_client_set_enabled(en);
    esp_restart();
}

static void on_camsnaps_toggle(lv_event_t *e)
{
    lv_obj_t *sw = lv_event_get_target(e);
    bool en = lv_obj_has_state(sw, LV_STATE_CHECKED);
    cam_snaps_set_enabled(en);
    esp_restart();
}

/* ---------------- Cam Snaps Lightbox & Config Modal ---------------- */
static const uint16_t s_cs_iv_vals[4] = { 2, 5, 10, 30 };

static void close_snap_lightbox(void)
{
    if (s_snap_lightbox) {
        if (s_img_snap_big) lv_img_set_src(s_img_snap_big, NULL);
        lv_obj_del(s_snap_lightbox);
        s_snap_lightbox = NULL;
        s_img_snap_big = NULL;
        s_lbl_snap_big_hdr = NULL;
    }
}

static void on_snap_lightbox_close(lv_event_t *e)
{
    (void)e;
    close_snap_lightbox();
}

static void on_camsnaps_refresh_click(lv_event_t *e)
{
    (void)e;
    cam_snaps_refresh();
}

static void apply_snap_to_img(lv_obj_t *img, uint32_t box_w, uint32_t box_h, bool cover)
{
    if (!img || !s_lv_snap_buf || s_lv_snap_w == 0 || s_lv_snap_h == 0) return;
    uint32_t zx = (box_w * 256U) / s_lv_snap_w;
    uint32_t zy = (box_h * 256U) / s_lv_snap_h;
    uint32_t zoom = cover ? ((zx > zy) ? zx : zy) : ((zx < zy) ? zx : zy);
    if (zoom < 16) zoom = 16;
    if (zoom > 512) zoom = 512;
    lv_img_set_src(img, &s_lv_snap_dsc);
    lv_img_set_pivot(img, s_lv_snap_w / 2, s_lv_snap_h / 2);
    lv_img_set_zoom(img, (uint16_t)zoom);
    lv_obj_center(img);
    lv_obj_clear_flag(img, LV_OBJ_FLAG_HIDDEN);
}

static void open_snap_lightbox(lv_event_t *e)
{
    (void)e;
    if (!cam_snaps_is_enabled() || !s_lv_snap_buf || s_lv_snap_w == 0 || s_lv_snap_h == 0) {
        return;
    }
    close_snap_lightbox();

    s_snap_lightbox = lv_obj_create(lv_layer_top());
    lv_obj_set_size(s_snap_lightbox, PANDA_LCD_H_RES, PANDA_LCD_V_RES);
    lv_obj_set_style_bg_color(s_snap_lightbox, lv_color_black(), 0);
    lv_obj_set_style_bg_opa(s_snap_lightbox, LV_OPA_90, 0);
    lv_obj_set_style_border_width(s_snap_lightbox, 0, 0);
    lv_obj_set_style_radius(s_snap_lightbox, 0, 0);
    lv_obj_set_style_pad_all(s_snap_lightbox, 8, 0);
    lv_obj_clear_flag(s_snap_lightbox, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_flag(s_snap_lightbox, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_event_cb(s_snap_lightbox, on_snap_lightbox_close, LV_EVENT_CLICKED, NULL);

    s_lbl_snap_big_hdr = lv_label_create(s_snap_lightbox);
    char hbuf[48];
    snprintf(hbuf, sizeof(hbuf), "Cam Snap (%ux%u) - tap to close", s_lv_snap_w, s_lv_snap_h);
    lv_label_set_text(s_lbl_snap_big_hdr, hbuf);
    lv_obj_set_style_text_font(s_lbl_snap_big_hdr, &lv_font_montserrat_16, 0);
    lv_obj_set_style_text_color(s_lbl_snap_big_hdr, COL_TEXT, 0);
    lv_obj_align(s_lbl_snap_big_hdr, LV_ALIGN_TOP_LEFT, 6, 6);

    lv_obj_t *b_ref = create_btn(s_snap_lightbox, LV_SYMBOL_REFRESH " Refresh", 104, 34,
                                 COL_SURFACE_ALT, COL_TEXT, on_camsnaps_refresh_click, NULL);
    lv_obj_align(b_ref, LV_ALIGN_TOP_RIGHT, -96, 0);

    lv_obj_t *b_cls = create_btn(s_snap_lightbox, LV_SYMBOL_CLOSE " Close", 88, 34,
                                 COL_RED, COL_TEXT, on_snap_lightbox_close, NULL);
    lv_obj_align(b_cls, LV_ALIGN_TOP_RIGHT, 0, 0);

    lv_obj_t *frame = lv_obj_create(s_snap_lightbox);
    lv_obj_set_size(frame, 780, 418);
    lv_obj_align(frame, LV_ALIGN_BOTTOM_MID, 0, 0);
    lv_obj_set_style_bg_color(frame, COL_BG, 0);
    lv_obj_set_style_border_color(frame, COL_BORDER, 0);
    lv_obj_set_style_border_width(frame, 1, 0);
    lv_obj_set_style_radius(frame, 8, 0);
    lv_obj_set_style_pad_all(frame, 0, 0);
    lv_obj_clear_flag(frame, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_flag(frame, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_event_cb(frame, on_snap_lightbox_close, LV_EVENT_CLICKED, NULL);

    s_img_snap_big = lv_img_create(frame);
    lv_obj_center(s_img_snap_big);
    apply_snap_to_img(s_img_snap_big, 770, 410, false);
}

static void close_cs_modal(void)
{
    if (s_csmodal) {
        lv_obj_del(s_csmodal);
        s_csmodal = NULL;
        s_ta_csurl = NULL;
        s_cskb = NULL;
        s_cs_btn_http = NULL;
        s_cs_btn_rtsp = NULL;
        s_cs_lbl_note = NULL;
        for (int i = 0; i < 4; i++) s_cs_iv_btns[i] = NULL;
    }
}

static void refresh_cs_mode_ui(void)
{
    bool is_rtsp = (s_cs_edit_mode == CAM_SNAPS_MODE_RTSP);
    if (s_cs_btn_http) {
        lv_obj_set_style_bg_color(s_cs_btn_http, !is_rtsp ? COL_ACCENT : COL_SURFACE_ALT, 0);
        lv_obj_t *l = lv_obj_get_child(s_cs_btn_http, 0);
        if (l) lv_obj_set_style_text_color(l, !is_rtsp ? COL_BG : COL_TEXT, 0);
    }
    if (s_cs_btn_rtsp) {
        lv_obj_set_style_bg_color(s_cs_btn_rtsp, is_rtsp ? COL_ACCENT : COL_SURFACE_ALT, 0);
        lv_obj_t *l = lv_obj_get_child(s_cs_btn_rtsp, 0);
        if (l) lv_obj_set_style_text_color(l, is_rtsp ? COL_BG : COL_TEXT, 0);
    }
    if (s_ta_csurl) {
        lv_textarea_set_placeholder_text(s_ta_csurl,
            is_rtsp ? "rtsp://192.168.20.202:554/stream" : "http://192.168.20.242/snapshot/latest.jpg");
    }
    if (s_cs_lbl_note) {
        lv_label_set_text(s_cs_lbl_note,
            is_rtsp
                ? "RTSP Note: ESP32-S3 has no H.264 decoder. Use low-bitrate MJPEG <= 640x480 (320x240-480x320)."
                : "Direct JPEG/PNG URL (e.g. http://192.168.20.242/snapshot/latest.jpg). Easier via Web UI.");
    }
}

static void on_cs_mode_click(lv_event_t *e)
{
    s_cs_edit_mode = (cam_snaps_mode_t)(intptr_t)lv_event_get_user_data(e);
    refresh_cs_mode_ui();
}

static void refresh_cs_iv_btns(void)
{
    for (int i = 0; i < 4; i++) {
        if (!s_cs_iv_btns[i]) continue;
        bool sel = (s_cs_edit_iv == s_cs_iv_vals[i]);
        lv_obj_set_style_bg_color(s_cs_iv_btns[i], sel ? COL_ACCENT : COL_SURFACE_ALT, 0);
        lv_obj_t *l = lv_obj_get_child(s_cs_iv_btns[i], 0);
        if (l) lv_obj_set_style_text_color(l, sel ? COL_BG : COL_TEXT, 0);
    }
}

static void on_cs_iv_click(lv_event_t *e)
{
    s_cs_edit_iv = (uint16_t)(uintptr_t)lv_event_get_user_data(e);
    refresh_cs_iv_btns();
}

static void on_cs_save(lv_event_t *e)
{
    (void)e;
    if (!s_ta_csurl) return;
    cam_snaps_set_config(s_cs_edit_mode, lv_textarea_get_text(s_ta_csurl), s_cs_edit_iv);
    close_cs_modal();
}

static void on_cs_cancel(lv_event_t *e)
{
    (void)e;
    close_cs_modal();
}

static void open_cs_cfg_modal(lv_event_t *e)
{
    (void)e;
    close_cs_modal();

    cam_snaps_cfg_t cfg = {0};
    cam_snaps_get_config(&cfg);
    s_cs_edit_mode = cfg.mode;
    s_cs_edit_iv   = cfg.interval_sec ? cfg.interval_sec : 5;

    s_csmodal = lv_obj_create(lv_layer_top());
    lv_obj_set_size(s_csmodal, PANDA_LCD_H_RES, PANDA_LCD_V_RES);
    lv_obj_set_style_bg_color(s_csmodal, lv_color_black(), 0);
    lv_obj_set_style_bg_opa(s_csmodal, LV_OPA_70, 0);
    lv_obj_set_style_border_width(s_csmodal, 0, 0);
    lv_obj_set_style_radius(s_csmodal, 0, 0);
    lv_obj_set_style_pad_all(s_csmodal, 0, 0);

    lv_obj_t *box = create_card(s_csmodal, "Configure Cam Snaps", 660, 250);
    lv_obj_align(box, LV_ALIGN_TOP_MID, 0, 8);

    lv_obj_t *lm = lv_label_create(box);
    lv_label_set_text(lm, "Mode:");
    lv_obj_set_style_text_color(lm, COL_MUTED, 0);
    lv_obj_align(lm, LV_ALIGN_TOP_LEFT, 0, 28);

    s_cs_btn_http = create_btn(box, "Snapshot (HTTP)", 170, 32, COL_SURFACE_ALT, COL_TEXT,
                               on_cs_mode_click, (void *)(intptr_t)CAM_SNAPS_MODE_HTTP);
    lv_obj_align(s_cs_btn_http, LV_ALIGN_TOP_LEFT, 118, 22);

    s_cs_btn_rtsp = create_btn(box, "RTSP Stream", 150, 32, COL_SURFACE_ALT, COL_TEXT,
                               on_cs_mode_click, (void *)(intptr_t)CAM_SNAPS_MODE_RTSP);
    lv_obj_align(s_cs_btn_rtsp, LV_ALIGN_TOP_LEFT, 298, 22);

    const char *iv_lbls[4] = { "2s", "5s", "10s", "30s" };
    for (int i = 0; i < 4; i++) {
        s_cs_iv_btns[i] = create_btn(box, iv_lbls[i], 42, 32, COL_SURFACE_ALT, COL_TEXT,
                                     on_cs_iv_click, (void *)(uintptr_t)s_cs_iv_vals[i]);
        lv_obj_align(s_cs_iv_btns[i], LV_ALIGN_TOP_RIGHT, -(3 - i) * 46, 22);
    }
    refresh_cs_iv_btns();

    lv_obj_t *lu = lv_label_create(box);
    lv_label_set_text(lu, "URL:");
    lv_obj_set_style_text_color(lu, COL_MUTED, 0);
    lv_obj_align(lu, LV_ALIGN_TOP_LEFT, 0, 74);

    s_ta_csurl = lv_textarea_create(box);
    lv_textarea_set_one_line(s_ta_csurl, true);
    lv_textarea_set_text(s_ta_csurl, cfg.url);
    lv_obj_set_size(s_ta_csurl, 518, 38);
    lv_obj_align(s_ta_csurl, LV_ALIGN_TOP_RIGHT, 0, 66);

    s_cs_lbl_note = lv_label_create(box);
    lv_obj_set_style_text_font(s_cs_lbl_note, &lv_font_montserrat_14, 0);
    lv_obj_set_style_text_color(s_cs_lbl_note, COL_AMBER, 0);
    lv_obj_set_width(s_cs_lbl_note, 634);
    lv_label_set_long_mode(s_cs_lbl_note, LV_LABEL_LONG_WRAP);
    lv_obj_align(s_cs_lbl_note, LV_ALIGN_TOP_LEFT, 0, 112);
    refresh_cs_mode_ui();

    lv_obj_t *bs = create_btn(box, "Save", 140, 36, COL_ACCENT, COL_BG, on_cs_save, NULL);
    lv_obj_align(bs, LV_ALIGN_BOTTOM_RIGHT, 0, 0);
    lv_obj_t *bc = create_btn(box, "Cancel", 120, 36, COL_SURFACE_ALT, COL_TEXT, on_cs_cancel, NULL);
    lv_obj_align(bc, LV_ALIGN_BOTTOM_RIGHT, -150, 0);

    s_cskb = lv_keyboard_create(s_csmodal);
    lv_obj_set_size(s_cskb, PANDA_LCD_H_RES, 212);
    lv_obj_align(s_cskb, LV_ALIGN_BOTTOM_MID, 0, 0);
    lv_keyboard_set_textarea(s_cskb, s_ta_csurl);
}

/* ---------------- Branch Plus Config Modal & Callbacks ---------------- */
static void close_branch_modal(void)
{
    if (s_brmodal) {
        lv_obj_del(s_brmodal);
        s_brmodal = NULL;
        s_ta_brhost = NULL;
        s_brkb = NULL;
        s_br_btn_direct = NULL;
        s_br_btn_esphome = NULL;
    }
}

static void refresh_branch_mode_btns(void)
{
    if (s_br_btn_direct) {
        bool d = (s_br_edit_mode == BRANCH_MODE_DIRECT);
        lv_obj_set_style_bg_color(s_br_btn_direct, d ? COL_ACCENT : COL_SURFACE_ALT, 0);
        lv_obj_t *l = lv_obj_get_child(s_br_btn_direct, 0);
        if (l) lv_obj_set_style_text_color(l, d ? COL_BG : COL_TEXT, 0);
    }
    if (s_br_btn_esphome) {
        bool e = (s_br_edit_mode == BRANCH_MODE_ESPHOME);
        lv_obj_set_style_bg_color(s_br_btn_esphome, e ? COL_ACCENT : COL_SURFACE_ALT, 0);
        lv_obj_t *l = lv_obj_get_child(s_br_btn_esphome, 0);
        if (l) lv_obj_set_style_text_color(l, e ? COL_BG : COL_TEXT, 0);
    }
}

static void on_br_mode_click(lv_event_t *e)
{
    s_br_edit_mode = (branch_mode_t)(intptr_t)lv_event_get_user_data(e);
    refresh_branch_mode_btns();
}

static void on_br_save(lv_event_t *e)
{
    (void)e;
    if (!s_ta_brhost) return;
    branch_client_set_config(s_br_edit_mode, lv_textarea_get_text(s_ta_brhost));
    close_branch_modal();
}

static void on_br_cancel(lv_event_t *e)
{
    (void)e;
    close_branch_modal();
}

static void open_branch_cfg_modal(lv_event_t *e)
{
    (void)e;
    close_branch_modal();

    branch_cfg_t cfg = {0};
    branch_client_get_config(&cfg);
    s_br_edit_mode = cfg.mode;

    s_brmodal = lv_obj_create(lv_layer_top());
    lv_obj_set_size(s_brmodal, PANDA_LCD_H_RES, PANDA_LCD_V_RES);
    lv_obj_set_style_bg_color(s_brmodal, lv_color_black(), 0);
    lv_obj_set_style_bg_opa(s_brmodal, LV_OPA_70, 0);
    lv_obj_set_style_border_width(s_brmodal, 0, 0);
    lv_obj_set_style_radius(s_brmodal, 0, 0);
    lv_obj_set_style_pad_all(s_brmodal, 0, 0);

    lv_obj_t *box = create_card(s_brmodal, "Configure Panda Branch Plus", 620, 240);
    lv_obj_align(box, LV_ALIGN_TOP_MID, 0, 12);

    lv_obj_t *lm = lv_label_create(box);
    lv_label_set_text(lm, "Firmware Mode:");
    lv_obj_set_style_text_color(lm, COL_MUTED, 0);
    lv_obj_align(lm, LV_ALIGN_TOP_LEFT, 0, 34);

    s_br_btn_direct = create_btn(box, "Direct (ESP-IDF)", 180, 36, COL_SURFACE_ALT, COL_TEXT,
                                 on_br_mode_click, (void *)(intptr_t)BRANCH_MODE_DIRECT);
    lv_obj_align(s_br_btn_direct, LV_ALIGN_TOP_LEFT, 130, 26);

    s_br_btn_esphome = create_btn(box, "ESPHome", 180, 36, COL_SURFACE_ALT, COL_TEXT,
                                  on_br_mode_click, (void *)(intptr_t)BRANCH_MODE_ESPHOME);
    lv_obj_align(s_br_btn_esphome, LV_ALIGN_TOP_LEFT, 322, 26);
    refresh_branch_mode_btns();

    lv_obj_t *lh = lv_label_create(box);
    lv_label_set_text(lh, "Board IP / Host:");
    lv_obj_set_style_text_color(lh, COL_MUTED, 0);
    lv_obj_align(lh, LV_ALIGN_TOP_LEFT, 0, 82);

    s_ta_brhost = lv_textarea_create(box);
    lv_textarea_set_one_line(s_ta_brhost, true);
    lv_textarea_set_placeholder_text(s_ta_brhost, "192.168.1.60");
    lv_textarea_set_text(s_ta_brhost, cfg.host);
    lv_obj_set_size(s_ta_brhost, 456, 38);
    lv_obj_align(s_ta_brhost, LV_ALIGN_TOP_RIGHT, 0, 74);

    lv_obj_t *lnote = lv_label_create(box);
    lv_label_set_text(lnote, "Requires github.com/Rehaell/pandabranchcustom firmware on the board.");
    lv_obj_set_style_text_font(lnote, &lv_font_montserrat_14, 0);
    lv_obj_set_style_text_color(lnote, COL_AMBER, 0);
    lv_obj_align(lnote, LV_ALIGN_TOP_LEFT, 0, 124);

    lv_obj_t *bs = create_btn(box, "Save", 140, 38, COL_ACCENT, COL_BG, on_br_save, NULL);
    lv_obj_align(bs, LV_ALIGN_BOTTOM_RIGHT, 0, 0);
    lv_obj_t *bc = create_btn(box, "Cancel", 120, 38, COL_SURFACE_ALT, COL_TEXT, on_br_cancel, NULL);
    lv_obj_align(bc, LV_ALIGN_BOTTOM_RIGHT, -150, 0);

    s_brkb = lv_keyboard_create(s_brmodal);
    lv_obj_set_size(s_brkb, PANDA_LCD_H_RES, 212);
    lv_obj_align(s_brkb, LV_ALIGN_BOTTOM_MID, 0, 0);
    lv_keyboard_set_textarea(s_brkb, s_ta_brhost);
}

static void on_branch_refresh_click(lv_event_t *e)
{
    (void)e;
    branch_client_refresh();
}

static void on_branch_port_click(lv_event_t *e)
{
    int idx = (int)(intptr_t)lv_event_get_user_data(e);
    bool is_24v = (idx >= 5);
    uint8_t port_id = (uint8_t)((is_24v ? (idx - 5) : idx) + 1);
    branch_status_t st = {0};
    branch_client_get_status(&st);
    uint8_t mask = is_24v ? st.mx24v_on_mask : st.usb_on_mask;
    bool cur_on = ((mask >> (port_id - 1)) & 1) != 0;
    branch_client_set_port(is_24v, port_id, !cur_on);
}

static void on_branch_all_click(lv_event_t *e)
{
    int code = (int)(intptr_t)lv_event_get_user_data(e);
    bool is_24v = (code >= 2);
    bool on     = (code & 1) != 0;
    branch_client_set_all(is_24v, on);
}

static void populate_wifi_list(const wifi_mgr_status_t *st)
{
    if (!s_wifi_list) return;
    lv_obj_clean(s_wifi_list);
    if (st->ap_count == 0) {
        lv_list_add_text(s_wifi_list, "Tap 'Scan' to find 2.4 GHz Wi-Fi networks.");
        return;
    }
    static char s_ssids[WIFI_MGR_MAX_APS][33];
    for (size_t i = 0; i < st->ap_count; i++) {
        strncpy(s_ssids[i], st->aps[i].ssid, 32);
        s_ssids[i][32] = '\0';
        char row[64];
        snprintf(row, sizeof(row), "%s (%d dBm)", s_ssids[i][0] ? s_ssids[i] : "<Hidden>", st->aps[i].rssi);
        lv_obj_t *btn = lv_list_add_btn(s_wifi_list, LV_SYMBOL_WIFI, row);
        lv_obj_set_style_bg_color(btn, COL_SURFACE_ALT, 0);
        lv_obj_set_style_text_color(btn, COL_TEXT, 0);
        lv_obj_add_event_cb(btn, on_ap_click, LV_EVENT_CLICKED, s_ssids[i]);
    }
}

/* ---------------- Periodic UI Refresh (1 Hz) ---------------- */
static void ui_refresh_cb(lv_timer_t *timer)
{
    (void)timer;
    char buf[160];

    /* Network Date & Time (YYYY-MM-DD HH:MM via SNTP or browser sync) */
    if (!wifi_manager_get_time_str(buf, sizeof(buf))) {
        snprintf(buf, sizeof(buf), "Syncing time...");
    }
    lv_label_set_text(s_lbl_top_clock, buf);

    /* Status bar compact CPU & Memory info */
    size_t free_int_kb   = heap_caps_get_free_size(MALLOC_CAP_INTERNAL) / 1024;
    size_t free_psram_kb = heap_caps_get_free_size(MALLOC_CAP_SPIRAM) / 1024;
    snprintf(buf, sizeof(buf), "240M %uK/%.1fM",
             (unsigned)free_int_kb, (float)free_psram_kb / 1024.0f);
    lv_label_set_text(s_lbl_top_sys, buf);

    /* Wi-Fi */
    wifi_mgr_status_t wst;
    wifi_manager_get_status(&wst);

    if (wst.state == WIFI_STATE_CONNECTED) {
        snprintf(buf, sizeof(buf), LV_SYMBOL_WIFI " %s", wst.ip_str);
        lv_label_set_text(s_lbl_top_wifi, buf);
        lv_obj_set_style_text_color(s_lbl_top_wifi, COL_ACCENT, 0);

        snprintf(buf, sizeof(buf), "%s (%s | %d dBm)", wst.ssid, wst.ip_str, wst.rssi);
        lv_label_set_text(s_lbl_wifi_status, buf);

        snprintf(buf, sizeof(buf), "Browser setup: http://%s/", wst.ip_str);
        lv_label_set_text(s_lbl_web_hint, buf);

        /* Auto-connect to active Bambu printer once Wi-Fi is online */
        if (!s_auto_connected) {
            s_auto_connected = true;
            bambu_printer_cfg_t active_cfg = {0};
            if (bambu_store_get_active(&active_cfg)) {
                bambu_mqtt_connect(&active_cfg);
            }
        }
    } else {
        lv_label_set_text(s_lbl_top_wifi, wst.state == WIFI_STATE_CONNECTING ? LV_SYMBOL_WIFI " ..." : LV_SYMBOL_WIFI " Off");
        lv_obj_set_style_text_color(s_lbl_top_wifi, COL_MUTED, 0);
        lv_label_set_text(s_lbl_wifi_status, "Wi-Fi not connected");
        lv_label_set_text(s_lbl_web_hint, "Connect Wi-Fi in Settings for LAN & Web setup");
    }
    update_settings_left_layout(wst.state == WIFI_STATE_CONNECTED);

    if (s_prev_scanning && !wst.scanning) {
        s_wifi_list_dirty = true;
        if (s_btn_wifi_scan) {
            lv_obj_t *l = lv_obj_get_child(s_btn_wifi_scan, 0);
            if (l) lv_label_set_text(l, "Scan");
        }
    }
    s_prev_scanning = wst.scanning;
    if (s_wifi_list_dirty) {
        s_wifi_list_dirty = false;
        populate_wifi_list(&wst);
    }

    /* Panda Sense Ambient Temp & Humidity buttons on Home */
    if (s_latest_env.valid) {
        snprintf(buf, sizeof(buf), "Ambient\n%.1f C", s_latest_env.temperature_c);
        lv_label_set_text(s_lbl_home_amb_temp, buf);
        snprintf(buf, sizeof(buf), "Humidity\n%.1f %%", s_latest_env.humidity_rh);
        lv_label_set_text(s_lbl_home_amb_hum, buf);
    } else {
        lv_label_set_text(s_lbl_home_amb_temp, "Ambient\n--.- C");
        lv_label_set_text(s_lbl_home_amb_hum, "Humidity\n--.- %");
    }

    /* Bambu Lab Printer Telemetry */
    bambu_printer_cfg_t pcfg = {0};
    bool has_cfg = bambu_store_get_active(&pcfg);
    bambu_telemetry_t tel;
    bambu_mqtt_get_telemetry(&tel);

    if (!has_cfg) {
        lv_label_set_text(s_lbl_top_printer, "No Printer Configured");
        lv_obj_set_style_text_color(s_lbl_top_printer, COL_AMBER, 0);
    } else if (tel.conn_state == BAMBU_CONN_CONNECTED) {
        snprintf(buf, sizeof(buf), "%s  [Online]", pcfg.name);
        lv_label_set_text(s_lbl_top_printer, buf);
        lv_obj_set_style_text_color(s_lbl_top_printer, COL_ACCENT, 0);
    } else if (tel.conn_state == BAMBU_CONN_CONNECTING) {
        snprintf(buf, sizeof(buf), "%s  [Connecting...]", pcfg.name);
        lv_label_set_text(s_lbl_top_printer, buf);
        lv_obj_set_style_text_color(s_lbl_top_printer, COL_AMBER, 0);
    } else {
        snprintf(buf, sizeof(buf), "%s  [Offline]", pcfg.name);
        lv_label_set_text(s_lbl_top_printer, buf);
        lv_obj_set_style_text_color(s_lbl_top_printer, COL_RED, 0);
    }

    /* Status Bar Notification (HMS alerts / stage info, fallback to Panda Sense) */
    if (tel.notif_level >= 2 && tel.notification[0] != '\0') {
        snprintf(buf, sizeof(buf), LV_SYMBOL_WARNING " %s", tel.notification);
        lv_label_set_text(s_lbl_top_notif, buf);
        lv_obj_set_style_text_color(s_lbl_top_notif, COL_RED, 0);
    } else if (tel.notif_level == 1 && tel.notification[0] != '\0') {
        snprintf(buf, sizeof(buf), LV_SYMBOL_BELL " %s", tel.notification);
        lv_label_set_text(s_lbl_top_notif, buf);
        lv_obj_set_style_text_color(s_lbl_top_notif, COL_BLUE, 0);
    } else if (s_latest_env.valid) {
        snprintf(buf, sizeof(buf), "%.1f C | %.0f%% RH", s_latest_env.temperature_c, s_latest_env.humidity_rh);
        lv_label_set_text(s_lbl_top_notif, buf);
        lv_obj_set_style_text_color(s_lbl_top_notif, COL_MUTED, 0);
    } else {
        lv_label_set_text(s_lbl_top_notif, "");
    }

    /* Home print status */
    lv_label_set_text(s_lbl_job_name, tel.subtask_name[0] ? tel.subtask_name : "No Active Print");
    lv_label_set_text(s_lbl_job_state, tel.gcode_state[0] ? tel.gcode_state : "OFFLINE");
    lv_color_t st_col = COL_MUTED;
    if (strcmp(tel.gcode_state, "RUNNING") == 0) st_col = COL_ACCENT;
    else if (strcmp(tel.gcode_state, "PAUSE") == 0) st_col = COL_AMBER;
    else if (strcmp(tel.gcode_state, "FAILED") == 0) st_col = COL_RED;
    lv_obj_set_style_text_color(s_lbl_job_state, st_col, 0);

    lv_bar_set_value(s_bar_progress, tel.progress_pct, LV_ANIM_OFF);
    snprintf(buf, sizeof(buf), "%d%%", tel.progress_pct);
    lv_label_set_text(s_lbl_progress_pct, buf);

    char start_str[12] = "--:--";
    if (tel.start_epoch >= 1700000000) {
        time_t st = (time_t)tel.start_epoch;
        struct tm tm_st;
        localtime_r(&st, &tm_st);
        snprintf(start_str, sizeof(start_str), "%02d:%02d", tm_st.tm_hour, tm_st.tm_min);
    }
    char fin_str[12] = "--h--m";
    if (tel.end_epoch >= 1700000000) {
        time_t fin = (time_t)tel.end_epoch;
        struct tm tm_fin;
        localtime_r(&fin, &tm_fin);
        snprintf(fin_str, sizeof(fin_str), "%02dh%02dm", tm_fin.tm_hour, tm_fin.tm_min);
    } else if (tel.remaining_min > 0) {
        time_t now = 0;
        time(&now);
        if (now >= 1700000000) {
            time_t fin = now + (time_t)tel.remaining_min * 60;
            struct tm tm_fin;
            localtime_r(&fin, &tm_fin);
            snprintf(fin_str, sizeof(fin_str), "%02dh%02dm", tm_fin.tm_hour, tm_fin.tm_min);
        }
    }
    snprintf(buf, sizeof(buf), "Start: %s\nLayer: %d / %d\nETA %dh%02dm at %s",
             start_str, tel.layer_num, tel.total_layers,
             tel.remaining_min / 60, tel.remaining_min % 60, fin_str);
    lv_label_set_text(s_lbl_job_meta, buf);

    /* Current Layer live camera / image (or chibi cyberpunk panda when idle/finished) */
    bool is_printing = (strcmp(tel.gcode_state, "RUNNING") == 0 ||
                        strcmp(tel.gcode_state, "PAUSE") == 0 ||
                        strcmp(tel.gcode_state, "PREPARE") == 0);
    /* Active printer (printing, paused, preparing, heating nozzle/bed, or running a stage) -> dim 5% only, never screen-off */
    bool printer_active = is_printing ||
                          (tel.nozzle_target > 0.5f) ||
                          (tel.bed_target > 0.5f) ||
                          (tel.remaining_min > 0) ||
                          (tel.notif_level > 0 && strncmp(tel.notif_code, "STAGE_", 6) == 0);
    backlight_set_printing(printer_active);
    refresh_power_buttons();
    bool th_ready = false, th_loading = false, th_jpeg = false;
    uint32_t th_ver = 0;
    uint16_t th_w = 0, th_h = 0;
    bambu_thumb_get_status(&th_ready, &th_loading, &th_jpeg, &th_ver, &th_w, &th_h);

    /* Cam Snaps image cache update (if enabled & configured) */
    bool use_camsnap_home = false;
    if (cam_snaps_is_enabled()) {
        cam_snaps_status_t csst;
        cam_snaps_cfg_t cscfg;
        cam_snaps_get_status(&csst);
        cam_snaps_get_config(&cscfg);

        if (csst.ready && csst.width > 0 && csst.height > 0 && csst.ver != s_lv_snap_ver) {
            uint8_t *new_snap = NULL;
            size_t new_len = 0;
            bool is_jpg = false;
            if (cam_snaps_copy_image(&new_snap, &new_len, &is_jpg) == ESP_OK) {
                /* Detach all widgets referencing old buffer before freeing */
                if (s_showing_camsnap && s_img_thumb) lv_img_set_src(s_img_thumb, NULL);
                if (s_img_snaps_preview) lv_img_set_src(s_img_snaps_preview, NULL);
                if (s_img_snap_big)      lv_img_set_src(s_img_snap_big, NULL);

                free(s_lv_snap_buf);
                s_lv_snap_buf = new_snap;
                s_lv_snap_ver = csst.ver;
                s_lv_snap_w   = csst.width;
                s_lv_snap_h   = csst.height;
                memset(&s_lv_snap_dsc, 0, sizeof(s_lv_snap_dsc));
                s_lv_snap_dsc.header.cf = is_jpg ? LV_IMG_CF_RAW : LV_IMG_CF_RAW_ALPHA;
                s_lv_snap_dsc.header.w  = csst.width;
                s_lv_snap_dsc.header.h  = csst.height;
                s_lv_snap_dsc.data_size = (uint32_t)new_len;
                s_lv_snap_dsc.data      = s_lv_snap_buf;

                if (s_img_snaps_preview) apply_snap_to_img(s_img_snaps_preview, 650, 300, false);
                if (s_img_snap_big) {
                    apply_snap_to_img(s_img_snap_big, 770, 410, false);
                    if (s_lbl_snap_big_hdr) {
                        snprintf(buf, sizeof(buf), "Cam Snap (%ux%u) - tap to close", s_lv_snap_w, s_lv_snap_h);
                        lv_label_set_text(s_lbl_snap_big_hdr, buf);
                    }
                }
                if (s_showing_camsnap && s_img_thumb) {
                    apply_snap_to_img(s_img_thumb, 174, 222, true);
                }
            }
        }

        if (csst.configured && s_lv_snap_buf && s_lv_snap_w > 0 && s_lv_snap_h > 0) {
            use_camsnap_home = true;
        }

        if (s_lbl_snaps_hdr) {
            if (!csst.configured) {
                lv_label_set_text(s_lbl_snaps_hdr, "Cam Snaps  [Not Configured] - tap cog to set URL");
                lv_obj_set_style_text_color(s_lbl_snaps_hdr, COL_AMBER, 0);
                if (s_lbl_snaps_meta) lv_label_set_text(s_lbl_snaps_meta, "No snapshot URL configured.");
                if (s_img_snaps_preview) lv_obj_add_flag(s_img_snaps_preview, LV_OBJ_FLAG_HIDDEN);
            } else if (!csst.online) {
                snprintf(buf, sizeof(buf), "Cam Snaps  [Offline: %s]",
                         csst.error_msg[0] ? csst.error_msg : "Connecting...");
                lv_label_set_text(s_lbl_snaps_hdr, buf);
                lv_obj_set_style_text_color(s_lbl_snaps_hdr, COL_RED, 0);
                if (s_lbl_snaps_meta) lv_label_set_text(s_lbl_snaps_meta, cscfg.url);
            } else {
                const char *mstr = (cscfg.mode == CAM_SNAPS_MODE_RTSP) ? "RTSP" : "HTTP";
                snprintf(buf, sizeof(buf), "Cam Snaps  [%s | %ux%u %s]",
                         mstr, csst.width, csst.height, csst.is_jpeg ? "JPEG" : "PNG");
                lv_label_set_text(s_lbl_snaps_hdr, buf);
                lv_obj_set_style_text_color(s_lbl_snaps_hdr, COL_ACCENT, 0);
                if (s_lbl_snaps_meta) lv_label_set_text(s_lbl_snaps_meta, cscfg.url);
            }
        }
    }

    if (use_camsnap_home) {
        if (!s_showing_camsnap) {
            s_showing_camsnap = true;
            s_showing_idle = false;
            apply_snap_to_img(s_img_thumb, 174, 222, true);
        }
    } else if (!is_printing) {
        if (s_showing_camsnap || !s_showing_idle) {
            s_showing_camsnap = false;
            s_showing_idle = true;
            lv_img_set_src(s_img_thumb, &s_idle_png_dsc);
            lv_img_set_pivot(s_img_thumb, 80, 80);
            lv_img_set_zoom(s_img_thumb, 256);
            lv_obj_center(s_img_thumb);
            lv_obj_clear_flag(s_img_thumb, LV_OBJ_FLAG_HIDDEN);
        }
    } else {
        if (s_showing_camsnap || s_showing_idle || th_ver != s_lv_thumb_ver) {
            if (th_ready && th_w > 0 && th_h > 0) {
                uint8_t *new_img = NULL;
                size_t new_len = 0;
                bool is_jpg = false;
                if (bambu_thumb_copy_image(&new_img, &new_len, &is_jpg) == ESP_OK) {
                    s_showing_camsnap = false;
                    s_showing_idle = false;
                    s_lv_thumb_ver = th_ver;
                    lv_img_set_src(s_img_thumb, NULL);
                    free(s_lv_png_buf);
                    s_lv_png_buf = new_img;
                    memset(&s_lv_png_dsc, 0, sizeof(s_lv_png_dsc));
                    s_lv_png_dsc.header.cf = is_jpg ? LV_IMG_CF_RAW : LV_IMG_CF_RAW_ALPHA;
                    s_lv_png_dsc.header.w  = th_w;
                    s_lv_png_dsc.header.h  = th_h;
                    s_lv_png_dsc.data_size = (uint32_t)new_len;
                    s_lv_png_dsc.data      = s_lv_png_buf;

                    uint32_t zx = (170U * 256U) / th_w;
                    uint32_t zy = (214U * 256U) / th_h;
                    uint32_t zoom = (zx < zy) ? zx : zy;
                    if (zoom < 16) zoom = 16;
                    if (zoom > 512) zoom = 512;
                    lv_img_set_src(s_img_thumb, &s_lv_png_dsc);
                    lv_img_set_pivot(s_img_thumb, th_w / 2, th_h / 2);
                    lv_img_set_zoom(s_img_thumb, (uint16_t)zoom);
                    lv_obj_center(s_img_thumb);
                    lv_obj_clear_flag(s_img_thumb, LV_OBJ_FLAG_HIDDEN);
                }
            } else if (!s_showing_idle || s_showing_camsnap) {
                s_showing_camsnap = false;
                s_showing_idle = true;
                lv_img_set_src(s_img_thumb, &s_idle_png_dsc);
                lv_img_set_pivot(s_img_thumb, 80, 80);
                lv_img_set_zoom(s_img_thumb, 256);
                lv_obj_center(s_img_thumb);
                lv_obj_clear_flag(s_img_thumb, LV_OBJ_FLAG_HIDDEN);
            }
        }
    }

    lv_obj_t *pr_lbl = lv_obj_get_child(s_btn_pause_resume, 0);
    if (pr_lbl) {
        lv_label_set_text(pr_lbl, strcmp(tel.gcode_state, "PAUSE") == 0 ? LV_SYMBOL_PLAY "\nResume" : LV_SYMBOL_PAUSE "\nPause");
    }

    for (int i = 0; i < 4; i++) {
        if (s_spd_btns[i]) {
            bool sel = (tel.speed_level == i + 1);
            lv_obj_set_style_bg_color(s_spd_btns[i], sel ? COL_ACCENT : COL_SURFACE_ALT, 0);
            lv_obj_t *l = lv_obj_get_child(s_spd_btns[i], 0);
            if (l) lv_obj_set_style_text_color(l, sel ? COL_BG : COL_TEXT, 0);
        }
    }

    /* Temperatures */
    s_target_nozzle_cache = (int)tel.nozzle_target;
    s_target_bed_cache    = (int)tel.bed_target;

    snprintf(buf, sizeof(buf), "Nozzle\n%.1f C\n/ %.0f C", tel.nozzle_temp, tel.nozzle_target);
    lv_label_set_text(s_lbl_home_nozzle, buf);
    snprintf(buf, sizeof(buf), "Nozzle\n%.0f/%.0f C", tel.nozzle_temp, tel.nozzle_target);
    lv_label_set_text(s_lbl_ctrl_nozzle, buf);

    snprintf(buf, sizeof(buf), "Heatbed\n%.1f C\n/ %.0f C", tel.bed_temp, tel.bed_target);
    lv_label_set_text(s_lbl_home_bed, buf);
    snprintf(buf, sizeof(buf), "Heatbed\n%.0f/%.0f C", tel.bed_temp, tel.bed_target);
    lv_label_set_text(s_lbl_ctrl_bed, buf);

    /* Sync light & fan widgets without re-triggering MQTT commands */
    s_syncing_ui = true;
    if (tel.chamber_light_on) lv_obj_add_state(s_sw_light, LV_STATE_CHECKED);
    else                      lv_obj_clear_state(s_sw_light, LV_STATE_CHECKED);

    if (!lv_obj_has_state(s_sl_fan_part, LV_STATE_PRESSED)) {
        lv_slider_set_value(s_sl_fan_part, tel.part_fan_pct, LV_ANIM_OFF);
        snprintf(buf, sizeof(buf), "%d%%", tel.part_fan_pct);
        lv_label_set_text(s_lbl_fan_part, buf);
    }
    if (!lv_obj_has_state(s_sl_fan_aux, LV_STATE_PRESSED)) {
        lv_slider_set_value(s_sl_fan_aux, tel.aux_fan_pct, LV_ANIM_OFF);
        snprintf(buf, sizeof(buf), "%d%%", tel.aux_fan_pct);
        lv_label_set_text(s_lbl_fan_aux, buf);
    }
    if (!lv_obj_has_state(s_sl_fan_ch, LV_STATE_PRESSED)) {
        lv_slider_set_value(s_sl_fan_ch, tel.chamber_fan_pct, LV_ANIM_OFF);
        snprintf(buf, sizeof(buf), "%d%%", tel.chamber_fan_pct);
        lv_label_set_text(s_lbl_fan_ch, buf);
    }
    s_syncing_ui = false;

    /* AMS page update */
    if (tel.ams[0].present) {
        snprintf(buf, sizeof(buf), "AMS 1  |  Humidity: %d/5  |  Temp: %.1f C",
                 tel.ams[0].humidity, tel.ams[0].temp_c);
    } else {
        snprintf(buf, sizeof(buf), "AMS 1  (No AMS telemetry yet)");
    }
    lv_label_set_text(s_lbl_ams_hdr, buf);

    for (int i = 0; i < 4; i++) {
        const bambu_ams_tray_t *tr = &tel.ams[0].trays[i];
        bool is_active = (tel.active_tray == i);
        lv_obj_set_style_border_color(s_ams_cards[i], is_active ? COL_ACCENT : COL_BORDER, 0);
        lv_obj_set_style_border_width(s_ams_cards[i], is_active ? 2 : 1, 0);
        lv_obj_set_style_bg_color(s_ams_swatch[i], tr->present ? lv_color_hex(tr->color_rgb) : COL_SURFACE_ALT, 0);
        lv_label_set_text(s_ams_mat[i], tr->present ? tr->material : "Empty");
        if (tr->present && tr->remain_pct >= 0) {
            snprintf(buf, sizeof(buf), "%d%%", tr->remain_pct);
        } else {
            snprintf(buf, sizeof(buf), "--");
        }
        lv_label_set_text(s_ams_rem[i], buf);

        if (s_home_fil_btn[i]) {
            lv_obj_set_style_border_color(s_home_fil_btn[i], is_active ? COL_ACCENT : COL_BORDER, 0);
            lv_obj_set_style_border_width(s_home_fil_btn[i], is_active ? 2 : 1, 0);
            lv_obj_set_style_bg_color(s_home_fil_spool[i],
                                      tr->present ? lv_color_hex(tr->color_rgb) : COL_BG, 0);
            lv_label_set_text(s_home_fil_mat[i], (tr->present && tr->material[0]) ? tr->material : "--");
        }
    }

    if (s_home_fil_btn[4]) {
        bool ext_active = (tel.active_tray == 254);
        lv_obj_set_style_border_color(s_home_fil_btn[4], ext_active ? COL_ACCENT : COL_BORDER, 0);
        lv_obj_set_style_border_width(s_home_fil_btn[4], ext_active ? 2 : 1, 0);
        lv_obj_set_style_bg_color(s_home_fil_spool[4],
                                  tel.vt_tray.present ? lv_color_hex(tel.vt_tray.color_rgb) : COL_BG, 0);
        lv_label_set_text(s_home_fil_mat[4],
                          (tel.vt_tray.present && tel.vt_tray.material[0]) ? tel.vt_tray.material : "--");
    }

    if (tel.vt_tray.present) {
        snprintf(buf, sizeof(buf), "External Spool: %s (%d-%d C)%s",
                 tel.vt_tray.material, tel.vt_tray.temp_min, tel.vt_tray.temp_max,
                 tel.active_tray == 254 ? "  [ACTIVE]" : "");
    } else {
        snprintf(buf, sizeof(buf), "External Spool: Not configured");
    }
    lv_label_set_text(s_lbl_ext_spool, buf);

    /* SSDP discovered printers */
    refresh_discovered_list();

    /* Buddy (Bambuddy) page refresh */
    if (s_lbl_buddy_hdr) {
        bambuddy_status_t bst;
        bambuddy_cfg_t bcfg;
        bambuddy_client_get_status(&bst);
        bambuddy_client_get_config(&bcfg);

        if (!bst.configured) {
            lv_label_set_text(s_lbl_buddy_hdr, "Bambuddy  [Not Configured] - tap cog to set up");
            lv_obj_set_style_text_color(s_lbl_buddy_hdr, COL_AMBER, 0);
            lv_label_set_text(s_lbl_buddy_stats, "No Bambuddy host configured.\nTap the cog icon on the top right\nor configure via the Web UI.");
            lv_label_set_text(s_lbl_buddy_printers, "--");
            lv_label_set_text(s_lbl_buddy_queue, "--");
            lv_label_set_text(s_lbl_buddy_archives, "--");
        } else if (!bst.online) {
            snprintf(buf, sizeof(buf), "Bambuddy (%s)  [Offline]", bcfg.host);
            lv_label_set_text(s_lbl_buddy_hdr, buf);
            lv_obj_set_style_text_color(s_lbl_buddy_hdr, COL_RED, 0);
            lv_label_set_text(s_lbl_buddy_stats, bst.error_msg[0] ? bst.error_msg : "Connecting to Bambuddy...");
        } else {
            snprintf(buf, sizeof(buf), "Bambuddy (%s)  [Online]", bcfg.host);
            lv_label_set_text(s_lbl_buddy_hdr, buf);
            lv_obj_set_style_text_color(s_lbl_buddy_hdr, COL_ACCENT, 0);

            snprintf(buf, sizeof(buf),
                     "Total Prints:  %d\n"
                     "Success/Fail:  %d / %d\n"
                     "Print Time:    %.1f hrs\n"
                     "Filament:      %.0f g (%.2f kg)",
                     bst.total_prints, bst.success_prints, bst.failed_prints,
                     bst.total_hours, bst.total_filament_g, bst.total_filament_g / 1000.0f);
            lv_label_set_text(s_lbl_buddy_stats, buf);

            char lbuf[220];
            if (bst.printer_count == 0) {
                snprintf(lbuf, sizeof(lbuf), "No printers in Bambuddy");
            } else {
                int pos = 0;
                for (int i = 0; i < bst.printer_count && i < BAMBUDDY_MAX_ITEMS; i++) {
                    pos += snprintf(lbuf + pos, sizeof(lbuf) - pos, "%s%s [%s]",
                                    i ? "\n" : "", bst.printers[i].name, bst.printers[i].status);
                }
            }
            lv_label_set_text(s_lbl_buddy_printers, lbuf);

            if (bst.queue_count == 0) {
                snprintf(lbuf, sizeof(lbuf), "Queue is empty");
            } else {
                int pos = snprintf(lbuf, sizeof(lbuf), "%d queued:", bst.queue_count);
                for (int i = 0; i < bst.queue_count && i < 3; i++) {
                    pos += snprintf(lbuf + pos, sizeof(lbuf) - pos, "\n- %s (%s)",
                                    bst.queue[i].name, bst.queue[i].status);
                }
            }
            lv_label_set_text(s_lbl_buddy_queue, lbuf);

            if (bst.archive_count == 0) {
                snprintf(lbuf, sizeof(lbuf), "No recent archives");
            } else {
                int pos = 0;
                for (int i = 0; i < bst.archive_count && i < BAMBUDDY_MAX_ITEMS; i++) {
                    pos += snprintf(lbuf + pos, sizeof(lbuf) - pos, "%s%s (%s)",
                                    i ? "\n" : "", bst.archives[i].name, bst.archives[i].status);
                }
            }
            lv_label_set_text(s_lbl_buddy_archives, lbuf);
        }
    }

    /* Branch Plus page refresh */
    if (s_lbl_branch_hdr) {
        branch_status_t brst;
        branch_cfg_t brcfg;
        branch_client_get_status(&brst);
        branch_client_get_config(&brcfg);
        const char *mstr = (brcfg.mode == BRANCH_MODE_ESPHOME) ? "ESPHome" : "Direct";

        if (!brst.configured) {
            lv_label_set_text(s_lbl_branch_hdr, "Branch Plus  [Not Configured] - tap cog to set up");
            lv_obj_set_style_text_color(s_lbl_branch_hdr, COL_AMBER, 0);
        } else if (!brst.online) {
            if (brst.error_msg[0]) {
                snprintf(buf, sizeof(buf), "Branch (%s) [Offline: %s]", mstr, brst.error_msg);
            } else {
                snprintf(buf, sizeof(buf), "Branch Plus (%s | %s)  [Offline]", brcfg.host, mstr);
            }
            lv_label_set_text(s_lbl_branch_hdr, buf);
            lv_obj_set_style_text_color(s_lbl_branch_hdr, COL_RED, 0);
        } else {
            snprintf(buf, sizeof(buf), "Branch Plus (%s | %s)  [Online]", brcfg.host, mstr);
            lv_label_set_text(s_lbl_branch_hdr, buf);
            lv_obj_set_style_text_color(s_lbl_branch_hdr, COL_ACCENT, 0);
        }

        for (int i = 0; i < BRANCH_PORT_COUNT; i++) {
            bool u_on  = ((brst.usb_on_mask >> i) & 1) != 0;
            bool u_err = ((brst.usb_err_mask >> i) & 1) != 0;
            if (s_br_usb_btn[i]) {
                lv_obj_set_style_border_color(s_br_usb_btn[i], u_err ? COL_RED : (u_on ? COL_ACCENT : COL_BORDER), 0);
                lv_obj_set_style_border_width(s_br_usb_btn[i], (u_err || u_on) ? 2 : 1, 0);
                lv_obj_set_style_bg_color(s_br_usb_btn[i], u_err ? lv_color_hex(0x3B161C) : COL_SURFACE_ALT, 0);
            }
            if (s_br_usb_st[i]) {
                lv_label_set_text(s_br_usb_st[i], u_on ? "ON" : "OFF");
                lv_obj_set_style_text_color(s_br_usb_st[i], u_on ? COL_ACCENT : COL_MUTED, 0);
            }
            if (s_br_usb_warn[i]) {
                if (u_err) {
                    lv_label_set_text(s_br_usb_warn[i], LV_SYMBOL_WARNING " FAULT");
                    lv_obj_clear_flag(s_br_usb_warn[i], LV_OBJ_FLAG_HIDDEN);
                } else {
                    lv_obj_add_flag(s_br_usb_warn[i], LV_OBJ_FLAG_HIDDEN);
                }
            }

            bool m_on  = ((brst.mx24v_on_mask >> i) & 1) != 0;
            bool m_err = ((brst.mx24v_err_mask >> i) & 1) != 0;
            if (s_br_mx_btn[i]) {
                lv_obj_set_style_border_color(s_br_mx_btn[i], m_err ? COL_RED : (m_on ? COL_BLUE : COL_BORDER), 0);
                lv_obj_set_style_border_width(s_br_mx_btn[i], (m_err || m_on) ? 2 : 1, 0);
                lv_obj_set_style_bg_color(s_br_mx_btn[i], m_err ? lv_color_hex(0x3B161C) : COL_SURFACE_ALT, 0);
            }
            if (s_br_mx_st[i]) {
                lv_label_set_text(s_br_mx_st[i], m_on ? "ON" : "OFF");
                lv_obj_set_style_text_color(s_br_mx_st[i], m_on ? COL_BLUE : COL_MUTED, 0);
            }
            if (s_br_mx_warn[i]) {
                if (m_err) {
                    lv_label_set_text(s_br_mx_warn[i], LV_SYMBOL_WARNING " FAULT");
                    lv_obj_clear_flag(s_br_mx_warn[i], LV_OBJ_FLAG_HIDDEN);
                } else {
                    lv_obj_add_flag(s_br_mx_warn[i], LV_OBJ_FLAG_HIDDEN);
                }
            }
        }
    }

    /* CPU & Memory info on Settings page */
    if (s_lbl_sys_hw) {
        esp_chip_info_t chip;
        esp_chip_info(&chip);
        size_t free_int   = heap_caps_get_free_size(MALLOC_CAP_INTERNAL) / 1024;
        size_t free_psram = heap_caps_get_free_size(MALLOC_CAP_SPIRAM) / 1024;
        size_t min_heap   = esp_get_minimum_free_heap_size() / 1024;
        snprintf(buf, sizeof(buf),
                 "CPU: ESP32-S3 (%d cores @ 240 MHz)\n"
                 "SRAM Free: %u KB  |  PSRAM: %u KB\n"
                 "Min Free Heap: %u KB",
                 chip.cores, (unsigned)free_int, (unsigned)free_psram, (unsigned)min_heap);
        lv_label_set_text(s_lbl_sys_hw, buf);
    }

    /* OTA info on Settings page */
    ota_slot_info_t ota;
    ota_server_get_info(&ota);
    if (ota.ota_in_progress) {
        snprintf(buf, sizeof(buf), "OTA Flashing: %d%%...", ota.ota_progress_pct);
    } else {
        snprintf(buf, sizeof(buf), "FW: v" PANDA_FW_VERSION " (%s) | Other: %s\nWeb UI: %s%s",
                 ota.running_label, ota.other_label,
                 wst.state == WIFI_STATE_CONNECTED ? "http://" : "connect Wi-Fi",
                 wst.state == WIFI_STATE_CONNECTED ? wst.ip_str : "");
    }
    lv_label_set_text(s_lbl_ota_info, buf);
    if (ota.other_valid) lv_obj_clear_state(s_btn_switch_slot, LV_STATE_DISABLED);
    else                 lv_obj_add_state(s_btn_switch_slot, LV_STATE_DISABLED);
}

/* ---------------- Sensor Polling Task ---------------- */
static void sensor_poll_task(void *arg)
{
    (void)arg;
    while (1) {
        aht30_reading_t r = {0};
        if (sensor_aht30_read(&r) == ESP_OK && r.valid) s_latest_env = r;
        else s_latest_env.valid = false;
        vTaskDelay(pdMS_TO_TICKS(2000));
    }
}

/* ---------------- Screen Builders ---------------- */
static void build_home_page(lv_obj_t *p)
{
    /* 1. Compact Print Status Card (~50% width: 214 x 278) */
    lv_obj_t *c_job = create_card(p, "Print Status", 214, 278);
    lv_obj_align(c_job, LV_ALIGN_TOP_LEFT, 0, 0);

    s_lbl_job_state = lv_label_create(c_job);
    lv_label_set_text(s_lbl_job_state, "OFFLINE");
    lv_obj_set_style_text_font(s_lbl_job_state, &lv_font_montserrat_14, 0);
    lv_obj_align(s_lbl_job_state, LV_ALIGN_TOP_RIGHT, 0, 0);

    s_lbl_job_name = lv_label_create(c_job);
    lv_label_set_text(s_lbl_job_name, "No Active Print");
    lv_obj_set_style_text_font(s_lbl_job_name, &lv_font_montserrat_14, 0);
    lv_obj_set_style_text_color(s_lbl_job_name, COL_TEXT, 0);
    lv_obj_set_width(s_lbl_job_name, 192);
    lv_label_set_long_mode(s_lbl_job_name, LV_LABEL_LONG_DOT);
    lv_obj_align(s_lbl_job_name, LV_ALIGN_TOP_LEFT, 0, 22);

    /* Horizontal progress bar with current % inside */
    s_bar_progress = lv_bar_create(c_job);
    lv_obj_set_size(s_bar_progress, 192, 26);
    lv_bar_set_range(s_bar_progress, 0, 100);
    lv_bar_set_value(s_bar_progress, 0, LV_ANIM_OFF);
    lv_obj_set_style_radius(s_bar_progress, 6, LV_PART_MAIN);
    lv_obj_set_style_radius(s_bar_progress, 6, LV_PART_INDICATOR);
    lv_obj_set_style_bg_color(s_bar_progress, COL_SURFACE_ALT, LV_PART_MAIN);
    lv_obj_set_style_bg_color(s_bar_progress, COL_ACCENT, LV_PART_INDICATOR);
    lv_obj_align(s_bar_progress, LV_ALIGN_TOP_MID, 0, 48);

    s_lbl_progress_pct = lv_label_create(s_bar_progress);
    lv_label_set_text(s_lbl_progress_pct, "0%");
    lv_obj_set_style_text_font(s_lbl_progress_pct, &lv_font_montserrat_14, 0);
    lv_obj_set_style_text_color(s_lbl_progress_pct, COL_TEXT, 0);
    lv_obj_center(s_lbl_progress_pct);

    s_lbl_job_meta = lv_label_create(c_job);
    lv_label_set_text(s_lbl_job_meta, "Start: --:--\nLayer: 0 / 0\nETA 0h00m at --h--m");
    lv_obj_set_style_text_font(s_lbl_job_meta, &lv_font_montserrat_14, 0);
    lv_obj_set_style_text_color(s_lbl_job_meta, COL_TEXT, 0);
    lv_obj_set_style_text_line_space(s_lbl_job_meta, 6, 0);
    lv_obj_align(s_lbl_job_meta, LV_ALIGN_TOP_LEFT, 2, 86);

    s_btn_pause_resume = create_btn(c_job, LV_SYMBOL_PAUSE "\nPause", 92, 68, COL_AMBER, COL_BG, on_pause_resume_click, NULL);
    lv_obj_set_style_text_font(lv_obj_get_child(s_btn_pause_resume, 0), &lv_font_montserrat_16, 0);
    lv_obj_set_style_text_align(lv_obj_get_child(s_btn_pause_resume, 0), LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_align(s_btn_pause_resume, LV_ALIGN_BOTTOM_LEFT, 0, 0);

    lv_obj_t *b_stop = create_btn(c_job, LV_SYMBOL_STOP "\nStop", 92, 68, COL_RED, COL_TEXT, on_stop_click, NULL);
    lv_obj_set_style_text_font(lv_obj_get_child(b_stop, 0), &lv_font_montserrat_16, 0);
    lv_obj_set_style_text_align(lv_obj_get_child(b_stop, 0), LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_align(b_stop, LV_ALIGN_BOTTOM_RIGHT, 0, 0);

    /* 2. Current Layer / Idle Mascot Card (200 x 278) */
    lv_obj_t *c_th = create_card(p, "Current Layer", 200, 278);
    lv_obj_align(c_th, LV_ALIGN_TOP_LEFT, 224, 0);

    /* Initialize embedded 160x160 chibi cyberpunk panda PNG descriptor */
    memset(&s_idle_png_dsc, 0, sizeof(s_idle_png_dsc));
    s_idle_png_dsc.header.cf = LV_IMG_CF_RAW_ALPHA;
    s_idle_png_dsc.header.w  = 160;
    s_idle_png_dsc.header.h  = 160;
    s_idle_png_dsc.data_size = (uint32_t)(panda_idle_png_end - panda_idle_png_start);
    s_idle_png_dsc.data      = panda_idle_png_start;

    lv_obj_t *th_frame = lv_obj_create(c_th);
    lv_obj_set_size(th_frame, 178, 226);
    lv_obj_align(th_frame, LV_ALIGN_BOTTOM_MID, 0, 0);
    lv_obj_set_style_bg_color(th_frame, COL_BG, 0);
    lv_obj_set_style_border_color(th_frame, COL_BORDER, 0);
    lv_obj_set_style_border_width(th_frame, 1, 0);
    lv_obj_set_style_radius(th_frame, 8, 0);
    lv_obj_set_style_pad_all(th_frame, 2, 0);
    lv_obj_clear_flag(th_frame, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_flag(th_frame, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_event_cb(th_frame, open_snap_lightbox, LV_EVENT_CLICKED, NULL);

    s_img_thumb = lv_img_create(th_frame);
    lv_obj_clear_flag(s_img_thumb, LV_OBJ_FLAG_CLICKABLE);
    lv_img_set_src(s_img_thumb, &s_idle_png_dsc);
    lv_obj_center(s_img_thumb);
    s_showing_idle = true;

    /* 3. Temperatures & Chamber Light Card (250 x 278) */
    lv_obj_t *c_tmp = create_card(p, "Thermals & Light", 250, 278);
    lv_obj_align(c_tmp, LV_ALIGN_TOP_RIGHT, 0, 0);

    /* Two side-by-side square temperature buttons (tap to open Control) */
    lv_obj_t *btn_noz = lv_btn_create(c_tmp);
    lv_obj_set_size(btn_noz, 108, 100);
    lv_obj_align(btn_noz, LV_ALIGN_TOP_LEFT, 0, 24);
    lv_obj_set_style_bg_color(btn_noz, COL_SURFACE_ALT, 0);
    lv_obj_set_style_border_color(btn_noz, COL_AMBER, 0);
    lv_obj_set_style_border_width(btn_noz, 1, 0);
    lv_obj_set_style_radius(btn_noz, 10, 0);
    lv_obj_set_style_shadow_width(btn_noz, 0, 0);
    lv_obj_add_event_cb(btn_noz, on_thermal_btn_click, LV_EVENT_CLICKED, NULL);

    s_lbl_home_nozzle = lv_label_create(btn_noz);
    lv_label_set_text(s_lbl_home_nozzle, "Nozzle\n--.- C\n/ -- C");
    lv_obj_set_style_text_font(s_lbl_home_nozzle, &lv_font_montserrat_16, 0);
    lv_obj_set_style_text_color(s_lbl_home_nozzle, COL_TEXT, 0);
    lv_obj_set_style_text_align(s_lbl_home_nozzle, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_set_style_text_line_space(s_lbl_home_nozzle, 3, 0);
    lv_obj_center(s_lbl_home_nozzle);

    lv_obj_t *btn_bed = lv_btn_create(c_tmp);
    lv_obj_set_size(btn_bed, 108, 100);
    lv_obj_align(btn_bed, LV_ALIGN_TOP_RIGHT, 0, 24);
    lv_obj_set_style_bg_color(btn_bed, COL_SURFACE_ALT, 0);
    lv_obj_set_style_border_color(btn_bed, COL_BLUE, 0);
    lv_obj_set_style_border_width(btn_bed, 1, 0);
    lv_obj_set_style_radius(btn_bed, 10, 0);
    lv_obj_set_style_shadow_width(btn_bed, 0, 0);
    lv_obj_add_event_cb(btn_bed, on_thermal_btn_click, LV_EVENT_CLICKED, NULL);

    s_lbl_home_bed = lv_label_create(btn_bed);
    lv_label_set_text(s_lbl_home_bed, "Heatbed\n--.- C\n/ -- C");
    lv_obj_set_style_text_font(s_lbl_home_bed, &lv_font_montserrat_16, 0);
    lv_obj_set_style_text_color(s_lbl_home_bed, COL_TEXT, 0);
    lv_obj_set_style_text_align(s_lbl_home_bed, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_set_style_text_line_space(s_lbl_home_bed, 3, 0);
    lv_obj_center(s_lbl_home_bed);

    /* Two smaller square buttons for Panda Sense Ambient Temp & Humidity */
    lv_obj_t *btn_at = lv_btn_create(c_tmp);
    lv_obj_set_size(btn_at, 108, 66);
    lv_obj_align(btn_at, LV_ALIGN_TOP_LEFT, 0, 134);
    lv_obj_set_style_bg_color(btn_at, COL_BG, 0);
    lv_obj_set_style_border_color(btn_at, COL_BORDER, 0);
    lv_obj_set_style_border_width(btn_at, 1, 0);
    lv_obj_set_style_radius(btn_at, 8, 0);
    lv_obj_set_style_shadow_width(btn_at, 0, 0);

    s_lbl_home_amb_temp = lv_label_create(btn_at);
    lv_label_set_text(s_lbl_home_amb_temp, "Ambient\n--.- C");
    lv_obj_set_style_text_font(s_lbl_home_amb_temp, &lv_font_montserrat_14, 0);
    lv_obj_set_style_text_color(s_lbl_home_amb_temp, COL_TEXT, 0);
    lv_obj_set_style_text_align(s_lbl_home_amb_temp, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_center(s_lbl_home_amb_temp);

    lv_obj_t *btn_ah = lv_btn_create(c_tmp);
    lv_obj_set_size(btn_ah, 108, 66);
    lv_obj_align(btn_ah, LV_ALIGN_TOP_RIGHT, 0, 134);
    lv_obj_set_style_bg_color(btn_ah, COL_BG, 0);
    lv_obj_set_style_border_color(btn_ah, COL_BORDER, 0);
    lv_obj_set_style_border_width(btn_ah, 1, 0);
    lv_obj_set_style_radius(btn_ah, 8, 0);
    lv_obj_set_style_shadow_width(btn_ah, 0, 0);

    s_lbl_home_amb_hum = lv_label_create(btn_ah);
    lv_label_set_text(s_lbl_home_amb_hum, "Humidity\n--.- %");
    lv_obj_set_style_text_font(s_lbl_home_amb_hum, &lv_font_montserrat_14, 0);
    lv_obj_set_style_text_color(s_lbl_home_amb_hum, COL_BLUE, 0);
    lv_obj_set_style_text_align(s_lbl_home_amb_hum, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_center(s_lbl_home_amb_hum);

    lv_obj_t *l_lt = lv_label_create(c_tmp);
    lv_label_set_text(l_lt, "Chamber Light");
    lv_obj_set_style_text_font(l_lt, &lv_font_montserrat_16, 0);
    lv_obj_set_style_text_color(l_lt, COL_TEXT, 0);
    lv_obj_align(l_lt, LV_ALIGN_BOTTOM_LEFT, 0, -10);

    s_sw_light = lv_switch_create(c_tmp);
    lv_obj_align(s_sw_light, LV_ALIGN_BOTTOM_RIGHT, 0, -6);
    lv_obj_add_event_cb(s_sw_light, on_light_toggle, LV_EVENT_VALUE_CHANGED, NULL);

    /* Bottom Strip: Filaments (left) + Print Speed (right) */
    lv_obj_t *c_fil = create_card(p, "Filaments", 348, 126);
    lv_obj_align(c_fil, LV_ALIGN_BOTTOM_LEFT, 0, 0);

    const char *slot_names[5] = { "A1", "A2", "A3", "A4", "Ext" };
    for (int i = 0; i < 5; i++) {
        lv_obj_t *btn = lv_btn_create(c_fil);
        lv_obj_set_size(btn, 60, 80);
        lv_obj_set_style_bg_color(btn, COL_SURFACE_ALT, 0);
        lv_obj_set_style_border_color(btn, COL_BORDER, 0);
        lv_obj_set_style_border_width(btn, 1, 0);
        lv_obj_set_style_radius(btn, 8, 0);
        lv_obj_set_style_shadow_width(btn, 0, 0);
        lv_obj_set_style_pad_all(btn, 2, 0);
        lv_obj_align(btn, LV_ALIGN_BOTTOM_LEFT, i * 66, 0);
        lv_obj_add_event_cb(btn, on_open_ams_click, LV_EVENT_CLICKED, NULL);
        s_home_fil_btn[i] = btn;

        lv_obj_t *l_slot = lv_label_create(btn);
        lv_label_set_text(l_slot, slot_names[i]);
        lv_obj_set_style_text_font(l_slot, &lv_font_montserrat_14, 0);
        lv_obj_set_style_text_color(l_slot, COL_MUTED, 0);
        lv_obj_align(l_slot, LV_ALIGN_TOP_MID, 0, 0);

        lv_obj_t *spool = lv_obj_create(btn);
        lv_obj_set_size(spool, 30, 30);
        lv_obj_set_style_radius(spool, LV_RADIUS_CIRCLE, 0);
        lv_obj_set_style_bg_color(spool, COL_BG, 0);
        lv_obj_set_style_border_color(spool, COL_BORDER, 0);
        lv_obj_set_style_border_width(spool, 2, 0);
        lv_obj_set_style_pad_all(spool, 0, 0);
        lv_obj_clear_flag(spool, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_SCROLLABLE);
        lv_obj_align(spool, LV_ALIGN_CENTER, 0, 0);
        s_home_fil_spool[i] = spool;

        lv_obj_t *hub = lv_obj_create(spool);
        lv_obj_set_size(hub, 10, 10);
        lv_obj_set_style_radius(hub, LV_RADIUS_CIRCLE, 0);
        lv_obj_set_style_bg_color(hub, COL_SURFACE, 0);
        lv_obj_set_style_border_color(hub, COL_BORDER, 0);
        lv_obj_set_style_border_width(hub, 1, 0);
        lv_obj_clear_flag(hub, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_SCROLLABLE);
        lv_obj_center(hub);

        lv_obj_t *l_mat = lv_label_create(btn);
        lv_label_set_text(l_mat, "--");
        lv_obj_set_style_text_font(l_mat, &lv_font_montserrat_14, 0);
        lv_obj_set_style_text_color(l_mat, COL_TEXT, 0);
        lv_obj_set_width(l_mat, 54);
        lv_obj_set_style_text_align(l_mat, LV_TEXT_ALIGN_CENTER, 0);
        lv_label_set_long_mode(l_mat, LV_LABEL_LONG_CLIP);
        lv_obj_align(l_mat, LV_ALIGN_BOTTOM_MID, 0, 0);
        s_home_fil_mat[i] = l_mat;
    }

    lv_obj_t *c_spd = create_card(p, "Print Speed", 326, 126);
    lv_obj_align(c_spd, LV_ALIGN_BOTTOM_RIGHT, 0, 0);

    const char *spd_labels[4] = { "Silent", "Normal", "Fast", "Faster" };
    for (int i = 0; i < 4; i++) {
        int r = i / 2, c = i % 2;
        s_spd_btns[i] = create_btn(c_spd, spd_labels[i], 148, 34, COL_SURFACE_ALT, COL_TEXT,
                                   on_speed_click, (void *)(intptr_t)(i + 1));
        lv_obj_align(s_spd_btns[i], LV_ALIGN_TOP_LEFT, c * 156, 26 + r * 42);
    }
}

/* Embedded 24x24 monochrome icons (recolored via LVGL img_recolor) */
static const uint8_t s_ico_nozzle_map[] = {
    0x00, 0x00, 0x00, 0x00, 0x7e, 0x00, 0x00, 0x7e, 0x00, 0x0f, 0xff, 0xf0,
    0x0f, 0xff, 0xf0, 0x0c, 0x00, 0x30, 0x0f, 0xff, 0xf0, 0x0f, 0xff, 0xf0,
    0x03, 0xff, 0xc0, 0x03, 0xff, 0xc0, 0x0f, 0xff, 0xf0, 0x0f, 0xff, 0xf0,
    0x07, 0xff, 0xe0, 0x03, 0xff, 0xc0, 0x01, 0xff, 0x80, 0x00, 0xff, 0x00,
    0x00, 0x7e, 0x00, 0x00, 0x3c, 0x00, 0x00, 0x18, 0x00, 0x00, 0x18, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x7e, 0x00, 0x03, 0xff, 0xc0, 0x00, 0x00, 0x00,
};

static const uint8_t s_ico_bed_map[] = {
    0x00, 0x00, 0x00, 0x03, 0x0c, 0x30, 0x06, 0x18, 0x60, 0x06, 0x18, 0x60,
    0x03, 0x0c, 0x30, 0x01, 0x86, 0x18, 0x01, 0x86, 0x18, 0x03, 0x0c, 0x30,
    0x06, 0x18, 0x60, 0x03, 0x0c, 0x30, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x3f, 0xff, 0xfc, 0x7f, 0xff, 0xfe, 0x7f, 0xff, 0xfe, 0x3f, 0xff, 0xfc,
    0x00, 0x00, 0x00, 0x0e, 0x00, 0x70, 0x0e, 0x00, 0x70, 0x1f, 0x00, 0xf8,
    0x1f, 0x00, 0xf8, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
};

static const uint8_t s_ico_fan_map[] = {
    0x00, 0x00, 0x00, 0x00, 0xff, 0x00, 0x03, 0xc3, 0xc0, 0x0e, 0x00, 0xf0,
    0x1f, 0xc0, 0xf8, 0x1f, 0xf0, 0x78, 0x3f, 0xf0, 0x7c, 0x38, 0x78, 0x74,
    0x60, 0x18, 0x76, 0x60, 0x18, 0xf6, 0x40, 0x3c, 0xe2, 0x41, 0xff, 0xe2,
    0x47, 0xff, 0x82, 0x47, 0x3c, 0x02, 0x6f, 0x18, 0x06, 0x6e, 0x18, 0x06,
    0x2e, 0x1e, 0x1c, 0x3e, 0x0f, 0xfc, 0x1e, 0x0f, 0xf8, 0x1f, 0x03, 0xf8,
    0x0f, 0x00, 0x70, 0x03, 0xc3, 0xc0, 0x00, 0xff, 0x00, 0x00, 0x00, 0x00,
};

static const lv_img_dsc_t s_ico_nozzle_dsc = {
    .header = { .cf = LV_IMG_CF_ALPHA_1BIT, .w = 24, .h = 24 },
    .data_size = sizeof(s_ico_nozzle_map),
    .data = s_ico_nozzle_map,
};

static const lv_img_dsc_t s_ico_bed_dsc = {
    .header = { .cf = LV_IMG_CF_ALPHA_1BIT, .w = 24, .h = 24 },
    .data_size = sizeof(s_ico_bed_map),
    .data = s_ico_bed_map,
};

static const lv_img_dsc_t s_ico_fan_dsc = {
    .header = { .cf = LV_IMG_CF_ALPHA_1BIT, .w = 24, .h = 24 },
    .data_size = sizeof(s_ico_fan_map),
    .data = s_ico_fan_map,
};

static lv_obj_t *create_icon(lv_obj_t *parent, const lv_img_dsc_t *dsc, lv_color_t col)
{
    lv_obj_t *img = lv_img_create(parent);
    lv_img_set_src(img, dsc);
    lv_obj_set_style_img_recolor(img, col, 0);
    lv_obj_set_style_img_recolor_opa(img, LV_OPA_COVER, 0);
    return img;
}

static void build_control_page(lv_obj_t *p)
{
    /* Left Top: Toolhead Subgroup (344 x 312) */
    lv_obj_t *c_th = create_card(p, "Toolhead", 344, 312);
    lv_obj_align(c_th, LV_ALIGN_TOP_LEFT, 0, 0);

    /* Step selector */
    const char *st_lbls[3] = { "1 mm", "10 mm", "50 mm" };
    for (int i = 0; i < 3; i++) {
        s_step_btns[i] = create_btn(c_th, st_lbls[i], 98, 32,
                                    (i == 1) ? COL_ACCENT : COL_SURFACE_ALT,
                                    (i == 1) ? COL_BG : COL_TEXT,
                                    on_step_click, (void *)(intptr_t)i);
        lv_obj_align(s_step_btns[i], LV_ALIGN_TOP_LEFT, i * 108, 24);
    }

    /* XY Pad */
    lv_obj_t *b_yp = create_btn(c_th, "Y+", 68, 56, COL_SURFACE_ALT, COL_TEXT, on_jog_click, (void *)1);
    lv_obj_align(b_yp, LV_ALIGN_TOP_LEFT, 76, 70);
    lv_obj_t *b_xm = create_btn(c_th, "X-", 68, 56, COL_SURFACE_ALT, COL_TEXT, on_jog_click, (void *)3);
    lv_obj_align(b_xm, LV_ALIGN_TOP_LEFT, 0, 134);
    lv_obj_t *b_hm = create_btn(c_th, LV_SYMBOL_HOME, 68, 56, COL_ACCENT, COL_BG, on_jog_click, (void *)7);
    lv_obj_align(b_hm, LV_ALIGN_TOP_LEFT, 76, 134);
    lv_obj_t *b_xp = create_btn(c_th, "X+", 68, 56, COL_SURFACE_ALT, COL_TEXT, on_jog_click, (void *)4);
    lv_obj_align(b_xp, LV_ALIGN_TOP_LEFT, 152, 134);
    lv_obj_t *b_ym = create_btn(c_th, "Y-", 68, 56, COL_SURFACE_ALT, COL_TEXT, on_jog_click, (void *)2);
    lv_obj_align(b_ym, LV_ALIGN_TOP_LEFT, 76, 198);

    /* Z Column */
    lv_obj_t *b_zp = create_btn(c_th, "Z+", 74, 84, COL_SURFACE_ALT, COL_TEXT, on_jog_click, (void *)5);
    lv_obj_align(b_zp, LV_ALIGN_TOP_RIGHT, 0, 70);
    lv_obj_t *b_zm = create_btn(c_th, "Z-", 74, 84, COL_SURFACE_ALT, COL_TEXT, on_jog_click, (void *)6);
    lv_obj_align(b_zm, LV_ALIGN_TOP_RIGHT, 0, 170);

    /* Left Bottom: Extruder Subgroup (344 x 92) */
    lv_obj_t *c_ex = create_card(p, "Extruder", 344, 92);
    lv_obj_align(c_ex, LV_ALIGN_BOTTOM_LEFT, 0, 0);

    lv_obj_t *b_ret = create_btn(c_ex, "Retract -10", 154, 42, COL_SURFACE_ALT, COL_TEXT, on_jog_click, (void *)9);
    lv_obj_align(b_ret, LV_ALIGN_BOTTOM_LEFT, 0, 0);
    lv_obj_t *b_ext = create_btn(c_ex, "Extrude +10", 154, 42, COL_BLUE, COL_BG, on_jog_click, (void *)8);
    lv_obj_align(b_ext, LV_ALIGN_BOTTOM_RIGHT, 0, 0);

    /* Right Top: Heaters Group (330 x 170) */
    lv_obj_t *c_ht = create_card(p, "Heaters", 330, 170);
    lv_obj_align(c_ht, LV_ALIGN_TOP_RIGHT, 0, 0);

    /* Nozzle row */
    lv_obj_t *ico_noz = create_icon(c_ht, &s_ico_nozzle_dsc, COL_AMBER);
    lv_obj_align(ico_noz, LV_ALIGN_TOP_LEFT, 0, 41);

    s_lbl_ctrl_nozzle = lv_label_create(c_ht);
    lv_label_set_text(s_lbl_ctrl_nozzle, "Nozzle\n--/-- C");
    lv_obj_set_style_text_font(s_lbl_ctrl_nozzle, &lv_font_montserrat_14, 0);
    lv_obj_set_style_text_color(s_lbl_ctrl_nozzle, COL_AMBER, 0);
    lv_obj_set_style_text_line_space(s_lbl_ctrl_nozzle, 3, 0);
    lv_obj_align(s_lbl_ctrl_nozzle, LV_ALIGN_TOP_LEFT, 28, 34);

    lv_obj_t *bn1 = create_btn(c_ht, "-10", 46, 42, COL_SURFACE_ALT, COL_TEXT, on_temp_nudge, (void *)(150 - 10));
    lv_obj_align(bn1, LV_ALIGN_TOP_LEFT, 108, 32);
    lv_obj_t *bn2 = create_btn(c_ht, "+10", 46, 42, COL_SURFACE_ALT, COL_TEXT, on_temp_nudge, (void *)(150 + 10));
    lv_obj_align(bn2, LV_ALIGN_TOP_LEFT, 158, 32);
    lv_obj_t *bn3 = create_btn(c_ht, "+50", 46, 42, COL_SURFACE_ALT, COL_TEXT, on_temp_nudge, (void *)(150 + 50));
    lv_obj_align(bn3, LV_ALIGN_TOP_LEFT, 208, 32);
    lv_obj_t *bn4 = create_btn(c_ht, "Off", 48, 42, COL_RED, COL_TEXT, on_temp_nudge, (void *)1000);
    lv_obj_align(bn4, LV_ALIGN_TOP_RIGHT, 0, 32);

    /* Heatbed row */
    lv_obj_t *ico_bed = create_icon(c_ht, &s_ico_bed_dsc, COL_BLUE);
    lv_obj_align(ico_bed, LV_ALIGN_TOP_LEFT, 0, 107);

    s_lbl_ctrl_bed = lv_label_create(c_ht);
    lv_label_set_text(s_lbl_ctrl_bed, "Heatbed\n--/-- C");
    lv_obj_set_style_text_font(s_lbl_ctrl_bed, &lv_font_montserrat_14, 0);
    lv_obj_set_style_text_color(s_lbl_ctrl_bed, COL_BLUE, 0);
    lv_obj_set_style_text_line_space(s_lbl_ctrl_bed, 3, 0);
    lv_obj_align(s_lbl_ctrl_bed, LV_ALIGN_TOP_LEFT, 28, 100);

    lv_obj_t *bb1 = create_btn(c_ht, "-10", 46, 42, COL_SURFACE_ALT, COL_TEXT, on_temp_nudge, (void *)(250 - 10));
    lv_obj_align(bb1, LV_ALIGN_TOP_LEFT, 108, 98);
    lv_obj_t *bb2 = create_btn(c_ht, "+10", 46, 42, COL_SURFACE_ALT, COL_TEXT, on_temp_nudge, (void *)(250 + 10));
    lv_obj_align(bb2, LV_ALIGN_TOP_LEFT, 158, 98);
    lv_obj_t *bb3 = create_btn(c_ht, "+20", 46, 42, COL_SURFACE_ALT, COL_TEXT, on_temp_nudge, (void *)(250 + 20));
    lv_obj_align(bb3, LV_ALIGN_TOP_LEFT, 208, 98);
    lv_obj_t *bb4 = create_btn(c_ht, "Off", 48, 42, COL_RED, COL_TEXT, on_temp_nudge, (void *)2000);
    lv_obj_align(bb4, LV_ALIGN_TOP_RIGHT, 0, 98);

    /* Right Bottom: Separate Fans Group (330 x 230) */
    lv_obj_t *c_fn = create_card(p, "Fans", 330, 230);
    lv_obj_align(c_fn, LV_ALIGN_BOTTOM_RIGHT, 0, 0);

    const char *fnames[3] = { "Part Fan (P1)", "Aux Fan (P2)", "Chamber Fan (P3)" };
    lv_obj_t **sliders[3] = { &s_sl_fan_part, &s_sl_fan_aux, &s_sl_fan_ch };
    lv_obj_t **flbls[3]   = { &s_lbl_fan_part, &s_lbl_fan_aux, &s_lbl_fan_ch };
    for (int i = 0; i < 3; i++) {
        lv_coord_t y = 30 + i * 64;
        lv_obj_t *fl = lv_label_create(c_fn);
        lv_label_set_text(fl, fnames[i]);
        lv_obj_set_style_text_color(fl, COL_TEXT, 0);
        lv_obj_align(fl, LV_ALIGN_TOP_LEFT, 0, y);

        *flbls[i] = lv_label_create(c_fn);
        lv_label_set_text(*flbls[i], "0%");
        lv_obj_set_style_text_color(*flbls[i], COL_BLUE, 0);
        lv_obj_align(*flbls[i], LV_ALIGN_TOP_RIGHT, 0, y);

        lv_obj_t *ico_fan = create_icon(c_fn, &s_ico_fan_dsc, COL_BLUE);
        lv_obj_align(ico_fan, LV_ALIGN_TOP_LEFT, 0, y + 23);

        *sliders[i] = lv_slider_create(c_fn);
        lv_slider_set_range(*sliders[i], 0, 100);
        lv_obj_set_size(*sliders[i], 262, 14);
        lv_obj_align(*sliders[i], LV_ALIGN_TOP_RIGHT, -4, y + 28);
        lv_obj_add_event_cb(*sliders[i], on_fan_slider_event, LV_EVENT_ALL, (void *)(intptr_t)(i + 1));
    }
}

static void build_ams_page(lv_obj_t *p)
{
    lv_obj_t *hdr_card = create_card(p, NULL, 684, 54);
    lv_obj_align(hdr_card, LV_ALIGN_TOP_MID, 0, 0);

    s_lbl_ams_hdr = lv_label_create(hdr_card);
    lv_label_set_text(s_lbl_ams_hdr, "AMS 1");
    lv_obj_set_style_text_font(s_lbl_ams_hdr, &lv_font_montserrat_16, 0);
    lv_obj_set_style_text_color(s_lbl_ams_hdr, COL_TEXT, 0);
    lv_obj_align(s_lbl_ams_hdr, LV_ALIGN_LEFT_MID, 4, 0);

    lv_obj_t *b_un = create_btn(hdr_card, "Unload Filament", 150, 34, COL_RED, COL_TEXT, on_ams_unload_click, NULL);
    lv_obj_align(b_un, LV_ALIGN_RIGHT_MID, 0, 0);

    /* 4 AMS Tray Cards */
    for (int i = 0; i < 4; i++) {
        char ttitle[12];
        snprintf(ttitle, sizeof(ttitle), "Slot A%d", i + 1);
        s_ams_cards[i] = create_card(p, ttitle, 163, 276);
        lv_obj_align(s_ams_cards[i], LV_ALIGN_TOP_LEFT, i * 173, 66);
        lv_obj_add_flag(s_ams_cards[i], LV_OBJ_FLAG_CLICKABLE);
        lv_obj_add_event_cb(s_ams_cards[i], on_ams_slot_card_click, LV_EVENT_CLICKED, (void *)(intptr_t)i);

        s_ams_swatch[i] = lv_obj_create(s_ams_cards[i]);
        lv_obj_set_size(s_ams_swatch[i], 96, 96);
        lv_obj_set_style_radius(s_ams_swatch[i], LV_RADIUS_CIRCLE, 0);
        lv_obj_set_style_bg_color(s_ams_swatch[i], COL_SURFACE_ALT, 0);
        lv_obj_set_style_border_color(s_ams_swatch[i], COL_BORDER, 0);
        lv_obj_set_style_border_width(s_ams_swatch[i], 3, 0);
        lv_obj_clear_flag(s_ams_swatch[i], LV_OBJ_FLAG_CLICKABLE);
        lv_obj_align(s_ams_swatch[i], LV_ALIGN_TOP_MID, 0, 30);

        s_ams_mat[i] = lv_label_create(s_ams_cards[i]);
        lv_label_set_text(s_ams_mat[i], "Empty");
        lv_obj_set_style_text_font(s_ams_mat[i], &lv_font_montserrat_16, 0);
        lv_obj_set_style_text_color(s_ams_mat[i], COL_TEXT, 0);
        lv_obj_align(s_ams_mat[i], LV_ALIGN_TOP_MID, 0, 140);

        s_ams_rem[i] = lv_label_create(s_ams_cards[i]);
        lv_label_set_text(s_ams_rem[i], "--");
        lv_obj_set_style_text_color(s_ams_rem[i], COL_MUTED, 0);
        lv_obj_align(s_ams_rem[i], LV_ALIGN_TOP_MID, 0, 168);

        lv_obj_t *bl = create_btn(s_ams_cards[i], "Load", 136, 38, COL_ACCENT, COL_BG,
                                  on_ams_load_click, (void *)(intptr_t)i);
        lv_obj_align(bl, LV_ALIGN_BOTTOM_MID, 0, 0);
    }

    /* External spool bar with Load / Unload controls (tap bar to edit type/color) */
    lv_obj_t *c_ext = create_card(p, NULL, 684, 58);
    lv_obj_align(c_ext, LV_ALIGN_BOTTOM_MID, 0, 0);
    lv_obj_add_flag(c_ext, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_event_cb(c_ext, on_ams_slot_card_click, LV_EVENT_CLICKED, (void *)(intptr_t)254);

    s_lbl_ext_spool = lv_label_create(c_ext);
    lv_label_set_text(s_lbl_ext_spool, "External Spool: Not configured");
    lv_obj_set_style_text_font(s_lbl_ext_spool, &lv_font_montserrat_16, 0);
    lv_obj_set_style_text_color(s_lbl_ext_spool, COL_TEXT, 0);
    lv_obj_set_width(s_lbl_ext_spool, 430);
    lv_label_set_long_mode(s_lbl_ext_spool, LV_LABEL_LONG_DOT);
    lv_obj_align(s_lbl_ext_spool, LV_ALIGN_LEFT_MID, 4, 0);

    lv_obj_t *b_ext_ld = create_btn(c_ext, "Load Ext", 98, 36, COL_ACCENT, COL_BG,
                                    on_ams_load_click, (void *)(intptr_t)254);
    lv_obj_align(b_ext_ld, LV_ALIGN_RIGHT_MID, -110, 0);

    lv_obj_t *b_ext_un = create_btn(c_ext, "Unload Ext", 102, 36, COL_RED, COL_TEXT,
                                    on_ams_unload_click, NULL);
    lv_obj_align(b_ext_un, LV_ALIGN_RIGHT_MID, 0, 0);
}

static void build_buddy_page(lv_obj_t *p)
{
    /* Top Header with Refresh & Cog Button on Top Right */
    lv_obj_t *hdr = create_card(p, NULL, 684, 50);
    lv_obj_align(hdr, LV_ALIGN_TOP_MID, 0, 0);

    s_lbl_buddy_hdr = lv_label_create(hdr);
    lv_label_set_text(s_lbl_buddy_hdr, "Bambuddy  [Not Configured]");
    lv_obj_set_style_text_font(s_lbl_buddy_hdr, &lv_font_montserrat_16, 0);
    lv_obj_set_style_text_color(s_lbl_buddy_hdr, COL_AMBER, 0);
    lv_obj_set_width(s_lbl_buddy_hdr, 540);
    lv_label_set_long_mode(s_lbl_buddy_hdr, LV_LABEL_LONG_DOT);
    lv_obj_align(s_lbl_buddy_hdr, LV_ALIGN_LEFT_MID, 4, 0);

    lv_obj_t *b_ref = create_btn(hdr, LV_SYMBOL_REFRESH, 40, 34, COL_SURFACE_ALT, COL_TEXT,
                                 on_buddy_refresh_click, NULL);
    lv_obj_align(b_ref, LV_ALIGN_RIGHT_MID, -48, 0);

    lv_obj_t *b_cog = create_btn(hdr, LV_SYMBOL_SETTINGS, 40, 34, COL_ACCENT, COL_BG,
                                 on_buddy_cog_click, NULL);
    lv_obj_align(b_cog, LV_ALIGN_RIGHT_MID, 0, 0);

    /* 2x2 Info Cards */
    lv_obj_t *c_st = create_card(p, "Fleet Stats", 336, 172);
    lv_obj_align(c_st, LV_ALIGN_TOP_LEFT, 0, 60);
    s_lbl_buddy_stats = lv_label_create(c_st);
    lv_label_set_text(s_lbl_buddy_stats, "--");
    lv_obj_set_style_text_font(s_lbl_buddy_stats, &lv_font_montserrat_14, 0);
    lv_obj_set_style_text_color(s_lbl_buddy_stats, COL_TEXT, 0);
    lv_obj_set_style_text_line_space(s_lbl_buddy_stats, 6, 0);
    lv_obj_set_width(s_lbl_buddy_stats, 312);
    lv_label_set_long_mode(s_lbl_buddy_stats, LV_LABEL_LONG_WRAP);
    lv_obj_align(s_lbl_buddy_stats, LV_ALIGN_TOP_LEFT, 0, 26);

    lv_obj_t *c_pr = create_card(p, "Bambuddy Printers", 336, 172);
    lv_obj_align(c_pr, LV_ALIGN_TOP_RIGHT, 0, 60);
    s_lbl_buddy_printers = lv_label_create(c_pr);
    lv_label_set_text(s_lbl_buddy_printers, "--");
    lv_obj_set_style_text_font(s_lbl_buddy_printers, &lv_font_montserrat_14, 0);
    lv_obj_set_style_text_color(s_lbl_buddy_printers, COL_TEXT, 0);
    lv_obj_set_style_text_line_space(s_lbl_buddy_printers, 6, 0);
    lv_obj_set_width(s_lbl_buddy_printers, 312);
    lv_label_set_long_mode(s_lbl_buddy_printers, LV_LABEL_LONG_DOT);
    lv_obj_align(s_lbl_buddy_printers, LV_ALIGN_TOP_LEFT, 0, 26);

    lv_obj_t *c_qu = create_card(p, "Print Queue", 336, 172);
    lv_obj_align(c_qu, LV_ALIGN_BOTTOM_LEFT, 0, 0);
    s_lbl_buddy_queue = lv_label_create(c_qu);
    lv_label_set_text(s_lbl_buddy_queue, "--");
    lv_obj_set_style_text_font(s_lbl_buddy_queue, &lv_font_montserrat_14, 0);
    lv_obj_set_style_text_color(s_lbl_buddy_queue, COL_TEXT, 0);
    lv_obj_set_style_text_line_space(s_lbl_buddy_queue, 6, 0);
    lv_obj_set_width(s_lbl_buddy_queue, 312);
    lv_label_set_long_mode(s_lbl_buddy_queue, LV_LABEL_LONG_DOT);
    lv_obj_align(s_lbl_buddy_queue, LV_ALIGN_TOP_LEFT, 0, 26);

    lv_obj_t *c_ar = create_card(p, "Recent Archives", 336, 172);
    lv_obj_align(c_ar, LV_ALIGN_BOTTOM_RIGHT, 0, 0);
    s_lbl_buddy_archives = lv_label_create(c_ar);
    lv_label_set_text(s_lbl_buddy_archives, "--");
    lv_obj_set_style_text_font(s_lbl_buddy_archives, &lv_font_montserrat_14, 0);
    lv_obj_set_style_text_color(s_lbl_buddy_archives, COL_TEXT, 0);
    lv_obj_set_style_text_line_space(s_lbl_buddy_archives, 6, 0);
    lv_obj_set_width(s_lbl_buddy_archives, 312);
    lv_label_set_long_mode(s_lbl_buddy_archives, LV_LABEL_LONG_DOT);
    lv_obj_align(s_lbl_buddy_archives, LV_ALIGN_TOP_LEFT, 0, 26);
}

static void build_printers_page(lv_obj_t *p)
{
    lv_obj_t *c_sav = create_card(p, "Saved Printers (Tap to Select)", 336, 360);
    lv_obj_align(c_sav, LV_ALIGN_TOP_LEFT, 0, 0);

    s_saved_list = lv_obj_create(c_sav);
    lv_obj_set_size(s_saved_list, 314, 312);
    lv_obj_align(s_saved_list, LV_ALIGN_BOTTOM_MID, 0, 0);
    lv_obj_set_style_bg_opa(s_saved_list, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(s_saved_list, 0, 0);
    lv_obj_set_style_pad_all(s_saved_list, 0, 0);
    lv_obj_set_flex_flow(s_saved_list, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_style_pad_row(s_saved_list, 8, 0);

    lv_obj_t *c_disc = create_card(p, "LAN Auto-Discovery (SSDP)", 336, 360);
    lv_obj_align(c_disc, LV_ALIGN_TOP_RIGHT, 0, 0);

    s_disc_list = lv_list_create(c_disc);
    lv_obj_set_size(s_disc_list, 314, 312);
    lv_obj_align(s_disc_list, LV_ALIGN_BOTTOM_MID, 0, 0);
    lv_obj_set_style_bg_color(s_disc_list, COL_BG, 0);
    lv_obj_set_style_border_color(s_disc_list, COL_BORDER, 0);

    lv_obj_t *c_hint = create_card(p, NULL, 684, 44);
    lv_obj_align(c_hint, LV_ALIGN_BOTTOM_MID, 0, 0);
    s_lbl_web_hint = lv_label_create(c_hint);
    lv_label_set_text(s_lbl_web_hint, "Connect Wi-Fi in Settings for LAN & Web setup");
    lv_obj_set_style_text_color(s_lbl_web_hint, COL_BLUE, 0);
    lv_obj_align(s_lbl_web_hint, LV_ALIGN_LEFT_MID, 4, 0);

    refresh_saved_printers_list();
}

static void build_branch_page(lv_obj_t *p)
{
    /* Header Bar (684 x 50) */
    lv_obj_t *hdr = create_card(p, NULL, 684, 50);
    lv_obj_align(hdr, LV_ALIGN_TOP_MID, 0, 0);

    s_lbl_branch_hdr = lv_label_create(hdr);
    lv_label_set_text(s_lbl_branch_hdr, "Branch Plus  [Not Configured]");
    lv_obj_set_style_text_font(s_lbl_branch_hdr, &lv_font_montserrat_14, 0);
    lv_obj_set_style_text_color(s_lbl_branch_hdr, COL_AMBER, 0);
    lv_obj_set_width(s_lbl_branch_hdr, 500);
    lv_label_set_long_mode(s_lbl_branch_hdr, LV_LABEL_LONG_DOT);
    lv_obj_align(s_lbl_branch_hdr, LV_ALIGN_LEFT_MID, 2, 0);

    lv_obj_t *b_ref = create_btn(hdr, LV_SYMBOL_REFRESH, 40, 32, COL_SURFACE_ALT, COL_TEXT, on_branch_refresh_click, NULL);
    lv_obj_align(b_ref, LV_ALIGN_RIGHT_MID, -48, 0);

    lv_obj_t *b_cog = create_btn(hdr, LV_SYMBOL_SETTINGS, 40, 32, COL_ACCENT, COL_BG, open_branch_cfg_modal, NULL);
    lv_obj_align(b_cog, LV_ALIGN_RIGHT_MID, 0, 0);

    /* 5V USB Type-C Outputs Card (684 x 174) */
    lv_obj_t *c_usb = create_card(p, "5V USB Type-C Outputs", 684, 174);
    lv_obj_align(c_usb, LV_ALIGN_TOP_MID, 0, 58);

    lv_obj_t *u_on = create_btn(c_usb, "All ON", 72, 24, COL_ACCENT, COL_BG, on_branch_all_click, (void *)1);
    lv_obj_align(u_on, LV_ALIGN_TOP_RIGHT, -78, -2);
    lv_obj_t *u_off = create_btn(c_usb, "All OFF", 72, 24, COL_SURFACE_ALT, COL_TEXT, on_branch_all_click, (void *)0);
    lv_obj_align(u_off, LV_ALIGN_TOP_RIGHT, 0, -2);

    const char *usb_specs[5] = { "5V / 1.5A", "5V / 1.5A", "5V / 1.5A", "5V / 1.5A", "5V / 5.0A" };
    for (int i = 0; i < BRANCH_PORT_COUNT; i++) {
        lv_obj_t *btn = lv_btn_create(c_usb);
        lv_obj_set_size(btn, 126, 114);
        lv_obj_set_style_bg_color(btn, COL_SURFACE_ALT, 0);
        lv_obj_set_style_border_color(btn, COL_BORDER, 0);
        lv_obj_set_style_border_width(btn, 1, 0);
        lv_obj_set_style_radius(btn, 10, 0);
        lv_obj_set_style_shadow_width(btn, 0, 0);
        lv_obj_set_style_pad_all(btn, 6, 0);
        lv_obj_align(btn, LV_ALIGN_BOTTOM_LEFT, i * 133, 0);
        lv_obj_add_event_cb(btn, on_branch_port_click, LV_EVENT_CLICKED, (void *)(intptr_t)i);
        s_br_usb_btn[i] = btn;

        char nm[16];
        snprintf(nm, sizeof(nm), "5V-OUT %d", i + 1);
        lv_obj_t *ln = lv_label_create(btn);
        lv_label_set_text(ln, nm);
        lv_obj_set_style_text_font(ln, &lv_font_montserrat_16, 0);
        lv_obj_set_style_text_color(ln, COL_TEXT, 0);
        lv_obj_align(ln, LV_ALIGN_TOP_MID, 0, 4);

        lv_obj_t *ls = lv_label_create(btn);
        lv_label_set_text(ls, usb_specs[i]);
        lv_obj_set_style_text_font(ls, &lv_font_montserrat_14, 0);
        lv_obj_set_style_text_color(ls, COL_MUTED, 0);
        lv_obj_align(ls, LV_ALIGN_TOP_MID, 0, 26);

        s_br_usb_st[i] = lv_label_create(btn);
        lv_label_set_text(s_br_usb_st[i], "OFF");
        lv_obj_set_style_text_font(s_br_usb_st[i], &lv_font_montserrat_20, 0);
        lv_obj_set_style_text_color(s_br_usb_st[i], COL_MUTED, 0);
        lv_obj_align(s_br_usb_st[i], LV_ALIGN_CENTER, 0, 12);

        s_br_usb_warn[i] = lv_label_create(btn);
        lv_label_set_text(s_br_usb_warn[i], LV_SYMBOL_WARNING " FAULT");
        lv_obj_set_style_text_font(s_br_usb_warn[i], &lv_font_montserrat_14, 0);
        lv_obj_set_style_text_color(s_br_usb_warn[i], COL_RED, 0);
        lv_obj_align(s_br_usb_warn[i], LV_ALIGN_BOTTOM_MID, 0, -2);
        lv_obj_add_flag(s_br_usb_warn[i], LV_OBJ_FLAG_HIDDEN);
    }

    /* 24V MX3.0 Outputs Card (684 x 174) */
    lv_obj_t *c_mx = create_card(p, "24V MX3.0 Outputs", 684, 174);
    lv_obj_align(c_mx, LV_ALIGN_BOTTOM_MID, 0, 0);

    lv_obj_t *m_on = create_btn(c_mx, "All ON", 72, 24, COL_BLUE, COL_BG, on_branch_all_click, (void *)3);
    lv_obj_align(m_on, LV_ALIGN_TOP_RIGHT, -78, -2);
    lv_obj_t *m_off = create_btn(c_mx, "All OFF", 72, 24, COL_SURFACE_ALT, COL_TEXT, on_branch_all_click, (void *)2);
    lv_obj_align(m_off, LV_ALIGN_TOP_RIGHT, 0, -2);

    for (int i = 0; i < BRANCH_PORT_COUNT; i++) {
        lv_obj_t *btn = lv_btn_create(c_mx);
        lv_obj_set_size(btn, 126, 114);
        lv_obj_set_style_bg_color(btn, COL_SURFACE_ALT, 0);
        lv_obj_set_style_border_color(btn, COL_BORDER, 0);
        lv_obj_set_style_border_width(btn, 1, 0);
        lv_obj_set_style_radius(btn, 10, 0);
        lv_obj_set_style_shadow_width(btn, 0, 0);
        lv_obj_set_style_pad_all(btn, 6, 0);
        lv_obj_align(btn, LV_ALIGN_BOTTOM_LEFT, i * 133, 0);
        lv_obj_add_event_cb(btn, on_branch_port_click, LV_EVENT_CLICKED, (void *)(intptr_t)(5 + i));
        s_br_mx_btn[i] = btn;

        char nm[16];
        snprintf(nm, sizeof(nm), "24V-OUT %d", i + 1);
        lv_obj_t *ln = lv_label_create(btn);
        lv_label_set_text(ln, nm);
        lv_obj_set_style_text_font(ln, &lv_font_montserrat_16, 0);
        lv_obj_set_style_text_color(ln, COL_TEXT, 0);
        lv_obj_align(ln, LV_ALIGN_TOP_MID, 0, 4);

        lv_obj_t *ls = lv_label_create(btn);
        lv_label_set_text(ls, "24V / 2.0A");
        lv_obj_set_style_text_font(ls, &lv_font_montserrat_14, 0);
        lv_obj_set_style_text_color(ls, COL_MUTED, 0);
        lv_obj_align(ls, LV_ALIGN_TOP_MID, 0, 26);

        s_br_mx_st[i] = lv_label_create(btn);
        lv_label_set_text(s_br_mx_st[i], "OFF");
        lv_obj_set_style_text_font(s_br_mx_st[i], &lv_font_montserrat_20, 0);
        lv_obj_set_style_text_color(s_br_mx_st[i], COL_MUTED, 0);
        lv_obj_align(s_br_mx_st[i], LV_ALIGN_CENTER, 0, 12);

        s_br_mx_warn[i] = lv_label_create(btn);
        lv_label_set_text(s_br_mx_warn[i], LV_SYMBOL_WARNING " FAULT");
        lv_obj_set_style_text_font(s_br_mx_warn[i], &lv_font_montserrat_14, 0);
        lv_obj_set_style_text_color(s_br_mx_warn[i], COL_RED, 0);
        lv_obj_align(s_br_mx_warn[i], LV_ALIGN_BOTTOM_MID, 0, -2);
        lv_obj_add_flag(s_br_mx_warn[i], LV_OBJ_FLAG_HIDDEN);
    }
}

static void build_snaps_page(lv_obj_t *p)
{
    /* Header Bar (684 x 50) */
    lv_obj_t *hdr = create_card(p, NULL, 684, 50);
    lv_obj_align(hdr, LV_ALIGN_TOP_MID, 0, 0);

    s_lbl_snaps_hdr = lv_label_create(hdr);
    lv_label_set_text(s_lbl_snaps_hdr, "Cam Snaps  [Not Configured]");
    lv_obj_set_style_text_font(s_lbl_snaps_hdr, &lv_font_montserrat_14, 0);
    lv_obj_set_style_text_color(s_lbl_snaps_hdr, COL_AMBER, 0);
    lv_obj_set_width(s_lbl_snaps_hdr, 500);
    lv_label_set_long_mode(s_lbl_snaps_hdr, LV_LABEL_LONG_DOT);
    lv_obj_align(s_lbl_snaps_hdr, LV_ALIGN_LEFT_MID, 2, 0);

    lv_obj_t *b_ref = create_btn(hdr, LV_SYMBOL_REFRESH, 40, 32, COL_SURFACE_ALT, COL_TEXT, on_camsnaps_refresh_click, NULL);
    lv_obj_align(b_ref, LV_ALIGN_RIGHT_MID, -48, 0);

    lv_obj_t *b_cog = create_btn(hdr, LV_SYMBOL_SETTINGS, 40, 32, COL_ACCENT, COL_BG, open_cs_cfg_modal, NULL);
    lv_obj_align(b_cog, LV_ALIGN_RIGHT_MID, 0, 0);

    /* Large Snapshot Preview Card (684 x 356) */
    lv_obj_t *c_prev = create_card(p, "LAN Camera Snapshot (tap to enlarge)", 684, 356);
    lv_obj_align(c_prev, LV_ALIGN_BOTTOM_MID, 0, 0);

    lv_obj_t *frame = lv_obj_create(c_prev);
    lv_obj_set_size(frame, 660, 294);
    lv_obj_align(frame, LV_ALIGN_TOP_MID, 0, 20);
    lv_obj_set_style_bg_color(frame, COL_BG, 0);
    lv_obj_set_style_border_color(frame, COL_BORDER, 0);
    lv_obj_set_style_border_width(frame, 1, 0);
    lv_obj_set_style_radius(frame, 8, 0);
    lv_obj_set_style_pad_all(frame, 0, 0);
    lv_obj_clear_flag(frame, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_flag(frame, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_event_cb(frame, open_snap_lightbox, LV_EVENT_CLICKED, NULL);

    s_img_snaps_preview = lv_img_create(frame);
    lv_obj_clear_flag(s_img_snaps_preview, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_center(s_img_snaps_preview);
    lv_obj_add_flag(s_img_snaps_preview, LV_OBJ_FLAG_HIDDEN);

    s_lbl_snaps_meta = lv_label_create(c_prev);
    lv_label_set_text(s_lbl_snaps_meta, "Tap the cog button to enter a LAN snapshot URL.");
    lv_obj_set_style_text_font(s_lbl_snaps_meta, &lv_font_montserrat_14, 0);
    lv_obj_set_style_text_color(s_lbl_snaps_meta, COL_MUTED, 0);
    lv_obj_set_width(s_lbl_snaps_meta, 656);
    lv_label_set_long_mode(s_lbl_snaps_meta, LV_LABEL_LONG_DOT);
    lv_obj_align(s_lbl_snaps_meta, LV_ALIGN_BOTTOM_LEFT, 2, 0);
}

static void build_settings_page(lv_obj_t *p)
{
    /* Left Top: Wi-Fi (dynamically shrinks when connected) */
    s_card_wifi = create_card(p, "Wi-Fi (2.4 GHz)", 336, 204);
    lv_obj_align(s_card_wifi, LV_ALIGN_TOP_LEFT, 0, 0);

    s_lbl_wifi_status = lv_label_create(s_card_wifi);
    lv_label_set_text(s_lbl_wifi_status, "Wi-Fi not connected");
    lv_obj_set_style_text_font(s_lbl_wifi_status, &lv_font_montserrat_14, 0);
    lv_obj_set_style_text_color(s_lbl_wifi_status, COL_TEXT, 0);
    lv_obj_set_width(s_lbl_wifi_status, 224);
    lv_label_set_long_mode(s_lbl_wifi_status, LV_LABEL_LONG_DOT);
    lv_obj_align(s_lbl_wifi_status, LV_ALIGN_TOP_LEFT, 0, 30);

    s_btn_wifi_scan = create_btn(s_card_wifi, "Scan", 76, 34, COL_ACCENT, COL_BG, on_wifi_scan_click, NULL);
    lv_obj_align(s_btn_wifi_scan, LV_ALIGN_TOP_RIGHT, 0, 22);

    s_wifi_list = lv_list_create(s_card_wifi);
    lv_obj_set_size(s_wifi_list, 314, 114);
    lv_obj_align(s_wifi_list, LV_ALIGN_BOTTOM_MID, 0, 0);
    lv_obj_set_style_bg_color(s_wifi_list, COL_BG, 0);
    lv_obj_set_style_border_color(s_wifi_list, COL_BORDER, 0);
    lv_list_add_text(s_wifi_list, "Tap 'Scan' to find 2.4 GHz Wi-Fi networks.");

    /* Left Bottom: Display & Sleep Controls (dynamically expands when Wi-Fi connected) */
    s_card_power = create_card(p, "Display & Sleep", 336, 200);
    lv_obj_align(s_card_power, LV_ALIGN_BOTTOM_LEFT, 0, 0);

    s_lbl_bri_hdr = lv_label_create(s_card_power);
    lv_label_set_text(s_lbl_bri_hdr, "Brightness");
    lv_obj_set_style_text_font(s_lbl_bri_hdr, &lv_font_montserrat_14, 0);
    lv_obj_set_style_text_color(s_lbl_bri_hdr, COL_TEXT, 0);
    lv_obj_align(s_lbl_bri_hdr, LV_ALIGN_TOP_LEFT, 0, 18);

    s_lbl_bri_val = lv_label_create(s_card_power);
    lv_label_set_text(s_lbl_bri_val, "80%");
    lv_obj_set_style_text_font(s_lbl_bri_val, &lv_font_montserrat_14, 0);
    lv_obj_set_style_text_color(s_lbl_bri_val, COL_ACCENT, 0);
    lv_obj_align(s_lbl_bri_val, LV_ALIGN_TOP_RIGHT, 0, 18);

    s_slider_bl = lv_slider_create(s_card_power);
    lv_slider_set_range(s_slider_bl, 10, 100);
    lv_obj_set_size(s_slider_bl, 300, 14);
    lv_obj_align(s_slider_bl, LV_ALIGN_TOP_MID, 0, 38);
    lv_obj_add_event_cb(s_slider_bl, on_bl_slider_event, LV_EVENT_ALL, NULL);

    s_lbl_bl_hdr = lv_label_create(s_card_power);
    lv_label_set_text(s_lbl_bl_hdr, "Backlight Timeout (Dim 5%)");
    lv_obj_set_style_text_font(s_lbl_bl_hdr, &lv_font_montserrat_14, 0);
    lv_obj_set_style_text_color(s_lbl_bl_hdr, COL_TEXT, 0);
    lv_obj_align(s_lbl_bl_hdr, LV_ALIGN_TOP_LEFT, 0, 60);

    const char *bl_lbls[5] = { "1m", "5m", "15m", "30m", "On" };
    for (int i = 0; i < 5; i++) {
        s_bl_tmo_btns[i] = create_btn(s_card_power, bl_lbls[i], 58, 30, COL_SURFACE_ALT, COL_TEXT,
                                      on_bl_timeout_click, (void *)(uintptr_t)s_bl_tmo_vals[i]);
        lv_obj_align(s_bl_tmo_btns[i], LV_ALIGN_TOP_LEFT, i * 63, 78);
    }

    s_lbl_sleep_hdr = lv_label_create(s_card_power);
    lv_label_set_text(s_lbl_sleep_hdr, "Idle Sleep (Not Printing)");
    lv_obj_set_style_text_font(s_lbl_sleep_hdr, &lv_font_montserrat_14, 0);
    lv_obj_set_style_text_color(s_lbl_sleep_hdr, COL_TEXT, 0);
    lv_obj_align(s_lbl_sleep_hdr, LV_ALIGN_TOP_LEFT, 0, 114);

    const char *slp_lbls[3] = { "OFF", "5 min", "15 min" };
    for (int i = 0; i < 3; i++) {
        s_sleep_btns[i] = create_btn(s_card_power, slp_lbls[i], 100, 30, COL_SURFACE_ALT, COL_TEXT,
                                     on_sleep_timeout_click, (void *)(uintptr_t)s_sleep_vals[i]);
        lv_obj_align(s_sleep_btns[i], LV_ALIGN_TOP_LEFT, i * 106, 132);
    }

    /* Right Top: System & OTA (336 x 232) */
    lv_obj_t *c_sys = create_card(p, "System & OTA", 336, 232);
    lv_obj_align(c_sys, LV_ALIGN_TOP_RIGHT, 0, 0);

    s_lbl_sys_hw = lv_label_create(c_sys);
    lv_label_set_text(s_lbl_sys_hw, "CPU: ESP32-S3\nSRAM / PSRAM: ...");
    lv_obj_set_style_text_font(s_lbl_sys_hw, &lv_font_montserrat_14, 0);
    lv_obj_set_style_text_color(s_lbl_sys_hw, COL_TEXT, 0);
    lv_obj_set_style_text_line_space(s_lbl_sys_hw, 2, 0);
    lv_obj_align(s_lbl_sys_hw, LV_ALIGN_TOP_LEFT, 0, 22);

    s_lbl_ota_info = lv_label_create(c_sys);
    lv_label_set_text(s_lbl_ota_info, "Checking OTA...");
    lv_obj_set_style_text_font(s_lbl_ota_info, &lv_font_montserrat_14, 0);
    lv_obj_set_style_text_color(s_lbl_ota_info, COL_MUTED, 0);
    lv_obj_set_style_text_line_space(s_lbl_ota_info, 2, 0);
    lv_obj_set_width(s_lbl_ota_info, 310);
    lv_label_set_long_mode(s_lbl_ota_info, LV_LABEL_LONG_WRAP);
    lv_obj_align(s_lbl_ota_info, LV_ALIGN_TOP_LEFT, 0, 78);

    s_btn_switch_slot = create_btn(c_sys, LV_SYMBOL_LOOP "  Boot Other OTA Slot", 310, 32,
                                   COL_BLUE, COL_BG, on_switch_slot_click, NULL);
    lv_obj_align(s_btn_switch_slot, LV_ALIGN_BOTTOM_MID, 0, -36);

    lv_obj_t *b_reb = create_btn(c_sys, LV_SYMBOL_POWER "  Reboot Panda Touch", 310, 32,
                                 COL_RED, COL_TEXT, on_reboot_click, NULL);
    lv_obj_align(b_reb, LV_ALIGN_BOTTOM_MID, 0, 0);

    /* Right Bottom: Extra Group (336 x 172) */
    lv_obj_t *c_ext = create_card(p, "Extra", 336, 172);
    lv_obj_align(c_ext, LV_ALIGN_BOTTOM_RIGHT, 0, 0);

    lv_obj_t *l_bud = lv_label_create(c_ext);
    lv_label_set_text(l_bud, "Buddy (Bambuddy)");
    lv_obj_set_style_text_font(l_bud, &lv_font_montserrat_14, 0);
    lv_obj_set_style_text_color(l_bud, COL_TEXT, 0);
    lv_obj_align(l_bud, LV_ALIGN_TOP_LEFT, 0, 24);

    lv_obj_t *sw_bud = lv_switch_create(c_ext);
    lv_obj_set_size(sw_bud, 46, 24);
    if (bambuddy_client_is_enabled()) {
        lv_obj_add_state(sw_bud, LV_STATE_CHECKED);
    }
    lv_obj_align(sw_bud, LV_ALIGN_TOP_RIGHT, 0, 20);
    lv_obj_add_event_cb(sw_bud, on_buddy_toggle, LV_EVENT_VALUE_CHANGED, NULL);

    lv_obj_t *l_br = lv_label_create(c_ext);
    lv_label_set_text(l_br, "Branch Plus");
    lv_obj_set_style_text_font(l_br, &lv_font_montserrat_14, 0);
    lv_obj_set_style_text_color(l_br, COL_TEXT, 0);
    lv_obj_align(l_br, LV_ALIGN_TOP_LEFT, 0, 56);

    lv_obj_t *sw_br = lv_switch_create(c_ext);
    lv_obj_set_size(sw_br, 46, 24);
    if (branch_client_is_enabled()) {
        lv_obj_add_state(sw_br, LV_STATE_CHECKED);
    }
    lv_obj_align(sw_br, LV_ALIGN_TOP_RIGHT, 0, 52);
    lv_obj_add_event_cb(sw_br, on_branch_toggle, LV_EVENT_VALUE_CHANGED, NULL);

    lv_obj_t *l_br_note = lv_label_create(c_ext);
    lv_label_set_text(l_br_note, "github.com/Rehaell/pandabranchcustom");
    lv_obj_set_style_text_font(l_br_note, &lv_font_montserrat_14, 0);
    lv_obj_set_style_text_color(l_br_note, COL_MUTED, 0);
    lv_obj_set_width(l_br_note, 310);
    lv_label_set_long_mode(l_br_note, LV_LABEL_LONG_DOT);
    lv_obj_align(l_br_note, LV_ALIGN_TOP_LEFT, 0, 82);

    lv_obj_t *l_cs = lv_label_create(c_ext);
    lv_label_set_text(l_cs, "Cam Snaps");
    lv_obj_set_style_text_font(l_cs, &lv_font_montserrat_14, 0);
    lv_obj_set_style_text_color(l_cs, COL_TEXT, 0);
    lv_obj_align(l_cs, LV_ALIGN_BOTTOM_LEFT, 0, -4);

    lv_obj_t *sw_cs = lv_switch_create(c_ext);
    lv_obj_set_size(sw_cs, 46, 24);
    if (cam_snaps_is_enabled()) {
        lv_obj_add_state(sw_cs, LV_STATE_CHECKED);
    }
    lv_obj_align(sw_cs, LV_ALIGN_BOTTOM_RIGHT, 0, 0);
    lv_obj_add_event_cb(sw_cs, on_camsnaps_toggle, LV_EVENT_VALUE_CHANGED, NULL);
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

    /* Top Status Bar (800 x 44) */
    lv_obj_t *bar = lv_obj_create(scr);
    lv_obj_set_size(bar, PANDA_LCD_H_RES, 44);
    lv_obj_align(bar, LV_ALIGN_TOP_MID, 0, 0);
    lv_obj_set_style_bg_color(bar, COL_SURFACE, 0);
    lv_obj_set_style_border_width(bar, 0, 0);
    lv_obj_set_style_radius(bar, 0, 0);
    lv_obj_set_style_pad_hor(bar, 10, 0);
    lv_obj_set_style_pad_ver(bar, 0, 0);
    lv_obj_clear_flag(bar, LV_OBJ_FLAG_SCROLLABLE);

    s_lbl_top_printer = lv_label_create(bar);
    lv_label_set_text(s_lbl_top_printer, PANDA_FW_NAME);
    lv_obj_set_style_text_font(s_lbl_top_printer, &lv_font_montserrat_14, 0);
    lv_obj_set_style_text_color(s_lbl_top_printer, COL_ACCENT, 0);
    lv_obj_set_width(s_lbl_top_printer, 130);
    lv_label_set_long_mode(s_lbl_top_printer, LV_LABEL_LONG_DOT);
    lv_obj_align(s_lbl_top_printer, LV_ALIGN_LEFT_MID, 0, 0);

    s_lbl_top_notif = lv_label_create(bar);
    lv_label_set_text(s_lbl_top_notif, "");
    lv_obj_set_style_text_font(s_lbl_top_notif, &lv_font_montserrat_14, 0);
    lv_obj_set_style_text_color(s_lbl_top_notif, COL_MUTED, 0);
    lv_obj_set_width(s_lbl_top_notif, 180);
    lv_label_set_long_mode(s_lbl_top_notif, LV_LABEL_LONG_SCROLL_CIRCULAR);
    lv_obj_add_flag(s_lbl_top_notif, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_event_cb(s_lbl_top_notif, on_top_notif_click, LV_EVENT_CLICKED, NULL);
    lv_obj_align(s_lbl_top_notif, LV_ALIGN_LEFT_MID, 136, 0);

    s_lbl_top_sys = lv_label_create(bar);
    lv_label_set_text(s_lbl_top_sys, "240M --/--");
    lv_obj_set_style_text_font(s_lbl_top_sys, &lv_font_montserrat_14, 0);
    lv_obj_set_style_text_color(s_lbl_top_sys, COL_MUTED, 0);
    lv_obj_align(s_lbl_top_sys, LV_ALIGN_RIGHT_MID, -278, 0);

    s_lbl_top_wifi = lv_label_create(bar);
    lv_label_set_text(s_lbl_top_wifi, LV_SYMBOL_WIFI " Off");
    lv_obj_set_style_text_font(s_lbl_top_wifi, &lv_font_montserrat_14, 0);
    lv_obj_set_style_text_color(s_lbl_top_wifi, COL_MUTED, 0);
    lv_obj_align(s_lbl_top_wifi, LV_ALIGN_RIGHT_MID, -144, 0);

    s_lbl_top_clock = lv_label_create(bar);
    lv_label_set_text(s_lbl_top_clock, "Syncing time...");
    lv_obj_set_style_text_font(s_lbl_top_clock, &lv_font_montserrat_14, 0);
    lv_obj_set_style_text_color(s_lbl_top_clock, COL_TEXT, 0);
    lv_obj_align(s_lbl_top_clock, LV_ALIGN_RIGHT_MID, 0, 0);

    /* Left Navigation Rail (96 x 436) */
    lv_obj_t *rail = lv_obj_create(scr);
    lv_obj_set_size(rail, 96, PANDA_LCD_V_RES - 44);
    lv_obj_align(rail, LV_ALIGN_BOTTOM_LEFT, 0, 0);
    lv_obj_set_style_bg_color(rail, COL_SURFACE, 0);
    lv_obj_set_style_border_width(rail, 0, 0);
    lv_obj_set_style_radius(rail, 0, 0);
    lv_obj_set_style_pad_all(rail, 6, 0);
    lv_obj_set_flex_flow(rail, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_style_pad_row(rail, 6, 0);
    lv_obj_clear_flag(rail, LV_OBJ_FLAG_SCROLLABLE);

    bool buddy_en  = bambuddy_client_is_enabled();
    bool branch_en = branch_client_is_enabled();
    bool snaps_en  = cam_snaps_is_enabled();
    const char *nav_labels[NUM_PAGES] = {
        LV_SYMBOL_HOME "\nHome",
        LV_SYMBOL_SETTINGS "\nControl",
        LV_SYMBOL_LIST "\nAMS",
        LV_SYMBOL_EYE_OPEN "\nBuddy",
        LV_SYMBOL_CHARGE "\nBranch",
        LV_SYMBOL_IMAGE "\nSnaps",
        LV_SYMBOL_WIFI "\nPrinters",
        LV_SYMBOL_EDIT "\nSettings",
    };
    int vis_nav = 5 + (buddy_en ? 1 : 0) + (branch_en ? 1 : 0) + (snaps_en ? 1 : 0);
    lv_coord_t pad_r = (vis_nav >= 8) ? 4 : 6;
    lv_obj_set_style_pad_row(rail, pad_r, 0);
    lv_coord_t nav_h = (lv_coord_t)((424 - (vis_nav - 1) * pad_r) / vis_nav);
    for (int i = 0; i < NUM_PAGES; i++) {
        if ((i == 3 && !buddy_en) || (i == 4 && !branch_en) || (i == 5 && !snaps_en)) {
            s_nav_btns[i] = NULL;
            continue;
        }
        s_nav_btns[i] = create_btn(rail, nav_labels[i], 84, nav_h, COL_SURFACE, COL_MUTED,
                                   on_nav_click, (void *)(intptr_t)i);
        lv_obj_t *l = lv_obj_get_child(s_nav_btns[i], 0);
        lv_obj_set_style_text_align(l, LV_TEXT_ALIGN_CENTER, 0);
    }

    /* Main Content Container (704 x 436) */
    for (int i = 0; i < NUM_PAGES; i++) {
        if ((i == 3 && !buddy_en) || (i == 4 && !branch_en) || (i == 5 && !snaps_en)) {
            s_pages[i] = NULL;
            continue;
        }
        s_pages[i] = lv_obj_create(scr);
        lv_obj_set_size(s_pages[i], PANDA_LCD_H_RES - 96, PANDA_LCD_V_RES - 44);
        lv_obj_align(s_pages[i], LV_ALIGN_BOTTOM_RIGHT, 0, 0);
        lv_obj_set_style_bg_color(s_pages[i], COL_BG, 0);
        lv_obj_set_style_border_width(s_pages[i], 0, 0);
        lv_obj_set_style_radius(s_pages[i], 0, 0);
        lv_obj_set_style_pad_all(s_pages[i], 10, 0);
        lv_obj_clear_flag(s_pages[i], LV_OBJ_FLAG_SCROLLABLE);
    }

    build_home_page(s_pages[0]);
    build_control_page(s_pages[1]);
    build_ams_page(s_pages[2]);
    if (buddy_en) {
        build_buddy_page(s_pages[3]);
    }
    if (branch_en) {
        build_branch_page(s_pages[4]);
    }
    if (snaps_en) {
        build_snaps_page(s_pages[5]);
    }
    build_printers_page(s_pages[6]);
    build_settings_page(s_pages[7]);

    select_page(0);
    refresh_power_buttons();

    lv_timer_create(ui_refresh_cb, 1000, NULL);

    display_lvgl_unlock();

    xTaskCreatePinnedToCore(sensor_poll_task, "aht30_poll", 3072, NULL, 3, NULL, 0);

    ESP_LOGI(TAG, "Panda Touch UI v%s ready", PANDA_FW_VERSION);
    return ESP_OK;
}
