#include "ota_server.h"
#include "board_config.h"
#include "bambu/bambu_discovery.h"
#include "bambu/bambu_mqtt.h"
#include "bambu/bambu_store.h"
#include "bambu/bambu_thumb.h"
#include "bambu/bambuddy_client.h"
#include "bambu/branch_client.h"
#include "bambu/cam_snaps.h"
#include "drivers/backlight.h"
#include "drivers/sensor_aht30.h"
#include "drivers/wifi_manager.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include "cJSON.h"
#include "esp_app_format.h"
#include "esp_chip_info.h"
#include "esp_heap_caps.h"
#include "esp_http_server.h"
#include "esp_log.h"
#include "esp_ota_ops.h"
#include "esp_partition.h"
#include "esp_psram.h"
#include "esp_system.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

static const char *TAG = "ota_server";

/* Embedded web/index.html & web/panda_idle.png via CMakeLists.txt */
extern const char    index_html_start[]     asm("_binary_index_html_start");
extern const char    index_html_end[]       asm("_binary_index_html_end");
extern const uint8_t panda_idle_png_start[] asm("_binary_panda_idle_png_start");
extern const uint8_t panda_idle_png_end[]   asm("_binary_panda_idle_png_end");

static httpd_handle_t s_httpd = NULL;
static ota_slot_info_t s_info = {0};

static void delayed_reboot_task(void *arg)
{
    (void)arg;
    vTaskDelay(pdMS_TO_TICKS(800));
    esp_restart();
}

static void schedule_reboot(void)
{
    xTaskCreate(delayed_reboot_task, "ota_reboot", 2048, NULL, 5, NULL);
}

static void refresh_slot_info(void)
{
    const esp_partition_t *running = esp_ota_get_running_partition();
    const esp_partition_t *other   = esp_ota_get_next_update_partition(NULL);

    if (running) {
        strncpy(s_info.running_label, running->label, sizeof(s_info.running_label) - 1);
    }
    if (other) {
        strncpy(s_info.other_label, other->label, sizeof(s_info.other_label) - 1);
        esp_app_desc_t desc = {0};
        if (esp_ota_get_partition_description(other, &desc) == ESP_OK) {
            s_info.other_valid = true;
            strncpy(s_info.other_project, desc.project_name, sizeof(s_info.other_project) - 1);
            strncpy(s_info.other_version, desc.version, sizeof(s_info.other_version) - 1);
        } else {
            s_info.other_valid = false;
            s_info.other_project[0] = '\0';
            s_info.other_version[0] = '\0';
        }
    }
}

/* ---------------- GET / (Embedded Web UI) ---------------- */
static esp_err_t handle_index_get(httpd_req_t *req)
{
    httpd_resp_set_type(req, "text/html");
    size_t len = (size_t)(index_html_end - index_html_start);
    if (len > 0 && index_html_start[len - 1] == '\0') {
        len--;
    }
    return httpd_resp_send(req, index_html_start, (ssize_t)len);
}

/* ---------------- GET /api/state ---------------- */
static esp_err_t handle_api_state_get(httpd_req_t *req)
{
    refresh_slot_info();

    cJSON *root = cJSON_CreateObject();
    cJSON_AddStringToObject(root, "fw_name", PANDA_FW_NAME);
    cJSON_AddStringToObject(root, "fw_version", PANDA_FW_VERSION);
    cJSON_AddNumberToObject(root, "backlight", backlight_get_percent());
    cJSON_AddNumberToObject(root, "bl_timeout_min", backlight_get_timeout_min());
    cJSON_AddNumberToObject(root, "sleep_timeout_min", backlight_get_sleep_min());
    cJSON_AddBoolToObject(root, "sleeping", backlight_is_sleeping());

    uint64_t up_s = (uint64_t)(esp_timer_get_time() / 1000000ULL);
    char up_buf[24];
    snprintf(up_buf, sizeof(up_buf), "%02lu:%02lu:%02lu",
             (unsigned long)(up_s / 3600ULL),
             (unsigned long)((up_s % 3600ULL) / 60ULL),
             (unsigned long)(up_s % 60ULL));
    cJSON_AddStringToObject(root, "uptime", up_buf);

    char clk_buf[24];
    bool synced = wifi_manager_get_time_str(clk_buf, sizeof(clk_buf));
    cJSON_AddBoolToObject(root, "time_synced", synced);
    cJSON_AddStringToObject(root, "clock", synced ? clk_buf : "Syncing time...");
    cJSON_AddNumberToObject(root, "tz_offset", wifi_manager_get_tz_offset());

    /* Print job thumbnail / camera metadata */
    bool th_ready = false, th_loading = false, th_jpeg = false;
    uint32_t th_ver = 0;
    bambu_thumb_get_status(&th_ready, &th_loading, &th_jpeg, &th_ver, NULL, NULL);
    cJSON *jth = cJSON_AddObjectToObject(root, "thumb");
    cJSON_AddBoolToObject(jth, "ready", th_ready);
    cJSON_AddBoolToObject(jth, "loading", th_loading);
    cJSON_AddBoolToObject(jth, "is_jpeg", th_jpeg);
    cJSON_AddNumberToObject(jth, "ver", (double)th_ver);

    /* Wi-Fi */
    wifi_mgr_status_t wst;
    wifi_manager_get_status(&wst);
    cJSON *jw = cJSON_AddObjectToObject(root, "wifi");
    cJSON_AddStringToObject(jw, "ssid", wst.ssid);
    cJSON_AddStringToObject(jw, "ip", wst.ip_str);
    cJSON_AddStringToObject(jw, "mac", wst.mac_str);
    cJSON_AddNumberToObject(jw, "rssi", wst.rssi);

    /* Panda Sense */
    aht30_reading_t env;
    sensor_aht30_get_latest(&env);
    cJSON *js = cJSON_AddObjectToObject(root, "sense");
    cJSON_AddBoolToObject(js, "valid", env.valid);
    cJSON_AddNumberToObject(js, "temp", env.temperature_c);
    cJSON_AddNumberToObject(js, "hum", env.humidity_rh);

    /* System CPU & Memory */
    esp_chip_info_t chip;
    esp_chip_info(&chip);
    cJSON *jsys = cJSON_AddObjectToObject(root, "sys");
    cJSON_AddNumberToObject(jsys, "cores", chip.cores);
    cJSON_AddNumberToObject(jsys, "cpu_mhz", 240);
    cJSON_AddNumberToObject(jsys, "sram_free_kb", (double)(heap_caps_get_free_size(MALLOC_CAP_INTERNAL) / 1024));
    cJSON_AddNumberToObject(jsys, "psram_free_kb", (double)(heap_caps_get_free_size(MALLOC_CAP_SPIRAM) / 1024));
    cJSON_AddNumberToObject(jsys, "min_heap_kb", (double)(esp_get_minimum_free_heap_size() / 1024));

    /* OTA slots */
    cJSON *jo = cJSON_AddObjectToObject(root, "ota");
    cJSON_AddStringToObject(jo, "running", s_info.running_label);
    cJSON_AddStringToObject(jo, "other", s_info.other_label);
    cJSON_AddBoolToObject(jo, "other_valid", s_info.other_valid);
    cJSON_AddStringToObject(jo, "other_project", s_info.other_project);
    cJSON_AddStringToObject(jo, "other_version", s_info.other_version);

    /* Saved printers */
    cJSON_AddNumberToObject(root, "active_slot", (double)bambu_store_get_active_index());
    cJSON *jpr = cJSON_AddArrayToObject(root, "printers");
    for (size_t i = 0; i < BAMBU_MAX_PRINTERS; i++) {
        bambu_printer_cfg_t cfg = {0};
        bambu_store_get(i, &cfg);
        cJSON *it = cJSON_CreateObject();
        cJSON_AddBoolToObject(it, "configured", cfg.configured);
        cJSON_AddStringToObject(it, "name", cfg.name);
        cJSON_AddStringToObject(it, "ip", cfg.ip);
        cJSON_AddStringToObject(it, "serial", cfg.serial);
        cJSON_AddItemToArray(jpr, it);
    }

    /* SSDP discovered printers */
    bambu_discovered_t disc[BAMBU_MAX_DISCOVERED];
    size_t dn = bambu_discovery_get(disc, BAMBU_MAX_DISCOVERED);
    cJSON *jd = cJSON_AddArrayToObject(root, "discovered");
    for (size_t i = 0; i < dn; i++) {
        cJSON *it = cJSON_CreateObject();
        cJSON_AddStringToObject(it, "name", disc[i].name);
        cJSON_AddStringToObject(it, "model", disc[i].model);
        cJSON_AddStringToObject(it, "ip", disc[i].ip);
        cJSON_AddStringToObject(it, "serial", disc[i].serial);
        cJSON_AddItemToArray(jd, it);
    }

    /* Active printer telemetry */
    bambu_telemetry_t tel;
    bambu_mqtt_get_telemetry(&tel);
    cJSON *jp = cJSON_AddObjectToObject(root, "printer");
    const char *conn_str = "Offline";
    if (tel.conn_state == BAMBU_CONN_CONNECTED) conn_str = "Online";
    else if (tel.conn_state == BAMBU_CONN_CONNECTING) conn_str = "Connecting";
    cJSON_AddStringToObject(jp, "conn", conn_str);
    cJSON_AddStringToObject(jp, "gcode_state", tel.gcode_state);
    cJSON_AddStringToObject(jp, "subtask_name", tel.subtask_name);
    cJSON_AddNumberToObject(jp, "progress_pct", tel.progress_pct);
    cJSON_AddNumberToObject(jp, "remaining_min", tel.remaining_min);
    cJSON_AddNumberToObject(jp, "layer_num", tel.layer_num);
    cJSON_AddNumberToObject(jp, "total_layers", tel.total_layers);
    char start_str[12] = "--:--";
    if (tel.start_epoch >= 1700000000) {
        time_t st = (time_t)tel.start_epoch;
        struct tm tm_st;
        localtime_r(&st, &tm_st);
        snprintf(start_str, sizeof(start_str), "%02d:%02d", tm_st.tm_hour, tm_st.tm_min);
    }
    cJSON_AddStringToObject(jp, "start_time", start_str);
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
    cJSON_AddStringToObject(jp, "finish_time", fin_str);
    cJSON_AddNumberToObject(jp, "speed_level", tel.speed_level);
    cJSON_AddNumberToObject(jp, "nozzle_temp", tel.nozzle_temp);
    cJSON_AddNumberToObject(jp, "nozzle_target", tel.nozzle_target);
    cJSON_AddNumberToObject(jp, "bed_temp", tel.bed_temp);
    cJSON_AddNumberToObject(jp, "bed_target", tel.bed_target);
    cJSON_AddNumberToObject(jp, "chamber_temp", tel.chamber_temp);
    cJSON_AddNumberToObject(jp, "part_fan", tel.part_fan_pct);
    cJSON_AddNumberToObject(jp, "aux_fan", tel.aux_fan_pct);
    cJSON_AddNumberToObject(jp, "chamber_fan", tel.chamber_fan_pct);
    cJSON_AddBoolToObject(jp, "chamber_light", tel.chamber_light_on);
    cJSON_AddNumberToObject(jp, "notif_level", tel.notif_level);
    cJSON_AddStringToObject(jp, "notification", tel.notification);
    cJSON_AddStringToObject(jp, "notif_code", tel.notif_code);
    cJSON_AddStringToObject(jp, "notif_detail", tel.notif_detail);
    cJSON_AddNumberToObject(jp, "active_tray", tel.active_tray);

    /* AMS 1 */
    cJSON *jams = cJSON_AddObjectToObject(jp, "ams");
    cJSON_AddBoolToObject(jams, "present", tel.ams[0].present);
    cJSON_AddNumberToObject(jams, "humidity", tel.ams[0].humidity);
    cJSON_AddNumberToObject(jams, "temp", tel.ams[0].temp_c);
    cJSON *jtrays = cJSON_AddArrayToObject(jams, "trays");
    for (int i = 0; i < 4; i++) {
        const bambu_ams_tray_t *tr = &tel.ams[0].trays[i];
        cJSON *jt = cJSON_CreateObject();
        char hex[8];
        snprintf(hex, sizeof(hex), "%06lX", (unsigned long)(tr->color_rgb & 0xFFFFFF));
        cJSON_AddBoolToObject(jt, "present", tr->present);
        cJSON_AddStringToObject(jt, "material", tr->material);
        cJSON_AddStringToObject(jt, "color", hex);
        cJSON_AddNumberToObject(jt, "remain", tr->remain_pct);
        cJSON_AddNumberToObject(jt, "temp_max", tr->temp_max);
        cJSON_AddItemToArray(jtrays, jt);
    }

    cJSON *jvt = cJSON_AddObjectToObject(jp, "vt_tray");
    char vthex[8];
    snprintf(vthex, sizeof(vthex), "%06lX", (unsigned long)(tel.vt_tray.color_rgb & 0xFFFFFF));
    cJSON_AddBoolToObject(jvt, "present", tel.vt_tray.present);
    cJSON_AddStringToObject(jvt, "material", tel.vt_tray.material);
    cJSON_AddStringToObject(jvt, "color", vthex);
    cJSON_AddNumberToObject(jvt, "temp_min", tel.vt_tray.temp_min);
    cJSON_AddNumberToObject(jvt, "temp_max", tel.vt_tray.temp_max);

    /* Bambuddy status & config */
    cJSON *jb = cJSON_AddObjectToObject(root, "bambuddy");
    bool buddy_en = bambuddy_client_is_enabled();
    cJSON_AddBoolToObject(jb, "enabled", buddy_en);
    if (buddy_en) {
        bambuddy_status_t bst;
        bambuddy_cfg_t bcfg;
        bambuddy_client_get_status(&bst);
        bambuddy_client_get_config(&bcfg);
        cJSON_AddBoolToObject(jb, "configured", bst.configured);
        cJSON_AddBoolToObject(jb, "online", bst.online);
        cJSON_AddStringToObject(jb, "host", bcfg.host);
        cJSON_AddBoolToObject(jb, "has_key", bcfg.api_key[0] != '\0');
        cJSON_AddStringToObject(jb, "error", bst.error_msg);
        cJSON_AddNumberToObject(jb, "total_prints", bst.total_prints);
        cJSON_AddNumberToObject(jb, "success_prints", bst.success_prints);
        cJSON_AddNumberToObject(jb, "failed_prints", bst.failed_prints);
        cJSON_AddNumberToObject(jb, "total_hours", bst.total_hours);
        cJSON_AddNumberToObject(jb, "total_filament_g", bst.total_filament_g);
        cJSON_AddNumberToObject(jb, "printer_count", bst.printer_count);
        cJSON_AddNumberToObject(jb, "queue_count", bst.queue_count);

        cJSON *jbp = cJSON_AddArrayToObject(jb, "printers");
        for (int i = 0; i < bst.printer_count && i < BAMBUDDY_MAX_ITEMS; i++) {
            cJSON *it = cJSON_CreateObject();
            cJSON_AddStringToObject(it, "name", bst.printers[i].name);
            cJSON_AddStringToObject(it, "status", bst.printers[i].status);
            cJSON_AddItemToArray(jbp, it);
        }
        cJSON *jbq = cJSON_AddArrayToObject(jb, "queue");
        for (int i = 0; i < bst.queue_count && i < BAMBUDDY_MAX_ITEMS; i++) {
            cJSON *it = cJSON_CreateObject();
            cJSON_AddStringToObject(it, "name", bst.queue[i].name);
            cJSON_AddStringToObject(it, "status", bst.queue[i].status);
            cJSON_AddItemToArray(jbq, it);
        }
        cJSON *jba = cJSON_AddArrayToObject(jb, "archives");
        for (int i = 0; i < bst.archive_count && i < BAMBUDDY_MAX_ITEMS; i++) {
            cJSON *it = cJSON_CreateObject();
            cJSON_AddStringToObject(it, "name", bst.archives[i].name);
            cJSON_AddStringToObject(it, "status", bst.archives[i].status);
            cJSON_AddItemToArray(jba, it);
        }
    }

    /* Panda Branch Plus status & config */
    cJSON *jbr = cJSON_AddObjectToObject(root, "branch");
    bool branch_en = branch_client_is_enabled();
    cJSON_AddBoolToObject(jbr, "enabled", branch_en);
    if (branch_en) {
        branch_status_t brst;
        branch_cfg_t brcfg;
        branch_client_get_status(&brst);
        branch_client_get_config(&brcfg);
        cJSON_AddBoolToObject(jbr, "configured", brst.configured);
        cJSON_AddBoolToObject(jbr, "online", brst.online);
        cJSON_AddStringToObject(jbr, "mode", brcfg.mode == BRANCH_MODE_ESPHOME ? "esphome" : "direct");
        cJSON_AddStringToObject(jbr, "host", brcfg.host);
        cJSON_AddStringToObject(jbr, "error", brst.error_msg);

        cJSON *ju = cJSON_AddArrayToObject(jbr, "usb");
        cJSON *jm = cJSON_AddArrayToObject(jbr, "mx24v");
        for (int i = 0; i < BRANCH_PORT_COUNT; i++) {
            cJSON *u = cJSON_CreateObject();
            cJSON_AddNumberToObject(u, "id", i + 1);
            cJSON_AddBoolToObject(u, "on", ((brst.usb_on_mask >> i) & 1) != 0);
            cJSON_AddBoolToObject(u, "err", ((brst.usb_err_mask >> i) & 1) != 0);
            cJSON_AddItemToArray(ju, u);

            cJSON *m = cJSON_CreateObject();
            cJSON_AddNumberToObject(m, "id", i + 1);
            cJSON_AddBoolToObject(m, "on", ((brst.mx24v_on_mask >> i) & 1) != 0);
            cJSON_AddBoolToObject(m, "err", ((brst.mx24v_err_mask >> i) & 1) != 0);
            cJSON_AddItemToArray(jm, m);
        }
    }

    /* Cam Snaps status & config */
    cJSON *jcs = cJSON_AddObjectToObject(root, "camsnaps");
    bool cs_en = cam_snaps_is_enabled();
    cJSON_AddBoolToObject(jcs, "enabled", cs_en);
    if (cs_en) {
        cam_snaps_status_t csst;
        cam_snaps_cfg_t cscfg;
        cam_snaps_get_status(&csst);
        cam_snaps_get_config(&cscfg);
        cJSON_AddBoolToObject(jcs, "configured", csst.configured);
        cJSON_AddBoolToObject(jcs, "online", csst.online);
        cJSON_AddBoolToObject(jcs, "ready", csst.ready);
        cJSON_AddBoolToObject(jcs, "is_jpeg", csst.is_jpeg);
        cJSON_AddNumberToObject(jcs, "ver", (double)csst.ver);
        cJSON_AddNumberToObject(jcs, "width", csst.width);
        cJSON_AddNumberToObject(jcs, "height", csst.height);
        cJSON_AddStringToObject(jcs, "mode", cscfg.mode == CAM_SNAPS_MODE_RTSP ? "rtsp" : "http");
        cJSON_AddStringToObject(jcs, "url", cscfg.url);
        cJSON_AddNumberToObject(jcs, "interval", cscfg.interval_sec);
        cJSON_AddStringToObject(jcs, "error", csst.error_msg);
    }

    char *out = cJSON_PrintUnformatted(root);
    cJSON_Delete(root);
    if (!out) {
        httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "OOM");
        return ESP_FAIL;
    }

    httpd_resp_set_type(req, "application/json");
    esp_err_t ret = httpd_resp_send(req, out, HTTPD_RESP_USE_STRLEN);
    free(out);
    return ret;
}

/* ---------------- POST /api/cmd ---------------- */
static esp_err_t handle_api_cmd_post(httpd_req_t *req)
{
    if (req->content_len <= 0 || req->content_len > 512) {
        httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "Invalid body");
        return ESP_FAIL;
    }
    char body[513] = {0};
    int r = httpd_req_recv(req, body, req->content_len);
    if (r <= 0) {
        httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "Recv failed");
        return ESP_FAIL;
    }
    body[r] = '\0';

    cJSON *root = cJSON_Parse(body);
    if (!root) {
        httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "Invalid JSON");
        return ESP_FAIL;
    }

    const cJSON *jcmd = cJSON_GetObjectItem(root, "cmd");
    if (!cJSON_IsString(jcmd) || !jcmd->valuestring) {
        cJSON_Delete(root);
        httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "Missing cmd");
        return ESP_FAIL;
    }

    const char *cmd = jcmd->valuestring;
    esp_err_t err = ESP_OK;

    if (strcmp(cmd, "pause") == 0) {
        err = bambu_mqtt_pause();
    } else if (strcmp(cmd, "resume") == 0) {
        err = bambu_mqtt_resume();
    } else if (strcmp(cmd, "stop") == 0) {
        err = bambu_mqtt_stop();
    } else if (strcmp(cmd, "pushall") == 0) {
        err = bambu_mqtt_pushall();
    } else if (strcmp(cmd, "speed") == 0) {
        const cJSON *v = cJSON_GetObjectItem(root, "level");
        err = bambu_mqtt_set_speed(cJSON_IsNumber(v) ? v->valueint : 2);
    } else if (strcmp(cmd, "light") == 0) {
        const cJSON *v = cJSON_GetObjectItem(root, "on");
        err = bambu_mqtt_set_chamber_light(cJSON_IsTrue(v));
    } else if (strcmp(cmd, "nozzle") == 0) {
        const cJSON *v = cJSON_GetObjectItem(root, "temp");
        err = bambu_mqtt_set_nozzle_temp(cJSON_IsNumber(v) ? v->valueint : 0);
    } else if (strcmp(cmd, "bed") == 0) {
        const cJSON *v = cJSON_GetObjectItem(root, "temp");
        err = bambu_mqtt_set_bed_temp(cJSON_IsNumber(v) ? v->valueint : 0);
    } else if (strcmp(cmd, "fan") == 0) {
        const cJSON *id = cJSON_GetObjectItem(root, "id");
        const cJSON *pct = cJSON_GetObjectItem(root, "pct");
        err = bambu_mqtt_set_fan(cJSON_IsNumber(id) ? id->valueint : 1,
                                 cJSON_IsNumber(pct) ? pct->valueint : 0);
    } else if (strcmp(cmd, "home") == 0) {
        err = bambu_mqtt_home_all();
    } else if (strcmp(cmd, "jog") == 0) {
        const cJSON *ax = cJSON_GetObjectItem(root, "axis");
        const cJSON *ds = cJSON_GetObjectItem(root, "dist");
        char axis = (cJSON_IsString(ax) && ax->valuestring) ? ax->valuestring[0] : 'X';
        float dist = cJSON_IsNumber(ds) ? (float)ds->valuedouble : 0.0f;
        err = bambu_mqtt_jog(axis, dist);
    } else if (strcmp(cmd, "extrude") == 0) {
        const cJSON *ds = cJSON_GetObjectItem(root, "dist");
        err = bambu_mqtt_extrude(cJSON_IsNumber(ds) ? (float)ds->valuedouble : 0.0f);
    } else if (strcmp(cmd, "ams_load") == 0) {
        const cJSON *sl = cJSON_GetObjectItem(root, "slot");
        const cJSON *tm = cJSON_GetObjectItem(root, "temp");
        err = bambu_mqtt_ams_load(cJSON_IsNumber(sl) ? sl->valueint : 0,
                                  cJSON_IsNumber(tm) ? tm->valueint : 220);
    } else if (strcmp(cmd, "ams_unload") == 0) {
        err = bambu_mqtt_ams_unload();
    } else if (strcmp(cmd, "clear_error") == 0) {
        err = bambu_mqtt_clear_error();
    } else if (strcmp(cmd, "ams_set_filament") == 0) {
        const cJSON *ja = cJSON_GetObjectItem(root, "ams_id");
        const cJSON *jt = cJSON_GetObjectItem(root, "tray_id");
        const cJSON *jm = cJSON_GetObjectItem(root, "type");
        const cJSON *jc = cJSON_GetObjectItem(root, "color");
        int ams_id  = cJSON_IsNumber(ja) ? ja->valueint : 0;
        int tray_id = cJSON_IsNumber(jt) ? jt->valueint : 0;
        const char *mat = (cJSON_IsString(jm) && jm->valuestring) ? jm->valuestring : "PLA";
        uint32_t rgb = 0xFFFFFF;
        if (cJSON_IsString(jc) && jc->valuestring) {
            const char *hs = jc->valuestring[0] == '#' ? jc->valuestring + 1 : jc->valuestring;
            rgb = (uint32_t)strtoul(hs, NULL, 16);
        }
        err = bambu_mqtt_ams_set_filament(ams_id, tray_id, mat, rgb);
    } else if (strcmp(cmd, "backlight") == 0) {
        const cJSON *v = cJSON_GetObjectItem(root, "pct");
        int pct = cJSON_IsNumber(v) ? v->valueint : 80;
        if (pct < 10) pct = 10;
        if (pct > 100) pct = 100;
        err = backlight_set_percent((uint8_t)pct, true);
    } else if (strcmp(cmd, "set_bl_timeout") == 0) {
        const cJSON *v = cJSON_GetObjectItem(root, "minutes");
        err = backlight_set_timeout_min(cJSON_IsNumber(v) ? (uint8_t)v->valueint : 0);
    } else if (strcmp(cmd, "set_sleep_timeout") == 0) {
        const cJSON *v = cJSON_GetObjectItem(root, "minutes");
        err = backlight_set_sleep_min(cJSON_IsNumber(v) ? (uint8_t)v->valueint : 0);
    } else if (strcmp(cmd, "wake") == 0) {
        backlight_notify_activity();
        err = ESP_OK;
    } else if (strcmp(cmd, "set_tz") == 0) {
        const cJSON *v = cJSON_GetObjectItem(root, "offset");
        wifi_manager_set_tz_offset(cJSON_IsNumber(v) ? v->valueint : 0);
        err = ESP_OK;
    } else if (strcmp(cmd, "set_time") == 0) {
        const cJSON *ep = cJSON_GetObjectItem(root, "epoch");
        const cJSON *of = cJSON_GetObjectItem(root, "offset");
        int64_t epoch = cJSON_IsNumber(ep) ? (int64_t)ep->valuedouble : 0;
        int offset = cJSON_IsNumber(of) ? of->valueint : wifi_manager_get_tz_offset();
        wifi_manager_set_time_epoch(epoch, offset);
        err = ESP_OK;
    } else if (strcmp(cmd, "set_bambuddy") == 0) {
        const cJSON *jh = cJSON_GetObjectItem(root, "host");
        const cJSON *jk = cJSON_GetObjectItem(root, "api_key");
        bambuddy_cfg_t cur = {0};
        bambuddy_client_get_config(&cur);
        const char *host = (cJSON_IsString(jh) && jh->valuestring) ? jh->valuestring : cur.host;
        const char *key  = (cJSON_IsString(jk) && jk->valuestring && jk->valuestring[0]) ? jk->valuestring : cur.api_key;
        err = bambuddy_client_set_config(host, key);
    } else if (strcmp(cmd, "refresh_bambuddy") == 0) {
        bambuddy_client_refresh();
        err = ESP_OK;
    } else if (strcmp(cmd, "set_buddy_enabled") == 0) {
        const cJSON *je = cJSON_GetObjectItem(root, "enabled");
        bool en = cJSON_IsTrue(je);
        bambuddy_client_set_enabled(en);
        cJSON_Delete(root);
        httpd_resp_sendstr(req, en ? "Buddy enabled. Rebooting..." : "Buddy disabled & unloaded. Rebooting...");
        schedule_reboot();
        return ESP_OK;
    } else if (strcmp(cmd, "set_branch_enabled") == 0) {
        const cJSON *je = cJSON_GetObjectItem(root, "enabled");
        bool en = cJSON_IsTrue(je);
        branch_client_set_enabled(en);
        cJSON_Delete(root);
        httpd_resp_sendstr(req, en ? "Branch Plus enabled. Rebooting..." : "Branch Plus disabled & unloaded. Rebooting...");
        schedule_reboot();
        return ESP_OK;
    } else if (strcmp(cmd, "set_branch_config") == 0) {
        const cJSON *jm = cJSON_GetObjectItem(root, "mode");
        const cJSON *jh = cJSON_GetObjectItem(root, "host");
        branch_mode_t mode = (cJSON_IsString(jm) && jm->valuestring && strcmp(jm->valuestring, "esphome") == 0)
                             ? BRANCH_MODE_ESPHOME : BRANCH_MODE_DIRECT;
        const char *host = (cJSON_IsString(jh) && jh->valuestring) ? jh->valuestring : "";
        err = branch_client_set_config(mode, host);
    } else if (strcmp(cmd, "branch_port") == 0) {
        const cJSON *jt = cJSON_GetObjectItem(root, "type");
        const cJSON *ji = cJSON_GetObjectItem(root, "id");
        const cJSON *jo = cJSON_GetObjectItem(root, "on");
        bool is_24v = (cJSON_IsString(jt) && jt->valuestring && strcmp(jt->valuestring, "mx24v") == 0);
        int id = cJSON_IsNumber(ji) ? ji->valueint : 1;
        bool on = cJSON_IsBool(jo) ? cJSON_IsTrue(jo) : (cJSON_IsNumber(jo) && jo->valueint != 0);
        err = branch_client_set_port(is_24v, (uint8_t)id, on);
    } else if (strcmp(cmd, "branch_all") == 0) {
        const cJSON *jt = cJSON_GetObjectItem(root, "type");
        const cJSON *jo = cJSON_GetObjectItem(root, "on");
        bool is_24v = (cJSON_IsString(jt) && jt->valuestring && strcmp(jt->valuestring, "mx24v") == 0);
        bool on = cJSON_IsBool(jo) ? cJSON_IsTrue(jo) : (cJSON_IsNumber(jo) && jo->valueint != 0);
        err = branch_client_set_all(is_24v, on);
    } else if (strcmp(cmd, "refresh_branch") == 0) {
        branch_client_refresh();
        err = ESP_OK;
    } else if (strcmp(cmd, "set_camsnaps_enabled") == 0) {
        const cJSON *je = cJSON_GetObjectItem(root, "enabled");
        bool en = cJSON_IsTrue(je);
        cam_snaps_set_enabled(en);
        cJSON_Delete(root);
        httpd_resp_sendstr(req, en ? "Cam Snaps enabled. Rebooting..." : "Cam Snaps disabled & unloaded. Rebooting...");
        schedule_reboot();
        return ESP_OK;
    } else if (strcmp(cmd, "set_camsnaps_config") == 0) {
        const cJSON *jm = cJSON_GetObjectItem(root, "mode");
        const cJSON *ju = cJSON_GetObjectItem(root, "url");
        const cJSON *ji = cJSON_GetObjectItem(root, "interval");
        cam_snaps_mode_t mode = (cJSON_IsString(jm) && jm->valuestring && strcmp(jm->valuestring, "rtsp") == 0)
                                ? CAM_SNAPS_MODE_RTSP : CAM_SNAPS_MODE_HTTP;
        const char *url = (cJSON_IsString(ju) && ju->valuestring) ? ju->valuestring : "";
        uint16_t iv = cJSON_IsNumber(ji) ? (uint16_t)ji->valueint : 5;
        err = cam_snaps_set_config(mode, url, iv);
    } else if (strcmp(cmd, "refresh_camsnaps") == 0) {
        cam_snaps_refresh();
        err = ESP_OK;
    } else if (strcmp(cmd, "select_printer") == 0) {
        const cJSON *v = cJSON_GetObjectItem(root, "slot");
        if (cJSON_IsNumber(v) && v->valueint >= 0 && v->valueint < BAMBU_MAX_PRINTERS) {
            bambu_printer_cfg_t cfg = {0};
            if (bambu_store_get((size_t)v->valueint, &cfg)) {
                bambu_store_set_active_index((size_t)v->valueint);
                err = bambu_mqtt_connect(&cfg);
            } else {
                err = ESP_ERR_NOT_FOUND;
            }
        } else {
            err = ESP_ERR_INVALID_ARG;
        }
    } else if (strcmp(cmd, "delete_printer") == 0) {
        const cJSON *v = cJSON_GetObjectItem(root, "slot");
        if (cJSON_IsNumber(v) && v->valueint >= 0 && v->valueint < BAMBU_MAX_PRINTERS) {
            err = bambu_store_clear((size_t)v->valueint);
            if ((size_t)v->valueint == bambu_store_get_active_index()) {
                bambu_mqtt_disconnect();
            }
        } else {
            err = ESP_ERR_INVALID_ARG;
        }
    } else if (strcmp(cmd, "reboot") == 0) {
        cJSON_Delete(root);
        httpd_resp_sendstr(req, "Rebooting Panda Touch...");
        schedule_reboot();
        return ESP_OK;
    } else {
        cJSON_Delete(root);
        httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "Unknown command");
        return ESP_FAIL;
    }

    cJSON_Delete(root);
    if (err != ESP_OK) {
        httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR,
                            err == ESP_ERR_INVALID_STATE ? "Printer offline" : esp_err_to_name(err));
        return ESP_FAIL;
    }
    httpd_resp_sendstr(req, "OK");
    return ESP_OK;
}

/* ---------------- GET /api/idle.png ---------------- */
static esp_err_t handle_idle_png_get(httpd_req_t *req)
{
    size_t len = (size_t)(panda_idle_png_end - panda_idle_png_start);
    httpd_resp_set_type(req, "image/png");
    httpd_resp_set_hdr(req, "Cache-Control", "public, max-age=86400");
    return httpd_resp_send(req, (const char *)panda_idle_png_start, (ssize_t)len);
}

/* ---------------- GET /api/thumbnail.png ---------------- */
static esp_err_t handle_thumb_get(httpd_req_t *req)
{
    uint8_t *img = NULL;
    size_t len = 0;
    bool is_jpeg = false;
    if (bambu_thumb_copy_image(&img, &len, &is_jpeg) != ESP_OK) {
        httpd_resp_send_err(req, HTTPD_404_NOT_FOUND, "No thumbnail");
        return ESP_FAIL;
    }
    httpd_resp_set_type(req, is_jpeg ? "image/jpeg" : "image/png");
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    esp_err_t ret = httpd_resp_send(req, (const char *)img, (ssize_t)len);
    free(img);
    return ret;
}

/* ---------------- GET /api/camsnap ---------------- */
static esp_err_t handle_camsnap_get(httpd_req_t *req)
{
    uint8_t *img = NULL;
    size_t len = 0;
    bool is_jpeg = false;
    if (cam_snaps_copy_image(&img, &len, &is_jpeg) != ESP_OK) {
        httpd_resp_send_err(req, HTTPD_404_NOT_FOUND, "No snapshot");
        return ESP_FAIL;
    }
    httpd_resp_set_type(req, is_jpeg ? "image/jpeg" : "image/png");
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    esp_err_t ret = httpd_resp_send(req, (const char *)img, (ssize_t)len);
    free(img);
    return ret;
}

/* ---------------- POST /printers ---------------- */
static esp_err_t handle_printers_post(httpd_req_t *req)
{
    if (req->content_len <= 0 || req->content_len > 512) {
        httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "Invalid body");
        return ESP_FAIL;
    }
    char body[513] = {0};
    int r = httpd_req_recv(req, body, req->content_len);
    if (r <= 0) {
        httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "Recv failed");
        return ESP_FAIL;
    }
    body[r] = '\0';

    cJSON *root = cJSON_Parse(body);
    if (!root) {
        httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "Invalid JSON");
        return ESP_FAIL;
    }

    int slot = 0;
    const cJSON *js = cJSON_GetObjectItem(root, "slot");
    if (cJSON_IsNumber(js) && js->valueint >= 0 && js->valueint < BAMBU_MAX_PRINTERS) {
        slot = js->valueint;
    }

    bambu_printer_cfg_t cfg = {0};
    const cJSON *v;
    if ((v = cJSON_GetObjectItem(root, "name")) && cJSON_IsString(v))
        strncpy(cfg.name, v->valuestring, sizeof(cfg.name) - 1);
    if ((v = cJSON_GetObjectItem(root, "ip")) && cJSON_IsString(v))
        strncpy(cfg.ip, v->valuestring, sizeof(cfg.ip) - 1);
    if ((v = cJSON_GetObjectItem(root, "serial")) && cJSON_IsString(v))
        strncpy(cfg.serial, v->valuestring, sizeof(cfg.serial) - 1);
    if ((v = cJSON_GetObjectItem(root, "access_code")) && cJSON_IsString(v))
        strncpy(cfg.access_code, v->valuestring, sizeof(cfg.access_code) - 1);
    cJSON_Delete(root);

    if (cfg.ip[0] == '\0' || cfg.serial[0] == '\0') {
        httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "IP and Serial are required");
        return ESP_FAIL;
    }

    bambu_store_set((size_t)slot, &cfg);
    bambu_store_set_active_index((size_t)slot);
    bambu_printer_cfg_t saved = {0};
    bambu_store_get((size_t)slot, &saved);
    bambu_mqtt_connect(&saved);

    httpd_resp_sendstr(req, "Saved and connecting to printer!");
    return ESP_OK;
}

/* ---------------- POST /ota ---------------- */
static esp_err_t handle_ota_post(httpd_req_t *req)
{
    const esp_partition_t *update_part = esp_ota_get_next_update_partition(NULL);
    if (!update_part) {
        httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "No OTA partition available");
        return ESP_FAIL;
    }

    if (req->content_len <= 0 || req->content_len > (int)update_part->size) {
        httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "Invalid firmware size");
        return ESP_FAIL;
    }

    ESP_LOGI(TAG, "Starting OTA update to '%s' (%d bytes)", update_part->label, req->content_len);

    esp_ota_handle_t ota_handle = 0;
    esp_err_t err = esp_ota_begin(update_part, OTA_WITH_SEQUENTIAL_WRITES, &ota_handle);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "esp_ota_begin failed: %s", esp_err_to_name(err));
        httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "esp_ota_begin failed");
        return ESP_FAIL;
    }

    char *buf = malloc(4096);
    if (!buf) {
        esp_ota_abort(ota_handle);
        httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "Out of memory");
        return ESP_FAIL;
    }

    s_info.ota_in_progress = true;
    s_info.ota_progress_pct = 0;

    int remaining = req->content_len;
    int total = req->content_len;
    while (remaining > 0) {
        int to_read = remaining > 4096 ? 4096 : remaining;
        int received = httpd_req_recv(req, buf, to_read);
        if (received <= 0) {
            if (received == HTTPD_SOCK_ERR_TIMEOUT) {
                continue;
            }
            ESP_LOGE(TAG, "HTTP recv failed (%d)", received);
            free(buf);
            esp_ota_abort(ota_handle);
            s_info.ota_in_progress = false;
            httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "Receive error");
            return ESP_FAIL;
        }

        err = esp_ota_write(ota_handle, buf, (size_t)received);
        if (err != ESP_OK) {
            ESP_LOGE(TAG, "esp_ota_write failed: %s", esp_err_to_name(err));
            free(buf);
            esp_ota_abort(ota_handle);
            s_info.ota_in_progress = false;
            httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "OTA write failed");
            return ESP_FAIL;
        }

        remaining -= received;
        s_info.ota_progress_pct = (int)(((int64_t)(total - remaining) * 100) / total);
    }

    free(buf);

    err = esp_ota_end(ota_handle);
    s_info.ota_in_progress = false;
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "esp_ota_end failed: %s", esp_err_to_name(err));
        httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "Invalid firmware image (esp_ota_end failed)");
        return ESP_FAIL;
    }

    err = esp_ota_set_boot_partition(update_part);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "esp_ota_set_boot_partition failed: %s", esp_err_to_name(err));
        httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "Failed to set boot partition");
        return ESP_FAIL;
    }

    ESP_LOGI(TAG, "OTA update succeeded! Rebooting into '%s'...", update_part->label);
    httpd_resp_sendstr(req, "OTA update succeeded! Rebooting...");
    schedule_reboot();
    return ESP_OK;
}

/* ---------------- POST /switch-slot ---------------- */
static esp_err_t handle_switch_slot_post(httpd_req_t *req)
{
    const esp_partition_t *other = esp_ota_get_next_update_partition(NULL);
    esp_app_desc_t desc = {0};
    if (!other || esp_ota_get_partition_description(other, &desc) != ESP_OK) {
        httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "Other OTA slot does not contain a valid image");
        return ESP_FAIL;
    }

    esp_err_t err = esp_ota_set_boot_partition(other);
    if (err != ESP_OK) {
        httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "Failed to switch boot slot");
        return ESP_FAIL;
    }

    char msg[128];
    snprintf(msg, sizeof(msg), "Switching to %s (%s %s). Rebooting...",
             other->label, desc.project_name, desc.version);
    ESP_LOGW(TAG, "%s", msg);
    httpd_resp_sendstr(req, msg);
    schedule_reboot();
    return ESP_OK;
}

esp_err_t ota_server_init(void)
{
    esp_ota_mark_app_valid_cancel_rollback();
    refresh_slot_info();

    httpd_config_t cfg = HTTPD_DEFAULT_CONFIG();
    cfg.server_port       = 80;
    cfg.max_uri_handlers  = 12;
    cfg.recv_wait_timeout = 15;
    cfg.send_wait_timeout = 15;
    cfg.stack_size        = 8192;

    esp_err_t err = httpd_start(&s_httpd, &cfg);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "httpd_start failed: %s", esp_err_to_name(err));
        return err;
    }

    const httpd_uri_t uris[] = {
        { .uri = "/",                 .method = HTTP_GET,  .handler = handle_index_get        },
        { .uri = "/api/state",        .method = HTTP_GET,  .handler = handle_api_state_get    },
        { .uri = "/api/thumbnail.png",.method = HTTP_GET,  .handler = handle_thumb_get        },
        { .uri = "/api/camsnap",      .method = HTTP_GET,  .handler = handle_camsnap_get      },
        { .uri = "/api/idle.png",     .method = HTTP_GET,  .handler = handle_idle_png_get     },
        { .uri = "/api/cmd",          .method = HTTP_POST, .handler = handle_api_cmd_post     },
        { .uri = "/printers",         .method = HTTP_POST, .handler = handle_printers_post    },
        { .uri = "/ota",              .method = HTTP_POST, .handler = handle_ota_post         },
        { .uri = "/switch-slot",      .method = HTTP_POST, .handler = handle_switch_slot_post },
    };
    for (size_t i = 0; i < sizeof(uris) / sizeof(uris[0]); i++) {
        httpd_register_uri_handler(s_httpd, &uris[i]);
    }

    s_info.server_running = true;
    ESP_LOGI(TAG, "Web Dashboard & OTA server listening on port 80 (running: %s, other: %s %s)",
             s_info.running_label,
             s_info.other_label,
             s_info.other_valid ? s_info.other_version : "(empty)");
    return ESP_OK;
}

void ota_server_get_info(ota_slot_info_t *out)
{
    if (out) {
        *out = s_info;
    }
}

esp_err_t ota_server_switch_to_other_slot(void)
{
    const esp_partition_t *other = esp_ota_get_next_update_partition(NULL);
    esp_app_desc_t desc = {0};
    if (!other || esp_ota_get_partition_description(other, &desc) != ESP_OK) {
        ESP_LOGW(TAG, "Cannot switch: other OTA slot is empty or invalid");
        return ESP_ERR_NOT_FOUND;
    }

    esp_err_t err = esp_ota_set_boot_partition(other);
    if (err != ESP_OK) {
        return err;
    }

    ESP_LOGW(TAG, "Switching boot partition to '%s' (%s %s) and rebooting...",
             other->label, desc.project_name, desc.version);
    schedule_reboot();
    return ESP_OK;
}
