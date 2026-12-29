#include "sensor_aht30.h"
#include "board_config.h"

#include "driver/i2c.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

static const char *TAG = "sensor_aht30";
static bool s_bus_ready = false;
static aht30_reading_t s_latest = {0};

static uint8_t aht30_crc8(const uint8_t *data, size_t len)
{
    uint8_t crc = 0xFF;
    for (size_t i = 0; i < len; i++) {
        crc ^= data[i];
        for (int b = 0; b < 8; b++) {
            if (crc & 0x80) {
                crc = (uint8_t)((crc << 1) ^ 0x31);
            } else {
                crc <<= 1;
            }
        }
    }
    return crc;
}

esp_err_t sensor_aht30_init(void)
{
    i2c_config_t cfg = {
        .mode             = I2C_MODE_MASTER,
        .sda_io_num       = PANDA_EXP_I2C_SDA,
        .scl_io_num       = PANDA_EXP_I2C_SCL,
        .sda_pullup_en    = GPIO_PULLUP_ENABLE,
        .scl_pullup_en    = GPIO_PULLUP_ENABLE,
        .master.clk_speed = PANDA_EXP_I2C_FREQ_HZ,
    };

    esp_err_t err = i2c_param_config(PANDA_EXP_I2C_PORT, &cfg);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "i2c_param_config failed: %s", esp_err_to_name(err));
        return err;
    }

    err = i2c_driver_install(PANDA_EXP_I2C_PORT, I2C_MODE_MASTER, 0, 0, 0);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "i2c_driver_install failed: %s", esp_err_to_name(err));
        return err;
    }

    s_bus_ready = true;
    ESP_LOGI(TAG, "Expansion I2C1 initialized (SCL=GPIO%d, SDA=GPIO%d)",
             PANDA_EXP_I2C_SCL, PANDA_EXP_I2C_SDA);

    /* Probe AHT30 if currently connected */
    aht30_reading_t test = {0};
    if (sensor_aht30_read(&test) == ESP_OK) {
        ESP_LOGI(TAG, "Panda Sense (AHT30) detected: %.1f C, %.1f%% RH",
                 test.temperature_c, test.humidity_rh);
    } else {
        ESP_LOGI(TAG, "Panda Sense (AHT30 @ 0x%02X) not currently attached", PANDA_AHT30_I2C_ADDR);
    }

    return ESP_OK;
}

esp_err_t sensor_aht30_read(aht30_reading_t *out)
{
    if (!out) {
        return ESP_ERR_INVALID_ARG;
    }
    out->valid = false;

    if (!s_bus_ready) {
        return ESP_ERR_INVALID_STATE;
    }

    /* Trigger measurement: 0xAC, 0x33, 0x00 */
    const uint8_t cmd[3] = { 0xAC, 0x33, 0x00 };
    esp_err_t err = i2c_master_write_to_device(
        PANDA_EXP_I2C_PORT,
        PANDA_AHT30_I2C_ADDR,
        cmd, sizeof(cmd),
        pdMS_TO_TICKS(50)
    );
    if (err != ESP_OK) {
        return err;
    }

    /* Wait for conversion (~80 ms max per AHT30 datasheet) */
    vTaskDelay(pdMS_TO_TICKS(85));

    uint8_t raw[7] = {0};
    err = i2c_master_read_from_device(
        PANDA_EXP_I2C_PORT,
        PANDA_AHT30_I2C_ADDR,
        raw, sizeof(raw),
        pdMS_TO_TICKS(50)
    );
    if (err != ESP_OK) {
        return err;
    }

    /* Bit 7 of status byte is busy flag */
    if (raw[0] & 0x80) {
        return ESP_ERR_TIMEOUT;
    }

    /* Verify CRC-8 over first 6 bytes */
    uint8_t expected_crc = aht30_crc8(raw, 6);
    if (expected_crc != raw[6]) {
        ESP_LOGW(TAG, "AHT30 CRC mismatch (got 0x%02X, expected 0x%02X)", raw[6], expected_crc);
        return ESP_ERR_INVALID_CRC;
    }

    uint32_t raw_hum = ((uint32_t)raw[1] << 12) | ((uint32_t)raw[2] << 4) | ((uint32_t)raw[3] >> 4);
    uint32_t raw_tmp = (((uint32_t)raw[3] & 0x0F) << 16) | ((uint32_t)raw[4] << 8) | (uint32_t)raw[5];

    out->humidity_rh   = ((float)raw_hum * 100.0f) / 1048576.0f;
    out->temperature_c = ((float)raw_tmp * 200.0f) / 1048576.0f - 50.0f;
    out->valid = true;
    s_latest = *out;

    return ESP_OK;
}

void sensor_aht30_get_latest(aht30_reading_t *out)
{
    if (out) {
        *out = s_latest;
    }
}

size_t sensor_i2c_scan(uint8_t *addrs, size_t max_addrs)
{
    if (!s_bus_ready || !addrs || max_addrs == 0) {
        return 0;
    }

    size_t found = 0;
    for (uint8_t addr = 0x08; addr <= 0x77 && found < max_addrs; addr++) {
        i2c_cmd_handle_t cmd = i2c_cmd_link_create();
        i2c_master_start(cmd);
        i2c_master_write_byte(cmd, (uint8_t)((addr << 1) | I2C_MASTER_WRITE), true);
        i2c_master_stop(cmd);
        esp_err_t err = i2c_master_cmd_begin(PANDA_EXP_I2C_PORT, cmd, pdMS_TO_TICKS(20));
        i2c_cmd_link_delete(cmd);

        if (err == ESP_OK) {
            addrs[found++] = addr;
        }
    }
    return found;
}
