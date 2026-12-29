#pragma once

#include <stdbool.h>
#include <stdint.h>
#include "esp_err.h"

#define BRANCH_PORT_COUNT 5

typedef enum {
    BRANCH_MODE_DIRECT  = 0, /* pandabranchcustom ESP-IDF REST API (/api/status, /api/port) */
    BRANCH_MODE_ESPHOME = 1, /* pandabranchcustom ESPHome web_server REST API */
} branch_mode_t;

typedef struct {
    branch_mode_t mode;
    char          host[64]; /* e.g. 192.168.1.60 or http://192.168.1.60 */
} branch_cfg_t;

typedef struct {
    bool    configured;
    bool    online;
    int     last_http_code;
    char    error_msg[96];
    uint8_t usb_on_mask;    /* bits 0..4 => 5V-OUT 1..5 ON state */
    uint8_t usb_err_mask;   /* bits 0..4 => 5V-OUT 1..5 fault warning */
    uint8_t mx24v_on_mask;  /* bits 0..4 => 24V-OUT 1..5 ON state */
    uint8_t mx24v_err_mask; /* bits 0..4 => 24V-OUT 1..5 fault warning */
} branch_status_t;

/**
 * Load Branch Plus enabled flag from NVS. If disabled, allocates nothing and starts no task.
 */
esp_err_t branch_client_init(void);

/**
 * Query or set whether Branch Plus is enabled (persisted in NVS; reboot to load/unload).
 */
bool      branch_client_is_enabled(void);
esp_err_t branch_client_set_enabled(bool enabled);

/**
 * Save Branch Plus mode (Direct vs ESPHome) and host to NVS and trigger an immediate poll.
 */
esp_err_t branch_client_set_config(branch_mode_t mode, const char *host);
void      branch_client_get_config(branch_cfg_t *out);

/**
 * Queue a port state change (is_24v: false=USB 5V, true=MX3.0 24V; port_id: 1..5).
 */
esp_err_t branch_client_set_port(bool is_24v, uint8_t port_id, bool on);

/**
 * Queue setting all 5 ports on a rail ON or OFF.
 */
esp_err_t branch_client_set_all(bool is_24v, bool on);

/**
 * Trigger an immediate background status poll.
 */
void branch_client_refresh(void);

/**
 * Copy the latest Branch Plus status snapshot.
 */
void branch_client_get_status(branch_status_t *out);
