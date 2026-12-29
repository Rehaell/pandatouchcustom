#include "bambu_mqtt.h"
#include "bambu_thumb.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/time.h>
#include <time.h>
#include "cJSON.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "mqtt_client.h"

static const char *TAG = "bambu_mqtt";

#define BAMBU_RX_MAX_BYTES (48 * 1024)

static esp_mqtt_client_handle_t s_client = NULL;
static SemaphoreHandle_t        s_lock   = NULL;
static bambu_printer_cfg_t      s_cfg    = {0};
static bambu_telemetry_t        s_tel    = {0};
static uint32_t                 s_seq    = 1;

static char  *s_rx_buf = NULL;
static size_t s_rx_cap = 0;

static void lock_tel(void)   { if (s_lock) xSemaphoreTake(s_lock, portMAX_DELAY); }
static void unlock_tel(void) { if (s_lock) xSemaphoreGive(s_lock); }

static int json_to_int(const cJSON *item, int fallback)
{
    if (!item) return fallback;
    if (cJSON_IsNumber(item)) return item->valueint;
    if (cJSON_IsString(item) && item->valuestring) return atoi(item->valuestring);
    return fallback;
}

static int64_t json_to_i64(const cJSON *item, int64_t fallback)
{
    if (!item) return fallback;
    if (cJSON_IsNumber(item)) return (int64_t)item->valuedouble;
    if (cJSON_IsString(item) && item->valuestring) return strtoll(item->valuestring, NULL, 10);
    return fallback;
}

static float json_to_float(const cJSON *item, float fallback)
{
    if (!item) return fallback;
    if (cJSON_IsNumber(item)) return (float)item->valuedouble;
    if (cJSON_IsString(item) && item->valuestring) return strtof(item->valuestring, NULL);
    return fallback;
}

static int bambu_fan_to_pct(const cJSON *item, int fallback)
{
    int v = json_to_int(item, -1);
    if (v < 0) return fallback;
    if (v > 15) v = 15;
    return (v * 100 + 7) / 15;
}

static const char *bambu_stage_to_str(int stg)
{
    switch (stg) {
        case 1:  return "Auto bed leveling";
        case 2:  return "Heatbed preheating";
        case 3:  return "Vibration compensation";
        case 4:  return "Changing filament";
        case 5:  return "M400 pause";
        case 6:  return "Paused: filament runout";
        case 7:  return "Heating hotend";
        case 8:  return "Calibrating extrusion";
        case 9:  return "Scanning bed surface";
        case 10: return "Inspecting first layer";
        case 11: return "Identifying build plate";
        case 13: return "Homing toolhead";
        case 14: return "Cleaning nozzle tip";
        case 15: return "Checking extruder temp";
        case 16: return "Paused by user";
        case 17: return "Front cover fell off!";
        case 22: return "Unloading filament";
        case 24: return "Loading filament";
        case 25: return "Calibrating motor noise";
        default: return NULL;
    }
}

static const char *bambu_hms_detail(uint32_t attr, uint32_t code)
{
    uint16_t mod = (uint16_t)(attr >> 16);
    uint16_t sub = (uint16_t)(code >> 16);
    if (mod == 0x0700 && sub == 0x0002) {
        return "AMS filament feeding or retraction issue. Check spool tangles, PTFE tubes, and the AMS feeder gears.";
    }
    if (mod == 0x0700 && sub == 0x0003) {
        return "AMS slot is empty or filament runout was detected. Load a new spool to resume printing.";
    }
    if (mod == 0x0300 && sub == 0x0002) {
        return "Nozzle or heatbed temperature is abnormal. Check heater and thermistor connections.";
    }
    if (mod == 0x0C00) {
        return "First layer inspection or spaghetti detection triggered. Inspect the print bed before resuming.";
    }
    if (mod == 0x0500) {
        return "Printer system warning reported by firmware. Check printer screen or Bambu Wiki for this HMS code.";
    }
    return "Active printer HMS alert. Refer to the HMS code above on the Bambu Lab Wiki for troubleshooting steps.";
}

static void parse_tray(const cJSON *t, bambu_ams_tray_t *out)
{
    if (!t || !out) return;
    const cJSON *type = cJSON_GetObjectItem(t, "tray_type");
    if (cJSON_IsString(type) && type->valuestring && type->valuestring[0] != '\0') {
        out->present = true;
        strncpy(out->material, type->valuestring, sizeof(out->material) - 1);
        out->material[sizeof(out->material) - 1] = '\0';
    } else {
        out->present = false;
        out->material[0] = '\0';
    }

    const cJSON *col = cJSON_GetObjectItem(t, "tray_color");
    if (cJSON_IsString(col) && col->valuestring && strlen(col->valuestring) >= 6) {
        char rgb_hex[7] = {0};
        memcpy(rgb_hex, col->valuestring, 6);
        out->color_rgb = (uint32_t)strtoul(rgb_hex, NULL, 16);
    } else {
        out->color_rgb = 0x475569;
    }

    out->remain_pct = json_to_int(cJSON_GetObjectItem(t, "remain"), -1);
    out->temp_min   = json_to_int(cJSON_GetObjectItem(t, "nozzle_temp_min"), 190);
    out->temp_max   = json_to_int(cJSON_GetObjectItem(t, "nozzle_temp_max"), 220);
}

static void parse_report_json(const char *json_str)
{
    cJSON *root = cJSON_Parse(json_str);
    if (!root) {
        return;
    }

    const cJSON *print = cJSON_GetObjectItem(root, "print");
    if (!cJSON_IsObject(print)) {
        cJSON_Delete(root);
        return;
    }

    lock_tel();
    s_tel.has_data    = true;
    s_tel.last_msg_ms = esp_timer_get_time() / 1000;

    const cJSON *v;
    /* 1. Current time from printer if reported (timestamp / utc / time) */
    int64_t p_ts = 0;
    if ((v = cJSON_GetObjectItem(print, "timestamp")))      p_ts = json_to_i64(v, 0);
    else if ((v = cJSON_GetObjectItem(print, "utc")))       p_ts = json_to_i64(v, 0);
    else if ((v = cJSON_GetObjectItem(root, "timestamp")))  p_ts = json_to_i64(v, 0);
    if (p_ts >= 1700000000LL) {
        s_tel.printer_epoch = p_ts;
        time_t cur_sys = 0;
        time(&cur_sys);
        /* Sync local ESP32 clock from printer if not yet synced or drifted > 60s */
        if (cur_sys < 1700000000 || llabs((long long)cur_sys - (long long)p_ts) > 60) {
            struct timeval tv = { .tv_sec = (time_t)p_ts, .tv_usec = 0 };
            settimeofday(&tv, NULL);
        }
    }

    if ((v = cJSON_GetObjectItem(print, "gcode_state")) && cJSON_IsString(v)) {
        bool was_printing = (strcmp(s_tel.gcode_state, "RUNNING") == 0 ||
                             strcmp(s_tel.gcode_state, "PAUSE") == 0 ||
                             strcmp(s_tel.gcode_state, "PREPARE") == 0);
        strncpy(s_tel.gcode_state, v->valuestring, sizeof(s_tel.gcode_state) - 1);
        bool now_printing = (strcmp(s_tel.gcode_state, "RUNNING") == 0 ||
                             strcmp(s_tel.gcode_state, "PAUSE") == 0 ||
                             strcmp(s_tel.gcode_state, "PREPARE") == 0);
        if (now_printing && !was_printing) {
            s_tel.start_epoch = 0;
            s_tel.end_epoch   = 0;
        } else if (strcmp(s_tel.gcode_state, "IDLE") == 0) {
            s_tel.start_epoch = 0;
            s_tel.end_epoch   = 0;
        }
    }
    if ((v = cJSON_GetObjectItem(print, "subtask_name")) && cJSON_IsString(v) && v->valuestring[0]) {
        strncpy(s_tel.subtask_name, v->valuestring, sizeof(s_tel.subtask_name) - 1);
    }
    if ((v = cJSON_GetObjectItem(print, "gcode_file")) && cJSON_IsString(v) && v->valuestring[0]) {
        strncpy(s_tel.gcode_file, v->valuestring, sizeof(s_tel.gcode_file) - 1);
        if (s_tel.subtask_name[0] == '\0') {
            strncpy(s_tel.subtask_name, v->valuestring, sizeof(s_tel.subtask_name) - 1);
        }
        /* Extract plate_N from e.g. /data/Metadata/plate_2.gcode */
        const char *pl = strstr(v->valuestring, "plate_");
        if (pl) {
            int pnum = atoi(pl + 6);
            if (pnum >= 1 && pnum <= 99) s_tel.plate_idx = pnum;
        }
    }
    if ((v = cJSON_GetObjectItem(print, "plate_idx"))) {
        int pnum = json_to_int(v, 0);
        if (pnum >= 1 && pnum <= 99) s_tel.plate_idx = pnum;
    }
    if (s_tel.plate_idx <= 0) s_tel.plate_idx = 1;

    if ((v = cJSON_GetObjectItem(print, "mc_percent")))        s_tel.progress_pct  = json_to_int(v, s_tel.progress_pct);
    if ((v = cJSON_GetObjectItem(print, "mc_remaining_time"))) s_tel.remaining_min = json_to_int(v, s_tel.remaining_min);

    /* 2. Start time & End time from printer if available, else derived from remaining_min/progress */
    time_t ref_now = 0;
    time(&ref_now);
    int64_t now_ep = (s_tel.printer_epoch >= 1700000000LL) ? s_tel.printer_epoch
                   : ((ref_now >= 1700000000) ? (int64_t)ref_now : 0);

    int64_t p_start = 0;
    if ((v = cJSON_GetObjectItem(print, "start_time"))) p_start = json_to_i64(v, 0);
    if (p_start >= 1700000000LL) {
        s_tel.start_epoch = p_start;
    } else if ((v = cJSON_GetObjectItem(print, "cost_time")) && now_ep > 0) {
        int64_t cost_s = json_to_i64(v, 0);
        if (cost_s > 0) s_tel.start_epoch = now_ep - cost_s;
    } else if (now_ep > 0 && s_tel.start_epoch == 0 &&
               (strcmp(s_tel.gcode_state, "RUNNING") == 0 ||
                strcmp(s_tel.gcode_state, "PAUSE") == 0 ||
                strcmp(s_tel.gcode_state, "PREPARE") == 0)) {
        if (s_tel.progress_pct > 0 && s_tel.progress_pct < 100 && s_tel.remaining_min > 0) {
            int64_t elapsed_min = ((int64_t)s_tel.remaining_min * s_tel.progress_pct) / (100 - s_tel.progress_pct);
            s_tel.start_epoch = now_ep - elapsed_min * 60;
        } else {
            s_tel.start_epoch = now_ep;
        }
    }

    int64_t p_end = 0;
    if ((v = cJSON_GetObjectItem(print, "end_time")))         p_end = json_to_i64(v, 0);
    else if ((v = cJSON_GetObjectItem(print, "finish_time"))) p_end = json_to_i64(v, 0);
    if (p_end >= 1700000000LL) {
        s_tel.end_epoch = p_end;
    } else if (now_ep > 0 && s_tel.remaining_min > 0) {
        s_tel.end_epoch = now_ep + (int64_t)s_tel.remaining_min * 60;
    } else if (s_tel.remaining_min <= 0) {
        s_tel.end_epoch = 0;
    }
    if ((v = cJSON_GetObjectItem(print, "layer_num")))         s_tel.layer_num     = json_to_int(v, s_tel.layer_num);
    if ((v = cJSON_GetObjectItem(print, "total_layer_num")))   s_tel.total_layers  = json_to_int(v, s_tel.total_layers);
    if ((v = cJSON_GetObjectItem(print, "spd_lvl")))           s_tel.speed_level   = json_to_int(v, s_tel.speed_level);
    if ((v = cJSON_GetObjectItem(print, "wifi_signal")))       s_tel.wifi_rssi     = json_to_int(v, s_tel.wifi_rssi);

    if ((v = cJSON_GetObjectItem(print, "nozzle_temper")))        s_tel.nozzle_temp   = json_to_float(v, s_tel.nozzle_temp);
    if ((v = cJSON_GetObjectItem(print, "nozzle_target_temper"))) s_tel.nozzle_target = json_to_float(v, s_tel.nozzle_target);
    if ((v = cJSON_GetObjectItem(print, "bed_temper")))           s_tel.bed_temp      = json_to_float(v, s_tel.bed_temp);
    if ((v = cJSON_GetObjectItem(print, "bed_target_temper")))    s_tel.bed_target    = json_to_float(v, s_tel.bed_target);
    if ((v = cJSON_GetObjectItem(print, "chamber_temper")))       s_tel.chamber_temp  = json_to_float(v, s_tel.chamber_temp);

    if ((v = cJSON_GetObjectItem(print, "cooling_fan_speed"))) s_tel.part_fan_pct    = bambu_fan_to_pct(v, s_tel.part_fan_pct);
    if ((v = cJSON_GetObjectItem(print, "big_fan1_speed")))    s_tel.aux_fan_pct     = bambu_fan_to_pct(v, s_tel.aux_fan_pct);
    if ((v = cJSON_GetObjectItem(print, "big_fan2_speed")))    s_tel.chamber_fan_pct = bambu_fan_to_pct(v, s_tel.chamber_fan_pct);

    /* Chamber light */
    const cJSON *lights = cJSON_GetObjectItem(print, "lights_report");
    if (cJSON_IsArray(lights)) {
        const cJSON *l = NULL;
        cJSON_ArrayForEach(l, lights) {
            const cJSON *node = cJSON_GetObjectItem(l, "node");
            const cJSON *mode = cJSON_GetObjectItem(l, "mode");
            if (cJSON_IsString(node) && cJSON_IsString(mode) &&
                strcmp(node->valuestring, "chamber_light") == 0) {
                s_tel.chamber_light_on = (strcmp(mode->valuestring, "on") == 0);
            }
        }
    }

    /* AMS units & trays */
    const cJSON *ams = cJSON_GetObjectItem(print, "ams");
    if (cJSON_IsObject(ams)) {
        if ((v = cJSON_GetObjectItem(ams, "tray_now"))) {
            s_tel.active_tray = json_to_int(v, s_tel.active_tray);
        }
        const cJSON *ams_arr = cJSON_GetObjectItem(ams, "ams");
        if (cJSON_IsArray(ams_arr)) {
            int count = 0;
            const cJSON *u = NULL;
            cJSON_ArrayForEach(u, ams_arr) {
                int uid = json_to_int(cJSON_GetObjectItem(u, "id"), count);
                if (uid < 0 || uid >= BAMBU_MAX_AMS_UNITS) continue;
                s_tel.ams[uid].present  = true;
                s_tel.ams[uid].humidity = json_to_int(cJSON_GetObjectItem(u, "humidity"), 0);
                s_tel.ams[uid].temp_c   = json_to_float(cJSON_GetObjectItem(u, "temp"), 0.0f);

                const cJSON *trays = cJSON_GetObjectItem(u, "tray");
                if (cJSON_IsArray(trays)) {
                    const cJSON *t = NULL;
                    cJSON_ArrayForEach(t, trays) {
                        int tid = json_to_int(cJSON_GetObjectItem(t, "id"), -1);
                        if (tid >= 0 && tid < BAMBU_TRAYS_PER_AMS) {
                            parse_tray(t, &s_tel.ams[uid].trays[tid]);
                        }
                    }
                }
                count++;
            }
            if (count > 0) {
                s_tel.ams_count = count;
            }
        }
    }

    /* External spool */
    const cJSON *vt = cJSON_GetObjectItem(print, "vt_tray");
    if (cJSON_IsObject(vt)) {
        parse_tray(vt, &s_tel.vt_tray);
    }

    /* Printer notifications: HMS warnings/errors, print_error, or active stage */
    const cJSON *hms = cJSON_GetObjectItem(print, "hms");
    const cJSON *perr = cJSON_GetObjectItem(print, "print_error");
    const cJSON *stg = cJSON_GetObjectItem(print, "stg_cur");

    if (cJSON_IsArray(hms)) {
        int hcount = cJSON_GetArraySize(hms);
        s_tel.hms_count = hcount;
        if (hcount > 0) {
            const cJSON *first = cJSON_GetArrayItem(hms, 0);
            uint32_t attr = (uint32_t)json_to_int(cJSON_GetObjectItem(first, "attr"), 0);
            uint32_t code = (uint32_t)json_to_int(cJSON_GetObjectItem(first, "code"), 0);
            s_tel.notif_level = 2;
            snprintf(s_tel.notif_code, sizeof(s_tel.notif_code),
                     "HMS_%04X-%04X-%04X-%04X",
                     (unsigned)(attr >> 16), (unsigned)(attr & 0xFFFF),
                     (unsigned)(code >> 16), (unsigned)(code & 0xFFFF));
            snprintf(s_tel.notification, sizeof(s_tel.notification), "%s", s_tel.notif_code);
            snprintf(s_tel.notif_detail, sizeof(s_tel.notif_detail),
                     "%s%s",
                     bambu_hms_detail(attr, code),
                     hcount > 1 ? " (Additional HMS alerts active)" : "");
        } else if (s_tel.notif_level == 2) {
            s_tel.notif_level = 0;
            s_tel.notification[0] = '\0';
            s_tel.notif_code[0] = '\0';
            s_tel.notif_detail[0] = '\0';
        }
    }

    if (perr) {
        uint32_t err_val = (uint32_t)json_to_int(perr, 0);
        s_tel.print_error_code = err_val;
        if (err_val != 0 && s_tel.hms_count == 0) {
            s_tel.notif_level = 2;
            snprintf(s_tel.notif_code, sizeof(s_tel.notif_code), "ERR_0x%08X", (unsigned)err_val);
            snprintf(s_tel.notification, sizeof(s_tel.notification), "Print Error 0x%08X", (unsigned)err_val);
            snprintf(s_tel.notif_detail, sizeof(s_tel.notif_detail),
                     "The printer reported print_error 0x%08X. Inspect the printer and clear the error before resuming.",
                     (unsigned)err_val);
        }
    }

    if (stg && s_tel.notif_level < 2) {
        int stg_val = json_to_int(stg, 0);
        const char *sname = bambu_stage_to_str(stg_val);
        if (sname) {
            s_tel.notif_level = (stg_val == 6 || stg_val == 17) ? 2 : 1;
            snprintf(s_tel.notif_code, sizeof(s_tel.notif_code), "STAGE_%02d", stg_val);
            strncpy(s_tel.notification, sname, sizeof(s_tel.notification) - 1);
            s_tel.notification[sizeof(s_tel.notification) - 1] = '\0';
            snprintf(s_tel.notif_detail, sizeof(s_tel.notif_detail),
                     "Current printer stage: %s (stage code %d).", sname, stg_val);
        } else if (stg_val <= 0 || stg_val == 255) {
            s_tel.notif_level = 0;
            s_tel.notification[0] = '\0';
            s_tel.notif_code[0] = '\0';
            s_tel.notif_detail[0] = '\0';
        }
    }

    char job_sub[64] = {0};
    char job_gc[96]  = {0};
    int  job_plate   = s_tel.plate_idx;
    int  job_layer   = s_tel.layer_num;
    bool is_printing = (strcmp(s_tel.gcode_state, "RUNNING") == 0 ||
                        strcmp(s_tel.gcode_state, "PAUSE") == 0 ||
                        strcmp(s_tel.gcode_state, "PREPARE") == 0);
    strncpy(job_sub, s_tel.subtask_name, sizeof(job_sub) - 1);
    strncpy(job_gc,  s_tel.gcode_file,   sizeof(job_gc) - 1);
    bambu_printer_cfg_t cfg_copy = s_cfg;

    unlock_tel();
    cJSON_Delete(root);

    if (is_printing) {
        bambu_thumb_request(&cfg_copy, job_sub, job_gc, job_plate, job_layer, false);
    }
}

static esp_err_t publish_json(const char *payload)
{
    if (!s_client || s_tel.conn_state != BAMBU_CONN_CONNECTED || s_cfg.serial[0] == '\0') {
        return ESP_ERR_INVALID_STATE;
    }
    char topic[64];
    snprintf(topic, sizeof(topic), "device/%s/request", s_cfg.serial);
    int msg_id = esp_mqtt_client_publish(s_client, topic, payload, 0, 0, 0);
    return (msg_id >= 0) ? ESP_OK : ESP_FAIL;
}

static esp_err_t send_gcode(const char *gcode)
{
    cJSON *root = cJSON_CreateObject();
    cJSON *pr   = cJSON_AddObjectToObject(root, "print");
    char seq_buf[16];
    snprintf(seq_buf, sizeof(seq_buf), "%lu", (unsigned long)(s_seq++));
    cJSON_AddStringToObject(pr, "sequence_id", seq_buf);
    cJSON_AddStringToObject(pr, "command", "gcode_line");
    cJSON_AddStringToObject(pr, "param", gcode);
    cJSON_AddStringToObject(pr, "user_id", "1234567890");

    char *payload = cJSON_PrintUnformatted(root);
    cJSON_Delete(root);
    if (!payload) {
        return ESP_ERR_NO_MEM;
    }
    ESP_LOGI(TAG, "GCODE: %s", payload);
    esp_err_t err = publish_json(payload);
    free(payload);
    return err;
}

static void mqtt_event_handler(void *arg, esp_event_base_t base, int32_t event_id, void *event_data)
{
    (void)arg; (void)base;
    esp_mqtt_event_handle_t ev = (esp_mqtt_event_handle_t)event_data;

    switch ((esp_mqtt_event_id_t)event_id) {
        case MQTT_EVENT_CONNECTED: {
            ESP_LOGI(TAG, "Connected to Bambu printer %s (%s)", s_cfg.name, s_cfg.ip);
            lock_tel();
            s_tel.conn_state = BAMBU_CONN_CONNECTED;
            unlock_tel();

            char topic[64];
            snprintf(topic, sizeof(topic), "device/%s/report", s_cfg.serial);
            esp_mqtt_client_subscribe(s_client, topic, 0);
            bambu_mqtt_pushall();
            break;
        }
        case MQTT_EVENT_DISCONNECTED:
            ESP_LOGW(TAG, "Disconnected from Bambu printer");
            lock_tel();
            s_tel.conn_state = BAMBU_CONN_DISCONNECTED;
            unlock_tel();
            break;

        case MQTT_EVENT_ERROR:
            ESP_LOGE(TAG, "MQTT error (type=%d)", ev->error_handle ? ev->error_handle->error_type : -1);
            lock_tel();
            s_tel.conn_state = BAMBU_CONN_ERROR;
            unlock_tel();
            break;

        case MQTT_EVENT_DATA: {
            if (ev->total_data_len <= 0 || ev->total_data_len >= BAMBU_RX_MAX_BYTES) {
                break;
            }
            if ((size_t)ev->total_data_len + 1 > s_rx_cap) {
                free(s_rx_buf);
                s_rx_cap = (size_t)ev->total_data_len + 1024;
                s_rx_buf = heap_caps_malloc(s_rx_cap, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
                if (!s_rx_buf) {
                    s_rx_cap = 0;
                    break;
                }
            }
            memcpy(s_rx_buf + ev->current_data_offset, ev->data, (size_t)ev->data_len);
            if (ev->current_data_offset + ev->data_len >= ev->total_data_len) {
                s_rx_buf[ev->total_data_len] = '\0';
                parse_report_json(s_rx_buf);
            }
            break;
        }
        default:
            break;
    }
}

esp_err_t bambu_mqtt_init(void)
{
    if (!s_lock) {
        s_lock = xSemaphoreCreateMutex();
    }
    memset(&s_tel, 0, sizeof(s_tel));
    s_tel.active_tray = 255;
    strcpy(s_tel.gcode_state, "OFFLINE");
    return ESP_OK;
}

void bambu_mqtt_disconnect(void)
{
    if (s_client) {
        esp_mqtt_client_stop(s_client);
        esp_mqtt_client_destroy(s_client);
        s_client = NULL;
    }
    bambu_thumb_clear();
    lock_tel();
    memset(&s_tel, 0, sizeof(s_tel));
    s_tel.active_tray = 255;
    strcpy(s_tel.gcode_state, "OFFLINE");
    unlock_tel();
}

esp_err_t bambu_mqtt_connect(const bambu_printer_cfg_t *cfg)
{
    if (!cfg || !cfg->configured) {
        bambu_mqtt_disconnect();
        return ESP_ERR_INVALID_ARG;
    }

    bambu_mqtt_disconnect();
    s_cfg = *cfg;

    char uri[64];
    snprintf(uri, sizeof(uri), "mqtts://%s:8883", cfg->ip);

    esp_mqtt_client_config_t mcfg = {
        .broker = {
            .address.uri = uri,
            .verification.skip_cert_common_name_check = true,
        },
        .credentials = {
            .username = "bblp",
            .authentication.password = cfg->access_code,
        },
        .buffer = {
            .size     = 4096,
            .out_size = 1024,
        },
        .network = {
            .reconnect_timeout_ms = 5000,
            .timeout_ms           = 10000,
        },
    };

    s_client = esp_mqtt_client_init(&mcfg);
    if (!s_client) {
        return ESP_FAIL;
    }

    lock_tel();
    s_tel.conn_state = BAMBU_CONN_CONNECTING;
    strcpy(s_tel.gcode_state, "CONNECTING");
    unlock_tel();

    esp_mqtt_client_register_event(s_client, ESP_EVENT_ANY_ID, mqtt_event_handler, NULL);
    ESP_LOGI(TAG, "Connecting to %s (SN=%s)", uri, cfg->serial);
    return esp_mqtt_client_start(s_client);
}

void bambu_mqtt_get_telemetry(bambu_telemetry_t *out)
{
    if (!out) return;
    lock_tel();
    *out = s_tel;
    unlock_tel();
}

/* ---------------- Control Commands ---------------- */
esp_err_t bambu_mqtt_pushall(void)
{
    char payload[96];
    snprintf(payload, sizeof(payload),
             "{\"pushing\":{\"sequence_id\":\"%lu\",\"command\":\"pushall\"}}",
             (unsigned long)(s_seq++));
    return publish_json(payload);
}

esp_err_t bambu_mqtt_pause(void)
{
    char payload[96];
    snprintf(payload, sizeof(payload),
             "{\"print\":{\"sequence_id\":\"%lu\",\"command\":\"pause\"}}",
             (unsigned long)(s_seq++));
    return publish_json(payload);
}

esp_err_t bambu_mqtt_resume(void)
{
    char payload[96];
    snprintf(payload, sizeof(payload),
             "{\"print\":{\"sequence_id\":\"%lu\",\"command\":\"resume\"}}",
             (unsigned long)(s_seq++));
    return publish_json(payload);
}

esp_err_t bambu_mqtt_stop(void)
{
    char payload[96];
    snprintf(payload, sizeof(payload),
             "{\"print\":{\"sequence_id\":\"%lu\",\"command\":\"stop\"}}",
             (unsigned long)(s_seq++));
    return publish_json(payload);
}

esp_err_t bambu_mqtt_set_speed(int level)
{
    if (level < 1) level = 1;
    if (level > 4) level = 4;
    char payload[128];
    snprintf(payload, sizeof(payload),
             "{\"print\":{\"sequence_id\":\"%lu\",\"command\":\"print_speed\",\"param\":\"%d\"}}",
             (unsigned long)(s_seq++), level);
    return publish_json(payload);
}

esp_err_t bambu_mqtt_set_chamber_light(bool on)
{
    char payload[220];
    snprintf(payload, sizeof(payload),
             "{\"system\":{\"sequence_id\":\"%lu\",\"command\":\"ledctrl\","
             "\"led_node\":\"chamber_light\",\"led_mode\":\"%s\","
             "\"led_on_time\":500,\"led_off_time\":500,\"loop_times\":0,\"interval_time\":0}}",
             (unsigned long)(s_seq++), on ? "on" : "off");
    return publish_json(payload);
}

esp_err_t bambu_mqtt_set_nozzle_temp(int temp_c)
{
    if (temp_c < 0) temp_c = 0;
    if (temp_c > 300) temp_c = 300;
    char gcode[32];
    snprintf(gcode, sizeof(gcode), "M104 S%d\n", temp_c);
    return send_gcode(gcode);
}

esp_err_t bambu_mqtt_set_bed_temp(int temp_c)
{
    if (temp_c < 0) temp_c = 0;
    if (temp_c > 120) temp_c = 120;
    char gcode[32];
    snprintf(gcode, sizeof(gcode), "M140 S%d\n", temp_c);
    return send_gcode(gcode);
}

esp_err_t bambu_mqtt_set_fan(int fan_id, int pct)
{
    if (fan_id < 1 || fan_id > 3) return ESP_ERR_INVALID_ARG;
    if (pct < 0) pct = 0;
    if (pct > 100) pct = 100;
    int pwm = (pct * 255) / 100;
    char gcode[32];
    snprintf(gcode, sizeof(gcode), "M106 P%d S%d\n", fan_id, pwm);
    return send_gcode(gcode);
}

esp_err_t bambu_mqtt_home_all(void)
{
    return send_gcode("G28\n");
}

esp_err_t bambu_mqtt_jog(char axis, float dist_mm)
{
    if (axis != 'X' && axis != 'Y' && axis != 'Z') {
        return ESP_ERR_INVALID_ARG;
    }
    int feed = (axis == 'Z') ? 1500 : 9000;
    char gcode[140];
    /* Bambu Lab relative jog sequence */
    snprintf(gcode, sizeof(gcode),
             "M211 S\nM211 X1 Y1 Z1\nM1002 push_ref_mode\nG91\nG1 %c%.1f F%d\nM1002 pop_ref_mode\nM211 R\n",
             axis, dist_mm, feed);
    return send_gcode(gcode);
}

esp_err_t bambu_mqtt_extrude(float dist_mm)
{
    char gcode[128];
    /* Bambu Lab relative extrude sequence */
    snprintf(gcode, sizeof(gcode),
             "M211 S\nM211 X1 Y1 Z1\nM1002 push_ref_mode\nM83\nG1 E%.1f F150\nM1002 pop_ref_mode\nM211 R\n",
             dist_mm);
    return send_gcode(gcode);
}

esp_err_t bambu_mqtt_ams_load(int tray_id, int temp_c)
{
    if (temp_c < 180) temp_c = 220;
    char payload[180];
    snprintf(payload, sizeof(payload),
             "{\"print\":{\"sequence_id\":\"%lu\",\"command\":\"ams_change_filament\","
             "\"target\":%d,\"curr_temp\":%d,\"tar_temp\":%d}}",
             (unsigned long)(s_seq++), tray_id, temp_c, temp_c);
    return publish_json(payload);
}

esp_err_t bambu_mqtt_ams_unload(void)
{
    char payload[96];
    snprintf(payload, sizeof(payload),
             "{\"print\":{\"sequence_id\":\"%lu\",\"command\":\"unload_filament\"}}",
             (unsigned long)(s_seq++));
    return publish_json(payload);
}

esp_err_t bambu_mqtt_ams_set_filament(int ams_id, int tray_id, const char *tray_type, uint32_t color_rgb)
{
    if (!tray_type || tray_type[0] == '\0') {
        tray_type = "PLA";
    }

    const char *info_idx = "GFL99";
    int tmin = 190, tmax = 230;
    if (strcmp(tray_type, "PETG") == 0)       { info_idx = "GFG99"; tmin = 230; tmax = 260; }
    else if (strcmp(tray_type, "ABS") == 0)   { info_idx = "GFB99"; tmin = 240; tmax = 270; }
    else if (strcmp(tray_type, "ASA") == 0)   { info_idx = "GFB98"; tmin = 240; tmax = 270; }
    else if (strcmp(tray_type, "TPU") == 0)   { info_idx = "GFU99"; tmin = 200; tmax = 240; }
    else if (strcmp(tray_type, "PA-CF") == 0) { info_idx = "GFN98"; tmin = 260; tmax = 300; }
    else if (strcmp(tray_type, "PC") == 0)    { info_idx = "GFC99"; tmin = 260; tmax = 280; }
    else if (strcmp(tray_type, "PVA") == 0)   { info_idx = "GFS99"; tmin = 190; tmax = 220; }

    char payload[280];
    snprintf(payload, sizeof(payload),
             "{\"print\":{\"sequence_id\":\"%lu\",\"command\":\"ams_filament_setting\","
             "\"ams_id\":%d,\"tray_id\":%d,\"tray_info_idx\":\"%s\","
             "\"tray_color\":\"%06lXFF\",\"nozzle_temp_min\":%d,\"nozzle_temp_max\":%d,"
             "\"tray_type\":\"%s\"}}",
             (unsigned long)(s_seq++), ams_id, tray_id, info_idx,
             (unsigned long)(color_rgb & 0xFFFFFF), tmin, tmax, tray_type);
    return publish_json(payload);
}

esp_err_t bambu_mqtt_clear_error(void)
{
    lock_tel();
    uint32_t err_code = s_tel.print_error_code;
    s_tel.notif_level = 0;
    s_tel.hms_count = 0;
    s_tel.print_error_code = 0;
    s_tel.notification[0] = '\0';
    s_tel.notif_code[0] = '\0';
    s_tel.notif_detail[0] = '\0';
    unlock_tel();

    char payload[180];
    snprintf(payload, sizeof(payload),
             "{\"print\":{\"sequence_id\":\"%lu\",\"command\":\"clean_print_error\","
             "\"subtask_id\":\"0\",\"print_error\":%lu,\"user_id\":\"1234567890\"}}",
             (unsigned long)(s_seq++), (unsigned long)err_code);
    esp_err_t err = publish_json(payload);
    bambu_mqtt_pushall();
    return err;
}
