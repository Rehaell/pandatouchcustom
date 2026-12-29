#include "bambuddy_client.h"
#include "drivers/wifi_manager.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include "cJSON.h"
#include "esp_heap_caps.h"
#include "esp_http_client.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "nvs.h"

static const char *TAG = "bambuddy";
#define NVS_NS "bambuddy"
#define HTTP_BUF_MAX  (32 * 1024)
#define THUMB_BUF_MAX (384 * 1024)
#define MAX_MATCH_PRINTERS 8

typedef struct {
    int  id;
    char serial[24];
    char ip[24];
    char name[40];
} bambuddy_printer_ref_t;

static SemaphoreHandle_t      s_lock    = NULL;
static SemaphoreHandle_t      s_wake    = NULL;
static bambuddy_cfg_t         s_cfg     = {0};
static bambuddy_status_t      s_st      = {0};
static bambuddy_printer_ref_t s_prefs[MAX_MATCH_PRINTERS];
static int                    s_pref_cnt = 0;
static bool                   s_enabled = true;

static int j_int(const cJSON *obj, const char *k1, const char *k2, int def)
{
    const cJSON *v = cJSON_GetObjectItem(obj, k1);
    if (!v && k2) v = cJSON_GetObjectItem(obj, k2);
    if (!v) return def;
    if (cJSON_IsNumber(v)) return v->valueint;
    if (cJSON_IsString(v) && v->valuestring) return atoi(v->valuestring);
    return def;
}

static float j_flt(const cJSON *obj, const char *k1, const char *k2, float def)
{
    const cJSON *v = cJSON_GetObjectItem(obj, k1);
    if (!v && k2) v = cJSON_GetObjectItem(obj, k2);
    if (!v) return def;
    if (cJSON_IsNumber(v)) return (float)v->valuedouble;
    if (cJSON_IsString(v) && v->valuestring) return strtof(v->valuestring, NULL);
    return def;
}

static const char *j_str(const cJSON *obj, const char *k1, const char *k2, const char *def)
{
    const cJSON *v = cJSON_GetObjectItem(obj, k1);
    if (!v && k2) v = cJSON_GetObjectItem(obj, k2);
    if (cJSON_IsString(v) && v->valuestring && v->valuestring[0]) return v->valuestring;
    return def;
}

static void build_url(const char *host, const char *path, char *out, size_t out_sz)
{
    char base[80] = {0};
    if (strncmp(host, "http://", 7) == 0 || strncmp(host, "https://", 8) == 0) {
        strncpy(base, host, sizeof(base) - 1);
    } else if (strchr(host, ':') != NULL) {
        snprintf(base, sizeof(base), "http://%s", host);
    } else {
        snprintf(base, sizeof(base), "http://%s:8000", host);
    }
    /* Strip trailing slash */
    size_t blen = strlen(base);
    while (blen > 0 && base[blen - 1] == '/') {
        base[--blen] = '\0';
    }
    snprintf(out, out_sz, "%s%s", base, path);
}

static cJSON *http_get_json(const bambuddy_cfg_t *cfg, const char *path, int *out_code)
{
    char url[160];
    build_url(cfg->host, path, url, sizeof(url));

    esp_http_client_config_t hcfg = {
        .url = url,
        .timeout_ms = 4500,
        .skip_cert_common_name_check = true,
    };
    esp_http_client_handle_t cli = esp_http_client_init(&hcfg);
    if (!cli) return NULL;

    if (cfg->api_key[0] != '\0') {
        esp_http_client_set_header(cli, "X-API-Key", cfg->api_key);
    }
    esp_http_client_set_header(cli, "Accept", "application/json");

    esp_err_t err = esp_http_client_open(cli, 0);
    if (err != ESP_OK) {
        esp_http_client_cleanup(cli);
        if (out_code) *out_code = -1;
        return NULL;
    }

    int content_len = esp_http_client_fetch_headers(cli);
    int code = esp_http_client_get_status_code(cli);
    if (out_code) *out_code = code;

    if (code < 200 || code >= 300) {
        esp_http_client_close(cli);
        esp_http_client_cleanup(cli);
        return NULL;
    }

    size_t cap = (content_len > 0 && content_len < HTTP_BUF_MAX) ? (size_t)content_len + 1 : HTTP_BUF_MAX;
    char *buf = heap_caps_malloc(cap, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!buf) {
        esp_http_client_close(cli);
        esp_http_client_cleanup(cli);
        return NULL;
    }

    size_t total = 0;
    while (total < cap - 1) {
        int r = esp_http_client_read(cli, buf + total, (int)(cap - 1 - total));
        if (r <= 0) break;
        total += (size_t)r;
    }
    buf[total] = '\0';

    esp_http_client_close(cli);
    esp_http_client_cleanup(cli);

    cJSON *root = cJSON_Parse(buf);
    free(buf);
    return root;
}

static const cJSON *get_array_root(const cJSON *root)
{
    if (!root) return NULL;
    if (cJSON_IsArray(root)) return root;
    const cJSON *items = cJSON_GetObjectItem(root, "items");
    if (cJSON_IsArray(items)) return items;
    const cJSON *data = cJSON_GetObjectItem(root, "data");
    if (cJSON_IsArray(data)) return data;
    return NULL;
}

static void poll_bambuddy_once(void)
{
    bambuddy_cfg_t cfg;
    xSemaphoreTake(s_lock, portMAX_DELAY);
    cfg = s_cfg;
    xSemaphoreGive(s_lock);

    if (cfg.host[0] == '\0') {
        xSemaphoreTake(s_lock, portMAX_DELAY);
        memset(&s_st, 0, sizeof(s_st));
        s_st.configured = false;
        xSemaphoreGive(s_lock);
        return;
    }

    wifi_mgr_status_t wst;
    wifi_manager_get_status(&wst);
    if (wst.state != WIFI_STATE_CONNECTED) {
        return;
    }

    bambuddy_status_t next = {0};
    next.configured = true;

    int code = 0;
    /* 1. Printers */
    cJSON *jp = http_get_json(&cfg, "/api/v1/printers/", &code);
    if (!jp && code == 404) jp = http_get_json(&cfg, "/api/v1/printers", &code);
    next.last_http_code = code;

    if (!jp) {
        xSemaphoreTake(s_lock, portMAX_DELAY);
        s_st.configured     = true;
        s_st.online         = false;
        s_st.last_http_code = code;
        if (code == 401 || code == 403) {
            snprintf(s_st.error_msg, sizeof(s_st.error_msg), "Auth failed (HTTP %d) - check API key", code);
        } else if (code > 0) {
            snprintf(s_st.error_msg, sizeof(s_st.error_msg), "HTTP %d from %s", code, cfg.host);
        } else {
            snprintf(s_st.error_msg, sizeof(s_st.error_msg), "Cannot reach %s", cfg.host);
        }
        xSemaphoreGive(s_lock);
        return;
    }

    next.online = true;
    bambuddy_printer_ref_t next_refs[MAX_MATCH_PRINTERS];
    int next_ref_cnt = 0;
    memset(next_refs, 0, sizeof(next_refs));

    const cJSON *arr = get_array_root(jp);
    if (arr) {
        next.printer_count = cJSON_GetArraySize(arr);
        int idx = 0;
        const cJSON *it = NULL;
        cJSON_ArrayForEach(it, arr) {
            if (next_ref_cnt < MAX_MATCH_PRINTERS) {
                int pid = j_int(it, "id", "printer_id", -1);
                if (pid > 0) {
                    bambuddy_printer_ref_t *r = &next_refs[next_ref_cnt++];
                    r->id = pid;
                    strncpy(r->serial, j_str(it, "serial_number", "serial", ""), sizeof(r->serial) - 1);
                    strncpy(r->ip,     j_str(it, "ip_address", "ip", ""), sizeof(r->ip) - 1);
                    strncpy(r->name,   j_str(it, "name", "model", ""), sizeof(r->name) - 1);
                }
            }
            if (idx < BAMBUDDY_MAX_ITEMS) {
                strncpy(next.printers[idx].name, j_str(it, "name", "model", "Printer"), sizeof(next.printers[idx].name) - 1);
                const char *st = j_str(it, "state", "status", NULL);
                if (!st) {
                    const cJSON *en = cJSON_GetObjectItem(it, "is_active");
                    st = (cJSON_IsBool(en) && cJSON_IsTrue(en)) ? "Active" : "Ready";
                }
                strncpy(next.printers[idx].status, st, sizeof(next.printers[idx].status) - 1);
                idx++;
            }
        }
    }
    cJSON_Delete(jp);

    /* 2. Print Queue */
    cJSON *jq = http_get_json(&cfg, "/api/v1/queue/", &code);
    if (!jq && code == 404) jq = http_get_json(&cfg, "/api/v1/queue", &code);
    if (jq) {
        const cJSON *qarr = get_array_root(jq);
        if (qarr) {
            next.queue_count = cJSON_GetArraySize(qarr);
            int idx = 0;
            const cJSON *it = NULL;
            cJSON_ArrayForEach(it, qarr) {
                if (idx >= BAMBUDDY_MAX_ITEMS) break;
                strncpy(next.queue[idx].name, j_str(it, "print_name", "name", "Queued Job"), sizeof(next.queue[idx].name) - 1);
                strncpy(next.queue[idx].status, j_str(it, "status", "state", "pending"), sizeof(next.queue[idx].status) - 1);
                idx++;
            }
        }
        cJSON_Delete(jq);
    }

    /* 3. Recent Archives */
    cJSON *ja = http_get_json(&cfg, "/api/v1/archives/?limit=4", &code);
    if (!ja && code == 404) ja = http_get_json(&cfg, "/api/v1/archives?limit=4", &code);
    if (ja) {
        const cJSON *aarr = get_array_root(ja);
        if (aarr) {
            next.archive_count = cJSON_GetArraySize(aarr);
            int idx = 0;
            const cJSON *it = NULL;
            cJSON_ArrayForEach(it, aarr) {
                if (idx >= BAMBUDDY_MAX_ITEMS) break;
                strncpy(next.archives[idx].name, j_str(it, "print_name", "filename", "Print"), sizeof(next.archives[idx].name) - 1);
                strncpy(next.archives[idx].status, j_str(it, "status", "result", "done"), sizeof(next.archives[idx].status) - 1);
                idx++;
            }
        }
        cJSON_Delete(ja);
    }

    /* 4. Fleet Stats */
    cJSON *js = http_get_json(&cfg, "/api/v1/archives/stats", &code);
    if (!js) js = http_get_json(&cfg, "/api/v1/stats", &code);
    if (js) {
        next.total_prints     = j_int(js, "total_prints", "total_count", 0);
        next.success_prints   = j_int(js, "successful_prints", "completed_prints", 0);
        next.failed_prints    = j_int(js, "failed_prints", "failed_count", 0);
        next.total_hours      = j_flt(js, "total_print_time_hours", "total_hours", 0.0f);
        if (next.total_hours == 0.0f) {
            float secs = j_flt(js, "total_print_time_seconds", "total_time_seconds", 0.0f);
            if (secs > 0.0f) next.total_hours = secs / 3600.0f;
        }
        next.total_filament_g = j_flt(js, "total_filament_grams", "total_filament_used", 0.0f);
        cJSON_Delete(js);
    }

    xSemaphoreTake(s_lock, portMAX_DELAY);
    s_st = next;
    memcpy(s_prefs, next_refs, sizeof(s_prefs));
    s_pref_cnt = next_ref_cnt;
    xSemaphoreGive(s_lock);
    ESP_LOGI(TAG, "Bambuddy synced: %d printers, %d queued, %d total prints",
             next.printer_count, next.queue_count, next.total_prints);
}

static void bambuddy_task(void *arg)
{
    (void)arg;
    while (1) {
        poll_bambuddy_once();
        xSemaphoreTake(s_wake, pdMS_TO_TICKS(15000));
    }
}

esp_err_t bambuddy_client_init(void)
{
    memset(&s_cfg, 0, sizeof(s_cfg));
    memset(&s_st, 0, sizeof(s_st));
    s_enabled = true;

    nvs_handle_t nvs;
    if (nvs_open(NVS_NS, NVS_READONLY, &nvs) == ESP_OK) {
        uint8_t en = 1;
        if (nvs_get_u8(nvs, "enabled", &en) == ESP_OK) {
            s_enabled = (en != 0);
        }
        if (s_enabled) {
            size_t len = sizeof(s_cfg.host);
            nvs_get_str(nvs, "host", s_cfg.host, &len);
            len = sizeof(s_cfg.api_key);
            nvs_get_str(nvs, "api_key", s_cfg.api_key, &len);
        }
        nvs_close(nvs);
    }

    if (!s_enabled) {
        ESP_LOGI(TAG, "Bambuddy disabled in NVS — skipping task and memory allocation");
        return ESP_OK;
    }

    s_lock = xSemaphoreCreateMutex();
    s_wake = xSemaphoreCreateBinary();
    s_st.configured = (s_cfg.host[0] != '\0');
    xTaskCreatePinnedToCore(bambuddy_task, "bambuddy", 6144, NULL, 2, NULL, 0);
    return ESP_OK;
}

bool bambuddy_client_is_enabled(void)
{
    return s_enabled;
}

esp_err_t bambuddy_client_set_enabled(bool enabled)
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

esp_err_t bambuddy_client_set_config(const char *host, const char *api_key)
{
    if (!s_enabled || !s_lock) {
        return ESP_ERR_INVALID_STATE;
    }
    xSemaphoreTake(s_lock, portMAX_DELAY);
    memset(&s_cfg, 0, sizeof(s_cfg));
    if (host)    strncpy(s_cfg.host, host, sizeof(s_cfg.host) - 1);
    if (api_key) strncpy(s_cfg.api_key, api_key, sizeof(s_cfg.api_key) - 1);
    s_st.configured = (s_cfg.host[0] != '\0');
    s_st.online = false;
    s_st.error_msg[0] = '\0';
    xSemaphoreGive(s_lock);

    nvs_handle_t nvs;
    esp_err_t err = nvs_open(NVS_NS, NVS_READWRITE, &nvs);
    if (err == ESP_OK) {
        nvs_set_str(nvs, "host", s_cfg.host);
        nvs_set_str(nvs, "api_key", s_cfg.api_key);
        err = nvs_commit(nvs);
        nvs_close(nvs);
    }

    if (s_wake) xSemaphoreGive(s_wake);
    return err;
}

void bambuddy_client_get_config(bambuddy_cfg_t *out)
{
    if (!out || !s_lock) return;
    xSemaphoreTake(s_lock, portMAX_DELAY);
    *out = s_cfg;
    xSemaphoreGive(s_lock);
}

void bambuddy_client_refresh(void)
{
    if (s_wake) xSemaphoreGive(s_wake);
}

void bambuddy_client_get_status(bambuddy_status_t *out)
{
    if (!out || !s_lock) return;
    xSemaphoreTake(s_lock, portMAX_DELAY);
    *out = s_st;
    xSemaphoreGive(s_lock);
}

static int match_printer_refs(const bambuddy_printer_ref_t *refs, int cnt,
                              const char *serial, const char *ip, const char *name)
{
    if (cnt <= 0) return -1;
    if (serial && serial[0]) {
        for (int i = 0; i < cnt; i++) {
            if (refs[i].serial[0] && strcasecmp(refs[i].serial, serial) == 0) {
                return refs[i].id;
            }
        }
    }
    if (ip && ip[0]) {
        for (int i = 0; i < cnt; i++) {
            if (refs[i].ip[0] && strcmp(refs[i].ip, ip) == 0) {
                return refs[i].id;
            }
        }
    }
    if (name && name[0]) {
        for (int i = 0; i < cnt; i++) {
            if (refs[i].name[0] && strcasecmp(refs[i].name, name) == 0) {
                return refs[i].id;
            }
        }
    }
    if (cnt == 1) {
        return refs[0].id;
    }
    return -1;
}

int bambuddy_client_find_printer_id(const char *serial, const char *ip, const char *name)
{
    if (!s_enabled || !s_lock) return -1;
    xSemaphoreTake(s_lock, portMAX_DELAY);
    int id = match_printer_refs(s_prefs, s_pref_cnt, serial, ip, name);
    xSemaphoreGive(s_lock);
    return id;
}

esp_err_t bambuddy_client_fetch_thumbnail(const char *serial, const char *ip, const char *name,
                                          uint8_t **out_buf, size_t *out_len)
{
    if (!out_buf || !out_len) return ESP_ERR_INVALID_ARG;
    *out_buf = NULL;
    *out_len = 0;

    if (!s_enabled || !s_lock) return ESP_ERR_INVALID_STATE;

    bambuddy_cfg_t cfg;
    xSemaphoreTake(s_lock, portMAX_DELAY);
    cfg = s_cfg;
    int pid = match_printer_refs(s_prefs, s_pref_cnt, serial, ip, name);
    xSemaphoreGive(s_lock);

    if (cfg.host[0] == '\0') return ESP_ERR_INVALID_STATE;

    wifi_mgr_status_t wst;
    wifi_manager_get_status(&wst);
    if (wst.state != WIFI_STATE_CONNECTED) return ESP_ERR_INVALID_STATE;

    /* If printer list hasn't been synced yet, fetch it once to resolve printer ID */
    if (pid <= 0) {
        int code = 0;
        cJSON *jp = http_get_json(&cfg, "/api/v1/printers/", &code);
        if (!jp && code == 404) jp = http_get_json(&cfg, "/api/v1/printers", &code);
        if (jp) {
            bambuddy_printer_ref_t refs[MAX_MATCH_PRINTERS];
            int rcnt = 0;
            memset(refs, 0, sizeof(refs));
            const cJSON *arr = get_array_root(jp);
            const cJSON *it = NULL;
            cJSON_ArrayForEach(it, arr) {
                if (rcnt >= MAX_MATCH_PRINTERS) break;
                int id = j_int(it, "id", "printer_id", -1);
                if (id > 0) {
                    refs[rcnt].id = id;
                    strncpy(refs[rcnt].serial, j_str(it, "serial_number", "serial", ""), sizeof(refs[rcnt].serial) - 1);
                    strncpy(refs[rcnt].ip,     j_str(it, "ip_address", "ip", ""), sizeof(refs[rcnt].ip) - 1);
                    strncpy(refs[rcnt].name,   j_str(it, "name", "model", ""), sizeof(refs[rcnt].name) - 1);
                    rcnt++;
                }
            }
            cJSON_Delete(jp);
            if (rcnt > 0) {
                xSemaphoreTake(s_lock, portMAX_DELAY);
                memcpy(s_prefs, refs, sizeof(s_prefs));
                s_pref_cnt = rcnt;
                xSemaphoreGive(s_lock);
                pid = match_printer_refs(refs, rcnt, serial, ip, name);
            }
        }
    }

    if (pid <= 0) {
        ESP_LOGW(TAG, "No matching Bambuddy printer ID for serial=%s ip=%s",
                 serial ? serial : "", ip ? ip : "");
        return ESP_ERR_NOT_FOUND;
    }

    char path[64], url[192];
    snprintf(path, sizeof(path), "/api/v1/printers/%d/cover", pid);
    build_url(cfg.host, path, url, sizeof(url));

    esp_http_client_config_t hcfg = {
        .url = url,
        .timeout_ms = 5000,
        .skip_cert_common_name_check = true,
    };
    esp_http_client_handle_t cli = esp_http_client_init(&hcfg);
    if (!cli) return ESP_ERR_NO_MEM;

    if (cfg.api_key[0] != '\0') {
        esp_http_client_set_header(cli, "X-API-Key", cfg.api_key);
    }
    esp_http_client_set_header(cli, "Accept", "image/png, image/jpeg, */*");

    esp_err_t err = esp_http_client_open(cli, 0);
    if (err != ESP_OK) {
        esp_http_client_cleanup(cli);
        return err;
    }

    int content_len = esp_http_client_fetch_headers(cli);
    int code = esp_http_client_get_status_code(cli);
    if (code < 200 || code >= 300) {
        ESP_LOGW(TAG, "Bambuddy cover HTTP %d for %s", code, path);
        esp_http_client_close(cli);
        esp_http_client_cleanup(cli);
        return ESP_ERR_NOT_FOUND;
    }

    size_t cap = (content_len > 0 && content_len <= THUMB_BUF_MAX) ? (size_t)content_len : THUMB_BUF_MAX;
    uint8_t *buf = heap_caps_malloc(cap, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!buf) {
        esp_http_client_close(cli);
        esp_http_client_cleanup(cli);
        return ESP_ERR_NO_MEM;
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
    bool is_png  = (total >= 24 && memcmp(buf, png_sig, 8) == 0);
    bool is_jpeg = (total >= 16 && buf[0] == 0xFF && buf[1] == 0xD8);
    if (!is_png && !is_jpeg) {
        ESP_LOGW(TAG, "Bambuddy cover response is not PNG/JPEG (%u bytes)", (unsigned)total);
        free(buf);
        return ESP_ERR_INVALID_RESPONSE;
    }

    *out_buf = buf;
    *out_len = total;
    return ESP_OK;
}
