#include "board_config.h"
#include "bambu/bambu_discovery.h"
#include "bambu/bambu_mqtt.h"
#include "bambu/bambu_store.h"
#include "bambu/bambu_thumb.h"
#include "bambu/bambuddy_client.h"
#include "bambu/branch_client.h"
#include "bambu/cam_snaps.h"
#include "drivers/backlight.h"
#include "drivers/display_rgb.h"
#include "drivers/ota_server.h"
#include "drivers/sensor_aht30.h"
#include "drivers/touch_gt911.h"
#include "drivers/wifi_manager.h"
#include "ui/ui_dashboard.h"

#include "esp_log.h"
#include "nvs_flash.h"

static const char *TAG = "main";

void app_main(void)
{
    ESP_LOGI(TAG, "==========================================");
    ESP_LOGI(TAG, "  %s v%s", PANDA_FW_NAME, PANDA_FW_VERSION);
    ESP_LOGI(TAG, "==========================================");

    /* 1. Initialize NVS (backlight, Wi-Fi, Bambu printer profiles) */
    esp_err_t ret = nvs_flash_init();
    if (ret == ESP_ERR_NVS_NO_FREE_PAGES || ret == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        ESP_ERROR_CHECK(nvs_flash_erase());
        ret = nvs_flash_init();
    }
    ESP_ERROR_CHECK(ret);

    /* 2. Initialize 800x480 RGB LCD panel and LVGL task */
    ESP_ERROR_CHECK(display_rgb_init());

    /* 3. Turn on LEDC PWM backlight */
    ESP_ERROR_CHECK(backlight_init());

    /* 4. Initialize Goodix GT911 capacitive touch on I2C0 */
    if (touch_gt911_init() != ESP_OK) {
        ESP_LOGW(TAG, "Continuing without GT911 touch controller");
    }

    /* 5. Initialize expansion I2C1 bus for Panda Sense (AHT30) */
    if (sensor_aht30_init() != ESP_OK) {
        ESP_LOGW(TAG, "Expansion I2C1 initialization failed");
    }

    /* 6. Load saved Bambu Lab printer profiles & initialize MQTT + Thumbnail + Bambuddy */
    ESP_ERROR_CHECK(bambu_store_init());
    ESP_ERROR_CHECK(bambu_thumb_init());
    ESP_ERROR_CHECK(bambuddy_client_init());
    ESP_ERROR_CHECK(branch_client_init());
    ESP_ERROR_CHECK(cam_snaps_init());
    ESP_ERROR_CHECK(bambu_mqtt_init());

    /* 7. Initialize Wi-Fi STA mode, SSDP discovery & Web OTA/Config server */
    ESP_ERROR_CHECK(wifi_manager_init());
    bambu_discovery_start();
    if (ota_server_init() != ESP_OK) {
        ESP_LOGW(TAG, "Web OTA server failed to start");
    }

    /* 8. Launch Panda Touch LVGL UI */
    ESP_ERROR_CHECK(ui_dashboard_init());

    ESP_LOGI(TAG, "Boot sequence complete");
}
