#pragma once

#include <stdbool.h>
#include "esp_err.h"

typedef struct {
    char running_label[17];
    char other_label[17];
    bool other_valid;
    char other_project[33];
    char other_version[33];
    bool server_running;
    bool ota_in_progress;
    int  ota_progress_pct;
} ota_slot_info_t;

/**
 * Start the HTTP OTA web server on port 80 and inspect both OTA slots.
 */
esp_err_t ota_server_init(void);

/**
 * Fill `out` with current/other OTA slot metadata and upload state.
 */
void ota_server_get_info(ota_slot_info_t *out);

/**
 * Set boot partition to the other valid OTA slot and reboot.
 * Returns ESP_ERR_NOT_FOUND if the other slot does not contain a valid image.
 */
esp_err_t ota_server_switch_to_other_slot(void);
