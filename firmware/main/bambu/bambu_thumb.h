#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "esp_err.h"
#include "bambu_types.h"

/**
 * Initialize the background Bambu live camera (port 6000) & FTPS .3mf thumbnail task.
 */
esp_err_t bambu_thumb_init(void);

/**
 * Request a fresh image from the active printer (refreshed on each new layer or force=true).
 */
void bambu_thumb_request(const bambu_printer_cfg_t *cfg, const char *subtask,
                         const char *gcode_file, int plate_idx, int layer_num, bool force);

/**
 * Clear the currently cached image.
 */
void bambu_thumb_clear(void);

/**
 * Query image readiness, format (JPEG vs PNG), loading state, monotonic version, and dimensions.
 */
void bambu_thumb_get_status(bool *ready, bool *loading, bool *is_jpeg, uint32_t *ver,
                            uint16_t *width, uint16_t *height);

/**
 * Copy the cached image bytes (JPEG or PNG) into a newly allocated buffer (caller must free).
 */
esp_err_t bambu_thumb_copy_image(uint8_t **out_buf, size_t *out_len, bool *out_is_jpeg);
