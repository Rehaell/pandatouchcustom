#pragma once

#include <stdbool.h>
#include "esp_err.h"
#include "bambu_types.h"

/**
 * Initialize Bambu MQTT subsystem (creates mutex; call before connect).
 */
esp_err_t bambu_mqtt_init(void);

/**
 * Connect (or reconnect) to the specified Bambu Lab printer over LAN MQTTS (port 8883).
 */
esp_err_t bambu_mqtt_connect(const bambu_printer_cfg_t *cfg);

/**
 * Disconnect from the current printer.
 */
void bambu_mqtt_disconnect(void);

/**
 * Copy the latest telemetry snapshot.
 */
void bambu_mqtt_get_telemetry(bambu_telemetry_t *out);

/* ---------------- Printer Control Commands ---------------- */
esp_err_t bambu_mqtt_pushall(void);
esp_err_t bambu_mqtt_pause(void);
esp_err_t bambu_mqtt_resume(void);
esp_err_t bambu_mqtt_stop(void);
esp_err_t bambu_mqtt_set_speed(int level);            /* 1=Silent, 2=Std, 3=Sport, 4=Ludicrous */
esp_err_t bambu_mqtt_set_chamber_light(bool on);
esp_err_t bambu_mqtt_set_nozzle_temp(int temp_c);
esp_err_t bambu_mqtt_set_bed_temp(int temp_c);
esp_err_t bambu_mqtt_set_fan(int fan_id, int pct);    /* fan_id: 1=Part, 2=Aux, 3=Chamber */
esp_err_t bambu_mqtt_home_all(void);
esp_err_t bambu_mqtt_jog(char axis, float dist_mm);   /* axis: 'X', 'Y', 'Z' */
esp_err_t bambu_mqtt_extrude(float dist_mm);          /* positive=extrude, negative=retract */
esp_err_t bambu_mqtt_ams_load(int tray_id, int temp_c);
esp_err_t bambu_mqtt_ams_unload(void);
esp_err_t bambu_mqtt_ams_set_filament(int ams_id, int tray_id, const char *tray_type, uint32_t color_rgb);
esp_err_t bambu_mqtt_clear_error(void);
