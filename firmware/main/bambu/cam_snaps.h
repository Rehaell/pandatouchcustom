#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "esp_err.h"

#define CAM_SNAPS_URL_MAX 192

typedef struct {
    char     url[CAM_SNAPS_URL_MAX]; /* Direct LAN JPEG/PNG snapshot URL */
    uint16_t interval_sec;           /* Refresh interval in seconds (2..60, default 5) */
} cam_snaps_cfg_t;

typedef struct {
    bool     configured;
    bool     online;
    bool     ready;
    bool     is_jpeg;
    uint32_t ver;
    uint16_t width;
    uint16_t height;
    int      last_http_code;
    char     error_msg[96];
} cam_snaps_status_t;

/**
 * Load Cam Snaps enabled flag from NVS. If disabled, allocates nothing and starts no task.
 */
esp_err_t cam_snaps_init(void);

/**
 * Query or set whether Cam Snaps is enabled (persisted in NVS; reboot to load/unload).
 */
bool      cam_snaps_is_enabled(void);
esp_err_t cam_snaps_set_enabled(bool enabled);

/**
 * Save snapshot URL and refresh interval to NVS and trigger an immediate fetch.
 */
esp_err_t cam_snaps_set_config(const char *url, uint16_t interval_sec);
void      cam_snaps_get_config(cam_snaps_cfg_t *out);

/**
 * Trigger an immediate background snapshot fetch.
 */
void cam_snaps_refresh(void);

/**
 * Copy latest Cam Snaps status metadata.
 */
void cam_snaps_get_status(cam_snaps_status_t *out);

/**
 * Copy the cached snapshot image bytes (JPEG or PNG) into a newly allocated PSRAM buffer.
 * Caller must free(*out_buf) when returning ESP_OK.
 */
esp_err_t cam_snaps_copy_image(uint8_t **out_buf, size_t *out_len, bool *out_is_jpeg);
