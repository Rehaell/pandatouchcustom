#pragma once

#include <stddef.h>
#include "esp_err.h"
#include "bambu_types.h"

/**
 * Start background SSDP listener on 239.255.255.250:2021 to auto-discover
 * Bambu Lab printers on the local network.
 */
esp_err_t bambu_discovery_start(void);

/**
 * Copy discovered printers into `out` (up to `max_count`) and return count.
 */
size_t bambu_discovery_get(bambu_discovered_t *out, size_t max_count);

/**
 * Clear the discovered printers cache.
 */
void bambu_discovery_clear(void);
