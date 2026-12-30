#include "cam_snaps.h"
#include "drivers/wifi_manager.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "esp_heap_caps.h"
#include "esp_http_client.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "nvs.h"

static const char *TAG = "cam_snaps";
#define NVS_NS         "camsnaps"
#define SNAP_IMG_MAX   (512 * 1024)

static SemaphoreHandle_t  s_lock    = NULL;
static SemaphoreHandle_t  s_wake    = NULL;
static cam_snaps_cfg_t    s_cfg     = { .interval_sec = 5 };
static cam_snaps_status_t s_st      = {0};
static uint8_t           *s_img_buf = NULL;
static size_t             s_img_len = 0;
static bool               s_enabled = false;

static uint32_t rd32be(const uint8_t *p)
{
    return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) | ((uint32_t)p[2] << 8) | (uint32_t)p[3];
}

static bool parse_jpeg_dimensions(const uint8_t *buf, size_t len, uint16_t *w, uint16_t *h)
{
    if (len < 4 || buf[0] != 0xFF || buf[1] != 0xD8) return false;
    size_t i = 2;
    while (i + 9 < len) {
        if (buf[i] != 0xFF) { i++; continue; }
        while (i < len && buf[i] == 0xFF) i++;
        if (i >= len) break;
        uint8_t marker = buf[i++];
        if (marker == 0xD9 || marker == 0xDA) break;
        if (i + 2 > len) break;
        uint16_t seg_len = ((uint16_t)buf[i] << 8) | buf[i + 1];
        if (seg_len < 2 || i + seg_len > len) break;
        if ((marker >= 0xC0 && marker <= 0xC3) || (marker >= 0xC5 && marker <= 0xC7) ||
            (marker >= 0xC9 && marker <= 0xCB) || (marker >= 0xCD && marker <= 0xCF)) {
            if (i + 7 < len) {
                *h = ((uint16_t)buf[i + 3] << 8) | buf[i + 4];
                *w = ((uint16_t)buf[i + 5] << 8) | buf[i + 6];
                return (*w > 0 && *h > 0);
            }
        }
        i += seg_len;
    }
    return false;
}

static void fetch_snap_once(void)
{
    cam_snaps_cfg_t cfg;
    xSemaphoreTake(s_lock, portMAX_DELAY);
    cfg = s_cfg;
    xSemaphoreGive(s_lock);

    if (cfg.url[0] == '\0') {
        xSemaphoreTake(s_lock, portMAX_DELAY);
        free(s_img_buf);
        s_img_buf = NULL;
        s_img_len = 0;
        memset(&s_st, 0, sizeof(s_st));
        xSemaphoreGive(s_lock);
        return;
    }

    wifi_mgr_status_t wst;
    wifi_manager_get_status(&wst);
    if (wst.state != WIFI_STATE_CONNECTED) {
        return;
    }

    char full_url[CAM_SNAPS_URL_MAX + 12];
    if (strncmp(cfg.url, "http://", 7) == 0 || strncmp(cfg.url, "https://", 8) == 0) {
        snprintf(full_url, sizeof(full_url), "%s", cfg.url);
    } else {
        snprintf(full_url, sizeof(full_url), "http://%s", cfg.url);
    }

    esp_http_client_config_t hcfg = {
        .url = full_url,
        .timeout_ms = 5000,
        .skip_cert_common_name_check = true,
        .disable_auto_redirect = false,
        .max_redirection_count = 3,
    };
    esp_http_client_handle_t cli = esp_http_client_init(&hcfg);
    if (!cli) return;

    esp_http_client_set_header(cli, "Accept", "image/jpeg, image/png, */*");

    esp_err_t err = esp_http_client_open(cli, 0);
    if (err != ESP_OK) {
        esp_http_client_cleanup(cli);
        xSemaphoreTake(s_lock, portMAX_DELAY);
        s_st.configured     = true;
        s_st.online         = false;
        s_st.last_http_code = -1;
        snprintf(s_st.error_msg, sizeof(s_st.error_msg), "Cannot reach snapshot URL");
        xSemaphoreGive(s_lock);
        return;
    }

    int content_len = esp_http_client_fetch_headers(cli);
    int code = esp_http_client_get_status_code(cli);
    if (code < 200 || code >= 300) {
        esp_http_client_close(cli);
        esp_http_client_cleanup(cli);
        xSemaphoreTake(s_lock, portMAX_DELAY);
        s_st.configured     = true;
        s_st.online         = false;
        s_st.last_http_code = code;
        snprintf(s_st.error_msg, sizeof(s_st.error_msg), "HTTP %d from camera", code);
        xSemaphoreGive(s_lock);
        return;
    }

    size_t cap = (content_len > 0 && content_len <= SNAP_IMG_MAX) ? (size_t)content_len : SNAP_IMG_MAX;
    uint8_t *buf = heap_caps_malloc(cap, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!buf) {
        esp_http_client_close(cli);
        esp_http_client_cleanup(cli);
        return;
    }

    size_t total = 0;
    while (total < cap) {
        int r = esp_http_client_read(cli, (char *)buf + total, (int)(cap - total));
        if (r <= 0) break;
        total += (size_t)r;
    }
    esp_http_client_close(cli);
    esp_http_client_cleanup(cli);

    const uint8_t png_sig[8] = { 0x89, 'P', 'N', 'G', 0x0D, 0x0A, 0x1A, 0x0A };
    uint16_t w = 0, h = 0;
    bool is_jpeg = false;
    bool valid = false;

    if (total >= 24 && memcmp(buf, png_sig, 8) == 0) {
        w = (uint16_t)rd32be(buf + 16);
        h = (uint16_t)rd32be(buf + 20);
        is_jpeg = false;
        valid = (w > 0 && h > 0);
    } else if (parse_jpeg_dimensions(buf, total, &w, &h)) {
        is_jpeg = true;
        valid = true;
    }

    if (!valid) {
        free(buf);
        xSemaphoreTake(s_lock, portMAX_DELAY);
        s_st.configured     = true;
        s_st.online         = false;
        s_st.last_http_code = code;
        snprintf(s_st.error_msg, sizeof(s_st.error_msg), "Response is not a valid JPEG/PNG");
        xSemaphoreGive(s_lock);
        return;
    }

    xSemaphoreTake(s_lock, portMAX_DELAY);
    free(s_img_buf);
    s_img_buf           = buf;
    s_img_len           = total;
    s_st.configured     = true;
    s_st.online         = true;
    s_st.ready          = true;
    s_st.is_jpeg        = is_jpeg;
    s_st.width          = w;
    s_st.height         = h;
    s_st.last_http_code = code;
    s_st.error_msg[0]   = '\0';
    s_st.ver++;
    xSemaphoreGive(s_lock);
}

static void cam_snaps_task(void *arg)
{
    (void)arg;
    while (1) {
        fetch_snap_once();
        uint16_t iv = 5;
        xSemaphoreTake(s_lock, portMAX_DELAY);
        iv = s_cfg.interval_sec;
        xSemaphoreGive(s_lock);
        if (iv < 2) iv = 2;
        if (iv > 60) iv = 60;
        xSemaphoreTake(s_wake, pdMS_TO_TICKS((uint32_t)iv * 1000U));
    }
}

esp_err_t cam_snaps_init(void)
{
    memset(&s_cfg, 0, sizeof(s_cfg));
    s_cfg.interval_sec = 5;
    memset(&s_st, 0, sizeof(s_st));
    s_enabled = false;

    nvs_handle_t nvs;
    if (nvs_open(NVS_NS, NVS_READONLY, &nvs) == ESP_OK) {
        uint8_t en = 0;
        if (nvs_get_u8(nvs, "enabled", &en) == ESP_OK) {
            s_enabled = (en != 0);
        }
        if (s_enabled) {
            size_t len = sizeof(s_cfg.url);
            nvs_get_str(nvs, "url", s_cfg.url, &len);
            uint16_t iv = 5;
            if (nvs_get_u16(nvs, "interval", &iv) == ESP_OK && iv >= 2 && iv <= 60) {
                s_cfg.interval_sec = iv;
            }
        }
        nvs_close(nvs);
    }

    if (!s_enabled) {
        ESP_LOGI(TAG, "Cam Snaps disabled in NVS — skipping task and memory allocation");
        return ESP_OK;
    }

    s_lock = xSemaphoreCreateMutex();
    s_wake = xSemaphoreCreateBinary();
    s_st.configured = (s_cfg.url[0] != '\0');
    xTaskCreatePinnedToCore(cam_snaps_task, "cam_snaps", 6144, NULL, 2, NULL, 0);
    return ESP_OK;
}

bool cam_snaps_is_enabled(void)
{
    return s_enabled;
}

esp_err_t cam_snaps_set_enabled(bool enabled)
{
    s_enabled = enabled;
    nvs_handle_t nvs;
    esp_err_t err = nvs_open(NVS_NS, NVS_READWRITE, &nvs);
    if (err == ESP_OK) {
        nvs_set_u8(nvs, "enabled", enabled ? 1 : 0);
        err = nvs_commit(nvs);
        nvs_close(nvs);
    }
    return err;
}

esp_err_t cam_snaps_set_config(const char *url, uint16_t interval_sec)
{
    if (!s_enabled || !s_lock) return ESP_ERR_INVALID_STATE;
    if (interval_sec < 2) interval_sec = 2;
    if (interval_sec > 60) interval_sec = 60;

    char clean[CAM_SNAPS_URL_MAX] = {0};
    if (url) {
        while (*url && isspace((unsigned char)*url)) url++;
        strncpy(clean, url, sizeof(clean) - 1);
        size_t len = strlen(clean);
        while (len > 0 && isspace((unsigned char)clean[len - 1])) {
            clean[--len] = '\0';
        }
    }

    xSemaphoreTake(s_lock, portMAX_DELAY);
    strncpy(s_cfg.url, clean, sizeof(s_cfg.url) - 1);
    s_cfg.url[sizeof(s_cfg.url) - 1] = '\0';
    s_cfg.interval_sec = interval_sec;
    if (s_cfg.url[0] == '\0') {
        free(s_img_buf);
        s_img_buf = NULL;
        s_img_len = 0;
        memset(&s_st, 0, sizeof(s_st));
    } else {
        s_st.configured = true;
        s_st.online = false;
        s_st.error_msg[0] = '\0';
    }
    xSemaphoreGive(s_lock);

    nvs_handle_t nvs;
    esp_err_t err = nvs_open(NVS_NS, NVS_READWRITE, &nvs);
    if (err == ESP_OK) {
        nvs_set_str(nvs, "url", s_cfg.url);
        nvs_set_u16(nvs, "interval", s_cfg.interval_sec);
        err = nvs_commit(nvs);
        nvs_close(nvs);
    }

    if (s_wake) xSemaphoreGive(s_wake);
    return err;
}

void cam_snaps_get_config(cam_snaps_cfg_t *out)
{
    if (!out || !s_lock) return;
    xSemaphoreTake(s_lock, portMAX_DELAY);
    *out = s_cfg;
    xSemaphoreGive(s_lock);
}

void cam_snaps_refresh(void)
{
    if (s_wake) xSemaphoreGive(s_wake);
}

void cam_snaps_get_status(cam_snaps_status_t *out)
{
    if (!out) return;
    if (!s_lock) {
        memset(out, 0, sizeof(*out));
        return;
    }
    xSemaphoreTake(s_lock, portMAX_DELAY);
    *out = s_st;
    xSemaphoreGive(s_lock);
}

esp_err_t cam_snaps_copy_image(uint8_t **out_buf, size_t *out_len, bool *out_is_jpeg)
{
    if (!s_lock || !out_buf || !out_len) return ESP_ERR_INVALID_ARG;
    *out_buf = NULL;
    *out_len = 0;
    if (out_is_jpeg) *out_is_jpeg = false;

    xSemaphoreTake(s_lock, portMAX_DELAY);
    if (!s_img_buf || s_img_len == 0) {
        xSemaphoreGive(s_lock);
        return ESP_ERR_NOT_FOUND;
    }
    uint8_t *copy = heap_caps_malloc(s_img_len, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!copy) {
        xSemaphoreGive(s_lock);
        return ESP_ERR_NO_MEM;
    }
    memcpy(copy, s_img_buf, s_img_len);
    *out_buf = copy;
    *out_len = s_img_len;
    if (out_is_jpeg) *out_is_jpeg = s_st.is_jpeg;
    xSemaphoreGive(s_lock);
    return ESP_OK;
}
