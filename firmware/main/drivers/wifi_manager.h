#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "esp_err.h"
#include "esp_wifi_types.h"

#define WIFI_MGR_MAX_APS 16

typedef enum {
    WIFI_STATE_IDLE = 0,
    WIFI_STATE_CONNECTING,
    WIFI_STATE_CONNECTED,
    WIFI_STATE_FAILED,
} wifi_mgr_state_t;

typedef struct {
    char             ssid[33];
    int8_t           rssi;
    uint8_t          channel;
    wifi_auth_mode_t authmode;
} wifi_mgr_ap_t;

typedef struct {
    wifi_mgr_state_t state;
    bool             scanning;
    char             ssid[33];
    char             ip_str[16];
    char             mac_str[18];
    int8_t           rssi;
    size_t           ap_count;
    wifi_mgr_ap_t    aps[WIFI_MGR_MAX_APS];
} wifi_mgr_status_t;

/**
 * Initialize Wi-Fi in STA mode. Automatically connects if credentials exist in NVS.
 */
esp_err_t wifi_manager_init(void);

/**
 * Trigger an asynchronous Wi-Fi AP scan.
 */
esp_err_t wifi_manager_start_scan(void);

/**
 * Connect to an access point and save credentials to NVS.
 */
esp_err_t wifi_manager_connect(const char *ssid, const char *password);

/**
 * Disconnect from the current access point.
 */
esp_err_t wifi_manager_disconnect(void);

/**
 * Copy the latest Wi-Fi status and scan results.
 */
void wifi_manager_get_status(wifi_mgr_status_t *out);

/**
 * Format current network date & time (YYYY-MM-DD HH:MM) if synced via SNTP or browser.
 * Returns true if wall-clock time is valid, false if not yet synced.
 */
bool wifi_manager_get_time_str(char *out, size_t out_sz);

/**
 * Manually set system wall-clock time (Unix epoch seconds) and UTC offset.
 */
void wifi_manager_set_time_epoch(int64_t epoch_sec, int utc_offset_hours);

/**
 * Get / Set UTC timezone offset in hours (-12..+14), persisted in NVS.
 */
int wifi_manager_get_tz_offset(void);
void wifi_manager_set_tz_offset(int utc_offset_hours);
