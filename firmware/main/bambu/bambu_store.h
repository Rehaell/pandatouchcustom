#pragma once

#include <stddef.h>
#include "esp_err.h"
#include "bambu_types.h"

/**
 * Load saved Bambu Lab printer profiles from NVS.
 */
esp_err_t bambu_store_init(void);

/**
 * Get a printer profile by slot index (0..BAMBU_MAX_PRINTERS-1).
 */
bool bambu_store_get(size_t idx, bambu_printer_cfg_t *out);

/**
 * Save a printer profile to slot index (0..BAMBU_MAX_PRINTERS-1) and persist to NVS.
 */
esp_err_t bambu_store_set(size_t idx, const bambu_printer_cfg_t *cfg);

/**
 * Clear a printer slot.
 */
esp_err_t bambu_store_clear(size_t idx);

/**
 * Get/Set the currently active printer slot index.
 */
size_t bambu_store_get_active_index(void);
esp_err_t bambu_store_set_active_index(size_t idx);

/**
 * Convenience: get the active printer configuration. Returns false if unconfigured.
 */
bool bambu_store_get_active(bambu_printer_cfg_t *out);
