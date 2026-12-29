#include "wifi_manager.h"

#include <stdio.h>
#include <string.h>
#include "esp_event.h"
#include "esp_log.h"
#include "esp_mac.h"
#include "esp_netif.h"
#include "esp_wifi.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "nvs.h"

static const char *TAG = "wifi_mgr";

static wifi_mgr_status_t s_status = {0};
static SemaphoreHandle_t s_lock = NULL;

static void lock_status(void)
{
    if (s_lock) xSemaphoreTake(s_lock, portMAX_DELAY);
}

static void unlock_status(void)
{
    if (s_lock) xSemaphoreGive(s_lock);
}

static void handle_scan_done(void)
{
    uint16_t count = WIFI_MGR_MAX_APS;
    wifi_ap_record_t records[WIFI_MGR_MAX_APS];
    if (esp_wifi_scan_get_ap_records(&count, records) != ESP_OK) {
        lock_status();
        s_status.scanning = false;
        unlock_status();
        return;
    }

    lock_status();
    s_status.ap_count = count;
    for (uint16_t i = 0; i < count; i++) {
        memset(s_status.aps[i].ssid, 0, sizeof(s_status.aps[i].ssid));
        memcpy(s_status.aps[i].ssid, records[i].ssid, 32);
        s_status.aps[i].rssi     = records[i].rssi;
        s_status.aps[i].channel  = records[i].primary;
        s_status.aps[i].authmode = records[i].authmode;
    }
    s_status.scanning = false;
    unlock_status();

    ESP_LOGI(TAG, "Wi-Fi scan complete: %u networks found", count);
}

static void wifi_event_handler(void *arg, esp_event_base_t base, int32_t id, void *data)
{
    (void)arg;
    if (base == WIFI_EVENT) {
        switch (id) {
            case WIFI_EVENT_STA_DISCONNECTED:
                lock_status();
                if (s_status.state == WIFI_STATE_CONNECTING) {
                    s_status.state = WIFI_STATE_FAILED;
                } else {
                    s_status.state = WIFI_STATE_IDLE;
                }
                s_status.ip_str[0] = '\0';
                s_status.rssi = 0;
                unlock_status();
                ESP_LOGI(TAG, "Wi-Fi disconnected");
                break;

            case WIFI_EVENT_SCAN_DONE:
                handle_scan_done();
                break;

            default:
                break;
        }
    } else if (base == IP_EVENT && id == IP_EVENT_STA_GOT_IP) {
        ip_event_got_ip_t *event = (ip_event_got_ip_t *)data;
        wifi_ap_record_t ap_info = {0};
        esp_wifi_sta_get_ap_info(&ap_info);

        lock_status();
        s_status.state = WIFI_STATE_CONNECTED;
        snprintf(s_status.ip_str, sizeof(s_status.ip_str), IPSTR, IP2STR(&event->ip_info.ip));
        s_status.rssi = ap_info.rssi;
        unlock_status();

        ESP_LOGI(TAG, "Connected! IP: %s (RSSI %d dBm)", s_status.ip_str, ap_info.rssi);
    }
}

esp_err_t wifi_manager_init(void)
{
    s_lock = xSemaphoreCreateMutex();
    if (!s_lock) {
        return ESP_ERR_NO_MEM;
    }

    ESP_ERROR_CHECK(esp_netif_init());
    ESP_ERROR_CHECK(esp_event_loop_create_default());
    esp_netif_create_default_wifi_sta();

    wifi_init_config_t cfg = WIFI_INIT_CONFIG_DEFAULT();
    ESP_ERROR_CHECK(esp_wifi_init(&cfg));

    ESP_ERROR_CHECK(esp_event_handler_register(WIFI_EVENT, ESP_EVENT_ANY_ID, wifi_event_handler, NULL));
    ESP_ERROR_CHECK(esp_event_handler_register(IP_EVENT, IP_EVENT_STA_GOT_IP, wifi_event_handler, NULL));

    uint8_t mac[6] = {0};
    esp_read_mac(mac, ESP_MAC_WIFI_STA);
    snprintf(s_status.mac_str, sizeof(s_status.mac_str),
             "%02X:%02X:%02X:%02X:%02X:%02X",
             mac[0], mac[1], mac[2], mac[3], mac[4], mac[5]);

    ESP_ERROR_CHECK(esp_wifi_set_mode(WIFI_MODE_STA));
    ESP_ERROR_CHECK(esp_wifi_start());

    /* Auto-connect if credentials were saved in NVS */
    nvs_handle_t nvs;
    if (nvs_open("panda_wifi", NVS_READONLY, &nvs) == ESP_OK) {
        char ssid[33] = {0};
        char pass[65] = {0};
        size_t ssid_len = sizeof(ssid);
        size_t pass_len = sizeof(pass);
        if (nvs_get_str(nvs, "ssid", ssid, &ssid_len) == ESP_OK && ssid[0] != '\0') {
            nvs_get_str(nvs, "pass", pass, &pass_len);
            nvs_close(nvs);
            wifi_manager_connect(ssid, pass);
            return ESP_OK;
        }
        nvs_close(nvs);
    }

    ESP_LOGI(TAG, "Wi-Fi initialized in STA mode (MAC: %s)", s_status.mac_str);
    return ESP_OK;
}

esp_err_t wifi_manager_start_scan(void)
{
    lock_status();
    if (s_status.scanning) {
        unlock_status();
        return ESP_OK;
    }
    s_status.scanning = true;
    unlock_status();

    wifi_scan_config_t scan_cfg = {
        .ssid        = NULL,
        .bssid       = NULL,
        .channel     = 0,
        .show_hidden = false,
    };
    esp_err_t err = esp_wifi_scan_start(&scan_cfg, false);
    if (err != ESP_OK) {
        lock_status();
        s_status.scanning = false;
        unlock_status();
    }
    return err;
}

esp_err_t wifi_manager_connect(const char *ssid, const char *password)
{
    if (!ssid || ssid[0] == '\0') {
        return ESP_ERR_INVALID_ARG;
    }

    wifi_config_t wifi_cfg = {0};
    strncpy((char *)wifi_cfg.sta.ssid, ssid, sizeof(wifi_cfg.sta.ssid) - 1);
    if (password) {
        strncpy((char *)wifi_cfg.sta.password, password, sizeof(wifi_cfg.sta.password) - 1);
    }

    /* Persist credentials to NVS */
    nvs_handle_t nvs;
    if (nvs_open("panda_wifi", NVS_READWRITE, &nvs) == ESP_OK) {
        nvs_set_str(nvs, "ssid", ssid);
        nvs_set_str(nvs, "pass", password ? password : "");
        nvs_commit(nvs);
        nvs_close(nvs);
    }

    esp_wifi_disconnect();
    ESP_ERROR_CHECK(esp_wifi_set_config(WIFI_IF_STA, &wifi_cfg));

    lock_status();
    strncpy(s_status.ssid, ssid, sizeof(s_status.ssid) - 1);
    s_status.state = WIFI_STATE_CONNECTING;
    s_status.ip_str[0] = '\0';
    unlock_status();

    return esp_wifi_connect();
}

esp_err_t wifi_manager_disconnect(void)
{
    return esp_wifi_disconnect();
}

void wifi_manager_get_status(wifi_mgr_status_t *out)
{
    if (!out) {
        return;
    }
    lock_status();
    if (s_status.state == WIFI_STATE_CONNECTED) {
        wifi_ap_record_t ap_info = {0};
        if (esp_wifi_sta_get_ap_info(&ap_info) == ESP_OK) {
            s_status.rssi = ap_info.rssi;
        }
    }
    *out = s_status;
    unlock_status();
}
