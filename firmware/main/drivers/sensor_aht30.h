#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "esp_err.h"

typedef struct {
    bool  valid;
    float temperature_c;
    float humidity_rh;
} aht30_reading_t;

/**
 * Initialize I2C1 expansion bus (GPIO3 SCL, GPIO4 SDA) for Panda Sense (AHT30).
 */
esp_err_t sensor_aht30_init(void);

/**
 * Trigger and read a single temperature/humidity measurement from AHT30 (0x38).
 * Returns ESP_OK if a valid CRC-verified reading was obtained.
 */
esp_err_t sensor_aht30_read(aht30_reading_t *out);

/**
 * Get the most recent cached reading without performing an I2C transaction.
 */
void sensor_aht30_get_latest(aht30_reading_t *out);

/**
 * Scan the expansion I2C1 bus (addresses 0x08..0x77).
 * Writes discovered 7-bit addresses into `addrs` and returns the count found.
 */
size_t sensor_i2c_scan(uint8_t *addrs, size_t max_addrs);
