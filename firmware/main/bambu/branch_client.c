#include "branch_client.h"
#include "drivers/wifi_manager.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "cJSON.h"
#include "esp_heap_caps.h"
#include "esp_http_client.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "nvs.h"

static const char *TAG = "branch";
#define NVS_NS       "branch"
#define HTTP_BUF_MAX (8 * 1024)

typedef struct {
    bool    is_all;
    bool    is_24v;
    uint8_t port_id; /* 1..5 when !is_all */
    bool    on;
} branch_cmd_t;

static SemaphoreHandle_t s_lock    = NULL;
static SemaphoreHandle_t s_wake    = NULL;
static QueueHandle_t     s_cmd_q   = NULL;
static branch_cfg_t      s_cfg     = {0};
static branch_status_t   s_st      = {0};
static bool              s_enabled = false;
/* ESPHome web_server URL slug styles:
 * -1 = auto-detect
 *  0 = ESPHome str_sanitize(str_snake_case(name)): 5v-out_1__type-c_, 24v-out_1__mx3_0_
 *  1 = ESPHome v3 URL-encoded display name:        5V-OUT%201%20%28Type-C%29
 *  2 = Entity id:                                  usb_out_1, mx24v_out_1
 *  3 = Collapsed snake_case:                       5v_out_1_type_c, 24v_out_1_mx3_0
 */
static int s_esphome_slug_style = -1;

static void build_url(const char *host, const char *path, char *out, size_t out_sz)
{
    char base[80] = {0};
    if (strncmp(host, "http://", 7) == 0 || strncmp(host, "https://", 8) == 0) {
        strncpy(base, host, sizeof(base) - 1);
    } else {
        snprintf(base, sizeof(base), "http://%s", host);
    }
    size_t blen = strlen(base);
    while (blen > 0 && base[blen - 1] == '/') {
        base[--blen] = '\0';
    }
    snprintf(out, out_sz, "%s%s", base, path);
}

static cJSON *http_request_json(const branch_cfg_t *cfg, esp_http_client_method_t method,
                                const char *path, const char *body, int *out_code)
{
    char url[224];
    build_url(cfg->host, path, url, sizeof(url));

    esp_http_client_config_t hcfg = {
        .url = url,
        .method = method,
        .timeout_ms = 3500,
        .skip_cert_common_name_check = true,
    };
    esp_http_client_handle_t cli = esp_http_client_init(&hcfg);
    if (!cli) return NULL;

    if (body) {
        esp_http_client_set_header(cli, "Content-Type", "application/json");
    }
    esp_http_client_set_header(cli, "Accept", "application/json");

    int body_len = body ? (int)strlen(body) : 0;
    esp_err_t err = esp_http_client_open(cli, body_len);
    if (err != ESP_OK) {
        esp_http_client_cleanup(cli);
        if (out_code) *out_code = -1;
        return NULL;
    }

    if (body_len > 0) {
        int w = esp_http_client_write(cli, body, body_len);
        if (w < body_len) {
            esp_http_client_close(cli);
            esp_http_client_cleanup(cli);
            if (out_code) *out_code = -1;
            return NULL;
        }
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

    if (total == 0) {
        free(buf);
        return cJSON_CreateObject();
    }
    cJSON *root = cJSON_Parse(buf);
    free(buf);
    return root ? root : cJSON_CreateObject();
}

/* ---------------- ESPHome URL helpers ---------------- */
static void esphome_switch_path(int style, bool is_24v, int id, const char *action,
                                char *out, size_t out_sz)
{
    const char *act = action ? action : "";
    switch (style) {
        case 0: /* str_sanitize(str_snake_case(name)) */
            if (!is_24v) {
                if (id == 5) snprintf(out, out_sz, "/switch/5v-out_5__type-c_5a_%s", act);
                else         snprintf(out, out_sz, "/switch/5v-out_%d__type-c_%s", id, act);
            } else {
                snprintf(out, out_sz, "/switch/24v-out_%d__mx3_0_%s", id, act);
            }
            break;
        case 1: /* ESPHome v3 URL-encoded display name */
            if (!is_24v) {
                if (id == 5) snprintf(out, out_sz, "/switch/5V-OUT%%205%%20%%28Type-C%%205A%%29%s", act);
                else         snprintf(out, out_sz, "/switch/5V-OUT%%20%d%%20%%28Type-C%%29%s", id, act);
            } else {
                snprintf(out, out_sz, "/switch/24V-OUT%%20%d%%20%%28MX3.0%%29%s", id, act);
            }
            break;
        case 2: /* Entity id */
            snprintf(out, out_sz, "/switch/%s_out_%d%s", is_24v ? "mx24v" : "usb", id, act);
            break;
        default: /* Collapsed snake_case */
            if (!is_24v) {
                if (id == 5) snprintf(out, out_sz, "/switch/5v_out_5_type_c_5a%s", act);
                else         snprintf(out, out_sz, "/switch/5v_out_%d_type_c%s", id, act);
            } else {
                snprintf(out, out_sz, "/switch/24v_out_%d_mx3_0%s", id, act);
            }
            break;
    }
}

static void esphome_fault_path(int style, bool is_24v, int id, char *out, size_t out_sz)
{
    switch (style) {
        case 0:
            snprintf(out, out_sz, "/binary_sensor/%s-out_%d_fault", is_24v ? "24v" : "5v", id);
            break;
        case 1:
            snprintf(out, out_sz, "/binary_sensor/%s-OUT%%20%d%%20Fault", is_24v ? "24V" : "5V", id);
            break;
        case 2:
            snprintf(out, out_sz, "/binary_sensor/%s_fault_%d", is_24v ? "mx24v" : "usb", id);
            break;
        default:
            snprintf(out, out_sz, "/binary_sensor/%s_out_%d_fault", is_24v ? "24v" : "5v", id);
            break;
    }
}

static void esphome_all_path(int style, bool is_24v, const char *action, char *out, size_t out_sz)
{
    const char *act = action ? action : "";
    if (style == 1) {
        snprintf(out, out_sz, "/switch/All%%20%s%%20Outputs%s", is_24v ? "24V" : "5V", act);
    } else {
        snprintf(out, out_sz, "/switch/all_%s_outputs%s", is_24v ? "24v" : "5v", act);
    }
}

static bool esphome_json_bool(const cJSON *j)
{
    if (!j) return false;
    const cJSON *v = cJSON_GetObjectItem(j, "value");
    if (cJSON_IsBool(v)) return cJSON_IsTrue(v);
    const cJSON *s = cJSON_GetObjectItem(j, "state");
    if (cJSON_IsString(s) && s->valuestring) {
        return (strcmp(s->valuestring, "ON") == 0 || strcmp(s->valuestring, "true") == 0);
    }
    return false;
}

static void poll_direct(const branch_cfg_t *cfg)
{
    int code = 0;
    cJSON *root = http_request_json(cfg, HTTP_METHOD_GET, "/api/status", NULL, &code);
    if (!root) {
        xSemaphoreTake(s_lock, portMAX_DELAY);
        s_st.configured     = true;
        s_st.online         = false;
        s_st.last_http_code = code;
        if (code == 404) {
            snprintf(s_st.error_msg, sizeof(s_st.error_msg), "HTTP 404 (/api/status) - try ESPHome mode?");
        } else if (code > 0) {
            snprintf(s_st.error_msg, sizeof(s_st.error_msg), "HTTP %d from %s", code, cfg->host);
        } else {
            snprintf(s_st.error_msg, sizeof(s_st.error_msg), "Cannot reach %s", cfg->host);
        }
        xSemaphoreGive(s_lock);
        return;
    }

    uint8_t u_on = 0, u_err = 0, m_on = 0, m_err = 0;
    const cJSON *ctrl = cJSON_GetObjectItem(root, "control");
    if (!cJSON_IsObject(ctrl)) {
        cJSON_Delete(root);
        xSemaphoreTake(s_lock, portMAX_DELAY);
        s_st.configured     = true;
        s_st.online         = false;
        s_st.last_http_code = code;
        snprintf(s_st.error_msg, sizeof(s_st.error_msg), "Invalid /api/status JSON from %s", cfg->host);
        xSemaphoreGive(s_lock);
        return;
    }

    const cJSON *uarr = cJSON_GetObjectItem(ctrl, "usb");
    const cJSON *it = NULL;
    cJSON_ArrayForEach(it, uarr) {
        const cJSON *jid = cJSON_GetObjectItem(it, "id");
        const cJSON *jon = cJSON_GetObjectItem(it, "on");
        const cJSON *jer = cJSON_GetObjectItem(it, "err");
        int id = cJSON_IsNumber(jid) ? jid->valueint : 0;
        if (id >= 1 && id <= BRANCH_PORT_COUNT) {
            if (cJSON_IsNumber(jon) && jon->valueint) u_on  |= (uint8_t)(1U << (id - 1));
            if (cJSON_IsNumber(jer) && jer->valueint) u_err |= (uint8_t)(1U << (id - 1));
        }
    }
    const cJSON *marr = cJSON_GetObjectItem(ctrl, "mx24v");
    cJSON_ArrayForEach(it, marr) {
        const cJSON *jid = cJSON_GetObjectItem(it, "id");
        const cJSON *jon = cJSON_GetObjectItem(it, "on");
        const cJSON *jer = cJSON_GetObjectItem(it, "err");
        int id = cJSON_IsNumber(jid) ? jid->valueint : 0;
        if (id >= 1 && id <= BRANCH_PORT_COUNT) {
            if (cJSON_IsNumber(jon) && jon->valueint) m_on  |= (uint8_t)(1U << (id - 1));
            if (cJSON_IsNumber(jer) && jer->valueint) m_err |= (uint8_t)(1U << (id - 1));
        }
    }
    cJSON_Delete(root);

    xSemaphoreTake(s_lock, portMAX_DELAY);
    s_st.configured     = true;
    s_st.online         = true;
    s_st.last_http_code = code;
    s_st.error_msg[0]   = '\0';
    s_st.usb_on_mask    = u_on;
    s_st.usb_err_mask   = u_err;
    s_st.mx24v_on_mask  = m_on;
    s_st.mx24v_err_mask = m_err;
    xSemaphoreGive(s_lock);
}

static void poll_esphome(const branch_cfg_t *cfg)
{
    int code = 0;
    char path[128];

    /* Auto-detect ESPHome web_server URL slug style across all 4 conventions */
    if (s_esphome_slug_style < 0) {
        for (int st = 0; st < 4; st++) {
            esphome_switch_path(st, false, 1, NULL, path, sizeof(path));
            cJSON *probe = http_request_json(cfg, HTTP_METHOD_GET, path, NULL, &code);
            if (probe) {
                /* Verify it's actually ESPHome JSON (has "id" or "state" or "value") */
                bool looks_esphome = (cJSON_GetObjectItem(probe, "state") != NULL ||
                                      cJSON_GetObjectItem(probe, "value") != NULL ||
                                      cJSON_GetObjectItem(probe, "id") != NULL);
                cJSON_Delete(probe);
                if (looks_esphome) {
                    s_esphome_slug_style = st;
                    ESP_LOGI(TAG, "Detected ESPHome URL style %d (%s)", st, path);
                    break;
                }
            }
            if (code < 0) {
                /* Host unreachable, no need to probe remaining styles */
                break;
            }
        }
        if (s_esphome_slug_style < 0) {
            xSemaphoreTake(s_lock, portMAX_DELAY);
            s_st.configured     = true;
            s_st.online         = false;
            s_st.last_http_code = code;
            if (code == 404) {
                snprintf(s_st.error_msg, sizeof(s_st.error_msg), "ESPHome entity 404 - try Direct mode?");
            } else if (code > 0) {
                snprintf(s_st.error_msg, sizeof(s_st.error_msg), "ESPHome HTTP %d from %s", code, cfg->host);
            } else {
                snprintf(s_st.error_msg, sizeof(s_st.error_msg), "Cannot reach ESPHome %s", cfg->host);
            }
            xSemaphoreGive(s_lock);
            return;
        }
    }

    uint8_t u_on = 0, u_err = 0, m_on = 0, m_err = 0;
    bool any_ok = false;

    for (int i = 1; i <= BRANCH_PORT_COUNT; i++) {
        esphome_switch_path(s_esphome_slug_style, false, i, NULL, path, sizeof(path));
        cJSON *j = http_request_json(cfg, HTTP_METHOD_GET, path, NULL, &code);
        if (j) {
            any_ok = true;
            if (esphome_json_bool(j)) u_on |= (uint8_t)(1U << (i - 1));
            cJSON_Delete(j);
        }
        esphome_switch_path(s_esphome_slug_style, true, i, NULL, path, sizeof(path));
        j = http_request_json(cfg, HTTP_METHOD_GET, path, NULL, &code);
        if (j) {
            any_ok = true;
            if (esphome_json_bool(j)) m_on |= (uint8_t)(1U << (i - 1));
            cJSON_Delete(j);
        }
    }

    if (!any_ok) {
        s_esphome_slug_style = -1; /* Re-probe next time in case firmware changed */
        xSemaphoreTake(s_lock, portMAX_DELAY);
        s_st.configured     = true;
        s_st.online         = false;
        s_st.last_http_code = code;
        snprintf(s_st.error_msg, sizeof(s_st.error_msg), "Cannot reach ESPHome %s", cfg->host);
        xSemaphoreGive(s_lock);
        return;
    }

    /* Check aggregate fault sensor first to avoid 10 extra HTTP calls when healthy */
    bool check_faults = true;
    const char *any_fault_path = (s_esphome_slug_style == 1)
                                 ? "/binary_sensor/Any%20Power%20Fault"
                                 : "/binary_sensor/any_power_fault";
    cJSON *jf = http_request_json(cfg, HTTP_METHOD_GET, any_fault_path, NULL, &code);
    if (jf) {
        check_faults = esphome_json_bool(jf);
        cJSON_Delete(jf);
    }

    if (check_faults) {
        for (int i = 1; i <= BRANCH_PORT_COUNT; i++) {
            esphome_fault_path(s_esphome_slug_style, false, i, path, sizeof(path));
            cJSON *j = http_request_json(cfg, HTTP_METHOD_GET, path, NULL, &code);
            if (j) {
                if (esphome_json_bool(j)) u_err |= (uint8_t)(1U << (i - 1));
                cJSON_Delete(j);
            }
            esphome_fault_path(s_esphome_slug_style, true, i, path, sizeof(path));
            j = http_request_json(cfg, HTTP_METHOD_GET, path, NULL, &code);
            if (j) {
                if (esphome_json_bool(j)) m_err |= (uint8_t)(1U << (i - 1));
                cJSON_Delete(j);
            }
        }
    }

    xSemaphoreTake(s_lock, portMAX_DELAY);
    s_st.configured     = true;
    s_st.online         = true;
    s_st.last_http_code = 200;
    s_st.error_msg[0]   = '\0';
    s_st.usb_on_mask    = u_on;
    s_st.usb_err_mask   = u_err;
    s_st.mx24v_on_mask  = m_on;
    s_st.mx24v_err_mask = m_err;
    xSemaphoreGive(s_lock);
}

static void exec_cmd(const branch_cfg_t *cfg, const branch_cmd_t *cmd)
{
    int code = 0;
    if (cfg->mode == BRANCH_MODE_DIRECT) {
        int start = cmd->is_all ? 1 : cmd->port_id;
        int end   = cmd->is_all ? BRANCH_PORT_COUNT : cmd->port_id;
        for (int id = start; id <= end; id++) {
            char body[64];
            snprintf(body, sizeof(body), "{\"type\":\"%s\",\"id\":%d,\"on\":%d}",
                     cmd->is_24v ? "mx24v" : "usb", id, cmd->on ? 1 : 0);
            cJSON *r = http_request_json(cfg, HTTP_METHOD_POST, "/api/port", body, &code);
            if (r) cJSON_Delete(r);
        }
    } else {
        int style = (s_esphome_slug_style >= 0) ? s_esphome_slug_style : 0;
        const char *act = cmd->on ? "/turn_on" : "/turn_off";
        char path[128];
        if (cmd->is_all) {
            esphome_all_path(style, cmd->is_24v, act, path, sizeof(path));
            cJSON *r = http_request_json(cfg, HTTP_METHOD_POST, path, NULL, &code);
            if (r) {
                cJSON_Delete(r);
            } else {
                for (int id = 1; id <= BRANCH_PORT_COUNT; id++) {
                    esphome_switch_path(style, cmd->is_24v, id, act, path, sizeof(path));
                    r = http_request_json(cfg, HTTP_METHOD_POST, path, NULL, &code);
                    if (r) cJSON_Delete(r);
                }
            }
        } else {
            esphome_switch_path(style, cmd->is_24v, cmd->port_id, act, path, sizeof(path));
            cJSON *r = http_request_json(cfg, HTTP_METHOD_POST, path, NULL, &code);
            if (r) cJSON_Delete(r);
        }
    }
}

static void branch_task(void *arg)
{
    (void)arg;
    while (1) {
        branch_cfg_t cfg;
        xSemaphoreTake(s_lock, portMAX_DELAY);
        cfg = s_cfg;
        xSemaphoreGive(s_lock);

        wifi_mgr_status_t wst;
        wifi_manager_get_status(&wst);

        if (cfg.host[0] != '\0' && wst.state == WIFI_STATE_CONNECTED) {
            bool ran_cmd = false;
            branch_cmd_t cmd;
            while (xQueueReceive(s_cmd_q, &cmd, 0) == pdTRUE) {
                exec_cmd(&cfg, &cmd);
                ran_cmd = true;
            }
            if (ran_cmd) {
                /* Wait >250ms so Branch Plus power_ctrl_poll() updates s_state before GET /api/status */
                vTaskDelay(pdMS_TO_TICKS(350));
            }
            if (cfg.mode == BRANCH_MODE_DIRECT) {
                poll_direct(&cfg);
            } else {
                poll_esphome(&cfg);
            }
        } else if (cfg.host[0] == '\0') {
            xSemaphoreTake(s_lock, portMAX_DELAY);
            memset(&s_st, 0, sizeof(s_st));
            s_st.configured = false;
            xSemaphoreGive(s_lock);
        }

        xSemaphoreTake(s_wake, pdMS_TO_TICKS(5000));
    }
}

esp_err_t branch_client_init(void)
{
    memset(&s_cfg, 0, sizeof(s_cfg));
    memset(&s_st, 0, sizeof(s_st));
    s_enabled = false;

    nvs_handle_t nvs;
    if (nvs_open(NVS_NS, NVS_READONLY, &nvs) == ESP_OK) {
        uint8_t en = 0;
        if (nvs_get_u8(nvs, "enabled", &en) == ESP_OK) {
            s_enabled = (en != 0);
        }
        if (s_enabled) {
            uint8_t m = 0;
            if (nvs_get_u8(nvs, "mode", &m) == ESP_OK && m <= BRANCH_MODE_ESPHOME) {
                s_cfg.mode = (branch_mode_t)m;
            }
            size_t len = sizeof(s_cfg.host);
            nvs_get_str(nvs, "host", s_cfg.host, &len);
        }
        nvs_close(nvs);
    }

    if (!s_enabled) {
        ESP_LOGI(TAG, "Branch Plus disabled in NVS — skipping task and memory allocation");
        return ESP_OK;
    }

    s_lock  = xSemaphoreCreateMutex();
    s_wake  = xSemaphoreCreateBinary();
    s_cmd_q = xQueueCreate(12, sizeof(branch_cmd_t));
    s_st.configured = (s_cfg.host[0] != '\0');
    xTaskCreatePinnedToCore(branch_task, "branch", 6144, NULL, 2, NULL, 0);
    return ESP_OK;
}

bool branch_client_is_enabled(void)
{
    return s_enabled;
}

esp_err_t branch_client_set_enabled(bool enabled)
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

esp_err_t branch_client_set_config(branch_mode_t mode, const char *host)
{
    if (!s_enabled || !s_lock) {
        return ESP_ERR_INVALID_STATE;
    }

    char clean[64] = {0};
    if (host) {
        while (*host && isspace((unsigned char)*host)) host++;
        strncpy(clean, host, sizeof(clean) - 1);
        size_t len = strlen(clean);
        while (len > 0 && isspace((unsigned char)clean[len - 1])) {
            clean[--len] = '\0';
        }
    }

    xSemaphoreTake(s_lock, portMAX_DELAY);
    s_cfg.mode = mode;
    strncpy(s_cfg.host, clean, sizeof(s_cfg.host) - 1);
    s_cfg.host[sizeof(s_cfg.host) - 1] = '\0';
    s_esphome_slug_style = -1;
    s_st.configured = (s_cfg.host[0] != '\0');
    s_st.online = false;
    s_st.error_msg[0] = '\0';
    xSemaphoreGive(s_lock);

    nvs_handle_t nvs;
    esp_err_t err = nvs_open(NVS_NS, NVS_READWRITE, &nvs);
    if (err == ESP_OK) {
        nvs_set_u8(nvs, "mode", (uint8_t)mode);
        nvs_set_str(nvs, "host", s_cfg.host);
        err = nvs_commit(nvs);
        nvs_close(nvs);
    }

    if (s_wake) xSemaphoreGive(s_wake);
    return err;
}

void branch_client_get_config(branch_cfg_t *out)
{
    if (!out || !s_lock) return;
    xSemaphoreTake(s_lock, portMAX_DELAY);
    *out = s_cfg;
    xSemaphoreGive(s_lock);
}

esp_err_t branch_client_set_port(bool is_24v, uint8_t port_id, bool on)
{
    if (!s_enabled || !s_lock || !s_cmd_q) return ESP_ERR_INVALID_STATE;
    if (port_id < 1 || port_id > BRANCH_PORT_COUNT) return ESP_ERR_INVALID_ARG;

    /* Optimistic local state update so UI feels instant */
    xSemaphoreTake(s_lock, portMAX_DELAY);
    uint8_t bit = (uint8_t)(1U << (port_id - 1));
    if (is_24v) {
        if (on) s_st.mx24v_on_mask |= bit; else s_st.mx24v_on_mask &= (uint8_t)~bit;
    } else {
        if (on) s_st.usb_on_mask |= bit; else s_st.usb_on_mask &= (uint8_t)~bit;
    }
    xSemaphoreGive(s_lock);

    branch_cmd_t cmd = { .is_all = false, .is_24v = is_24v, .port_id = port_id, .on = on };
    xQueueSend(s_cmd_q, &cmd, 0);
    if (s_wake) xSemaphoreGive(s_wake);
    return ESP_OK;
}

esp_err_t branch_client_set_all(bool is_24v, bool on)
{
    if (!s_enabled || !s_lock || !s_cmd_q) return ESP_ERR_INVALID_STATE;

    xSemaphoreTake(s_lock, portMAX_DELAY);
    uint8_t mask = on ? 0x1F : 0x00;
    if (is_24v) s_st.mx24v_on_mask = mask;
    else        s_st.usb_on_mask   = mask;
    xSemaphoreGive(s_lock);

    branch_cmd_t cmd = { .is_all = true, .is_24v = is_24v, .port_id = 0, .on = on };
    xQueueSend(s_cmd_q, &cmd, 0);
    if (s_wake) xSemaphoreGive(s_wake);
    return ESP_OK;
}

void branch_client_refresh(void)
{
    if (s_wake) xSemaphoreGive(s_wake);
}

void branch_client_get_status(branch_status_t *out)
{
    if (!out || !s_lock) return;
    xSemaphoreTake(s_lock, portMAX_DELAY);
    *out = s_st;
    xSemaphoreGive(s_lock);
}
