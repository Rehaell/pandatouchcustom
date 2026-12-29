#include "bambu_store.h"

#include <stdio.h>
#include <string.h>
#include "esp_log.h"
#include "nvs.h"

static const char *TAG = "bambu_store";
#define NVS_NS "bambu_cfg"

static bambu_printer_cfg_t s_printers[BAMBU_MAX_PRINTERS];
static size_t s_active_idx = 0;

static void make_key(char *out, size_t out_sz, size_t idx, const char *suffix)
{
    snprintf(out, out_sz, "p%u_%s", (unsigned)idx, suffix);
}

esp_err_t bambu_store_init(void)
{
    memset(s_printers, 0, sizeof(s_printers));
    s_active_idx = 0;

    nvs_handle_t nvs;
    if (nvs_open(NVS_NS, NVS_READONLY, &nvs) != ESP_OK) {
        ESP_LOGI(TAG, "No saved Bambu printers in NVS yet");
        return ESP_OK;
    }

    uint8_t active = 0;
    if (nvs_get_u8(nvs, "active", &active) == ESP_OK && active < BAMBU_MAX_PRINTERS) {
        s_active_idx = active;
    }

    for (size_t i = 0; i < BAMBU_MAX_PRINTERS; i++) {
        char k[16];
        size_t len;

        len = sizeof(s_printers[i].ip);
        make_key(k, sizeof(k), i, "ip");
        if (nvs_get_str(nvs, k, s_printers[i].ip, &len) != ESP_OK || s_printers[i].ip[0] == '\0') {
            continue;
        }

        len = sizeof(s_printers[i].name);
        make_key(k, sizeof(k), i, "name");
        nvs_get_str(nvs, k, s_printers[i].name, &len);

        len = sizeof(s_printers[i].serial);
        make_key(k, sizeof(k), i, "ser");
        nvs_get_str(nvs, k, s_printers[i].serial, &len);

        len = sizeof(s_printers[i].access_code);
        make_key(k, sizeof(k), i, "code");
        nvs_get_str(nvs, k, s_printers[i].access_code, &len);

        s_printers[i].configured = (s_printers[i].ip[0] != '\0' && s_printers[i].serial[0] != '\0');
        if (s_printers[i].configured) {
            ESP_LOGI(TAG, "Loaded printer[%u]: %s (%s, SN=%s)",
                     (unsigned)i, s_printers[i].name, s_printers[i].ip, s_printers[i].serial);
        }
    }

    nvs_close(nvs);
    return ESP_OK;
}

bool bambu_store_get(size_t idx, bambu_printer_cfg_t *out)
{
    if (idx >= BAMBU_MAX_PRINTERS || !out) {
        return false;
    }
    *out = s_printers[idx];
    return s_printers[idx].configured;
}

esp_err_t bambu_store_set(size_t idx, const bambu_printer_cfg_t *cfg)
{
    if (idx >= BAMBU_MAX_PRINTERS || !cfg) {
        return ESP_ERR_INVALID_ARG;
    }

    s_printers[idx] = *cfg;
    s_printers[idx].configured = (cfg->ip[0] != '\0' && cfg->serial[0] != '\0');
    if (s_printers[idx].name[0] == '\0') {
        snprintf(s_printers[idx].name, sizeof(s_printers[idx].name), "Printer %u", (unsigned)(idx + 1));
    }

    nvs_handle_t nvs;
    esp_err_t err = nvs_open(NVS_NS, NVS_READWRITE, &nvs);
    if (err != ESP_OK) {
        return err;
    }

    char k[16];
    make_key(k, sizeof(k), idx, "name"); nvs_set_str(nvs, k, s_printers[idx].name);
    make_key(k, sizeof(k), idx, "ip");   nvs_set_str(nvs, k, s_printers[idx].ip);
    make_key(k, sizeof(k), idx, "ser");  nvs_set_str(nvs, k, s_printers[idx].serial);
    make_key(k, sizeof(k), idx, "code"); nvs_set_str(nvs, k, s_printers[idx].access_code);
    err = nvs_commit(nvs);
    nvs_close(nvs);

    ESP_LOGI(TAG, "Saved printer[%u]: %s (%s)", (unsigned)idx, s_printers[idx].name, s_printers[idx].ip);
    return err;
}

esp_err_t bambu_store_clear(size_t idx)
{
    if (idx >= BAMBU_MAX_PRINTERS) {
        return ESP_ERR_INVALID_ARG;
    }
    memset(&s_printers[idx], 0, sizeof(s_printers[idx]));

    nvs_handle_t nvs;
    esp_err_t err = nvs_open(NVS_NS, NVS_READWRITE, &nvs);
    if (err != ESP_OK) {
        return err;
    }
    char k[16];
    make_key(k, sizeof(k), idx, "name"); nvs_erase_key(nvs, k);
    make_key(k, sizeof(k), idx, "ip");   nvs_erase_key(nvs, k);
    make_key(k, sizeof(k), idx, "ser");  nvs_erase_key(nvs, k);
    make_key(k, sizeof(k), idx, "code"); nvs_erase_key(nvs, k);
    err = nvs_commit(nvs);
    nvs_close(nvs);
    return err;
}

size_t bambu_store_get_active_index(void)
{
    return s_active_idx;
}

esp_err_t bambu_store_set_active_index(size_t idx)
{
    if (idx >= BAMBU_MAX_PRINTERS) {
        return ESP_ERR_INVALID_ARG;
    }
    s_active_idx = idx;

    nvs_handle_t nvs;
    esp_err_t err = nvs_open(NVS_NS, NVS_READWRITE, &nvs);
    if (err == ESP_OK) {
        nvs_set_u8(nvs, "active", (uint8_t)idx);
        nvs_commit(nvs);
        nvs_close(nvs);
    }
    return err;
}

bool bambu_store_get_active(bambu_printer_cfg_t *out)
{
    return bambu_store_get(s_active_idx, out);
}
