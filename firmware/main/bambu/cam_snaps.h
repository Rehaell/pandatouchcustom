#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "esp_err.h"

#define CAM_SNAPS_URL_MAX 192

typedef enum {
    CAM_SNAPS_MODE_HTTP = 0, /* Direct HTTP/HTTPS image snapshot URL (e.g. http://192.168.20.242/snapshot/latest.jpg) */
    CAM_SNAPS_MODE_RTSP = 1, /* RTSP over TCP MJPEG stream (e.g. rtsp://192.168.20.202:554/stream) */
} cam_snaps_mode_t;

typedef struct {
    cam_snaps_mode_t mode;
    char             url[CAM_SNAPS_URL_MAX];
    uint16_t         interval_sec; /* Refresh interval for HTTP snapshot mode (2..60s, default 5) */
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
 * Save source mode (HTTP snapshot vs RTSP MJPEG), URL, and refresh interval to NVS.
 */
esp_err_t cam_snaps_set_config(cam_snaps_mode_t mode, const char *url, uint16_t interval_sec);
void      cam_snaps_get_config(cam_snaps_cfg_t *out);

/**
 * Trigger an immediate background fetch / reconnect.
 */
void cam_snaps_refresh(void);

/**
 * Copy latest Cam Snaps status metadata.
 */
void cam_snaps_get_status(cam_snaps_status_t *out);

/**
 * Copy the cached snapshot/frame bytes (JPEG or PNG) into a newly allocated PSRAM buffer.
 * Caller must free(*out_buf) when returning ESP_OK.
 */
esp_err_t cam_snaps_copy_image(uint8_t **out_buf, size_t *out_len, bool *out_is_jpeg);
