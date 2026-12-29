#pragma once

#include <stdbool.h>
#include <stdint.h>
#include "esp_err.h"

#define BAMBUDDY_MAX_ITEMS 4

typedef struct {
    char host[64];      /* e.g. 192.168.1.50:8000 or http://192.168.1.50:8000 */
    char api_key[96];   /* Bambuddy X-API-Key */
} bambuddy_cfg_t;

typedef struct {
    char name[40];
    char status[24];
} bambuddy_item_t;

typedef struct {
    bool            configured;
    bool            online;
    int             last_http_code;
    char            error_msg[96];

    /* Fleet stats */
    int             total_prints;
    int             success_prints;
    int             failed_prints;
    float           total_hours;
    float           total_filament_g;

    /* Lists */
    int             printer_count;
    bambuddy_item_t printers[BAMBUDDY_MAX_ITEMS];

    int             queue_count;
    bambuddy_item_t queue[BAMBUDDY_MAX_ITEMS];

    int             archive_count;
    bambuddy_item_t archives[BAMBUDDY_MAX_ITEMS];
} bambuddy_status_t;

/**
 * Load Bambuddy enabled flag from NVS. If disabled, allocates nothing and starts no task.
 */
esp_err_t bambuddy_client_init(void);

/**
 * Query or set whether Bambuddy is enabled (persisted in NVS).
 */
bool bambuddy_client_is_enabled(void);
esp_err_t bambuddy_client_set_enabled(bool enabled);

/**
 * Save Bambuddy host & API key to NVS and trigger an immediate refresh.
 */
esp_err_t bambuddy_client_set_config(const char *host, const char *api_key);

/**
 * Get the current Bambuddy configuration.
 */
void bambuddy_client_get_config(bambuddy_cfg_t *out);

/**
 * Trigger an immediate background poll.
 */
void bambuddy_client_refresh(void);

/**
 * Copy the latest Bambuddy status snapshot.
 */
void bambuddy_client_get_status(bambuddy_status_t *out);

/**
 * Find the Bambuddy printer ID matching the given serial, IP, or name (returns -1 if not found).
 */
int bambuddy_client_find_printer_id(const char *serial, const char *ip, const char *name);

/**
 * Download the active print cover/thumbnail image (PNG or JPEG) from Bambuddy for the matching printer.
 * Caller must free(*out_buf) when returning ESP_OK.
 */
esp_err_t bambuddy_client_fetch_thumbnail(const char *serial, const char *ip, const char *name,
                                          uint8_t **out_buf, size_t *out_len);
