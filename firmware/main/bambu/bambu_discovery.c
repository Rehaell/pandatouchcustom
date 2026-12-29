#include "bambu_discovery.h"

#include <string.h>
#include <strings.h>
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "lwip/inet.h"
#include "lwip/sockets.h"

static const char *TAG = "bambu_ssdp";

#define BAMBU_SSDP_MCAST_IP "239.255.255.250"
#define BAMBU_SSDP_PORT     2021

static bambu_discovered_t s_list[BAMBU_MAX_DISCOVERED];
static size_t s_count = 0;
static SemaphoreHandle_t s_lock = NULL;

static void extract_header(const char *pkt, const char *hdr_name, char *out, size_t out_sz)
{
    out[0] = '\0';
    size_t hlen = strlen(hdr_name);
    const char *p = pkt;
    while (*p) {
        const char *eol = strstr(p, "\r\n");
        size_t line_len = eol ? (size_t)(eol - p) : strlen(p);
        if (line_len > hlen && strncasecmp(p, hdr_name, hlen) == 0) {
            const char *val = p + hlen;
            while (*val == ' ' || *val == '\t') val++;
            size_t vlen = (size_t)((p + line_len) - val);
            if (vlen >= out_sz) vlen = out_sz - 1;
            memcpy(out, val, vlen);
            out[vlen] = '\0';
            return;
        }
        if (!eol) break;
        p = eol + 2;
    }
}

static void upsert_printer(const bambu_discovered_t *item)
{
    if (item->serial[0] == '\0' || item->ip[0] == '\0') {
        return;
    }

    xSemaphoreTake(s_lock, portMAX_DELAY);
    for (size_t i = 0; i < s_count; i++) {
        if (strcmp(s_list[i].serial, item->serial) == 0) {
            s_list[i] = *item;
            xSemaphoreGive(s_lock);
            return;
        }
    }
    if (s_count < BAMBU_MAX_DISCOVERED) {
        s_list[s_count++] = *item;
        ESP_LOGI(TAG, "Discovered Bambu printer: %s (%s) @ %s [SN=%s]",
                 item->name, item->model, item->ip, item->serial);
    }
    xSemaphoreGive(s_lock);
}

static void ssdp_task(void *arg)
{
    (void)arg;
    char buf[1024];

    while (1) {
        int sock = socket(AF_INET, SOCK_DGRAM, IPPROTO_IP);
        if (sock < 0) {
            vTaskDelay(pdMS_TO_TICKS(3000));
            continue;
        }

        int reuse = 1;
        setsockopt(sock, SOL_SOCKET, SO_REUSEADDR, &reuse, sizeof(reuse));

        struct sockaddr_in addr = {0};
        addr.sin_family      = AF_INET;
        addr.sin_port        = htons(BAMBU_SSDP_PORT);
        addr.sin_addr.s_addr = htonl(INADDR_ANY);

        if (bind(sock, (struct sockaddr *)&addr, sizeof(addr)) < 0) {
            close(sock);
            vTaskDelay(pdMS_TO_TICKS(3000));
            continue;
        }

        struct ip_mreq mreq = {0};
        mreq.imr_multiaddr.s_addr = inet_addr(BAMBU_SSDP_MCAST_IP);
        mreq.imr_interface.s_addr = htonl(INADDR_ANY);
        setsockopt(sock, IPPROTO_IP, IP_ADD_MEMBERSHIP, &mreq, sizeof(mreq));

        struct timeval tv = { .tv_sec = 5, .tv_usec = 0 };
        setsockopt(sock, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));

        ESP_LOGI(TAG, "Listening for Bambu SSDP broadcasts on %s:%d",
                 BAMBU_SSDP_MCAST_IP, BAMBU_SSDP_PORT);

        while (1) {
            struct sockaddr_in src = {0};
            socklen_t slen = sizeof(src);
            int len = recvfrom(sock, buf, sizeof(buf) - 1, 0, (struct sockaddr *)&src, &slen);
            if (len <= 0) {
                /* Periodically re-join multicast group in case Wi-Fi reconnected */
                setsockopt(sock, IPPROTO_IP, IP_ADD_MEMBERSHIP, &mreq, sizeof(mreq));
                continue;
            }
            buf[len] = '\0';

            if (strstr(buf, "bambu.com") == NULL && strstr(buf, "urn:bambulab-com") == NULL) {
                continue;
            }

            bambu_discovered_t item = {0};
            extract_header(buf, "USN:", item.serial, sizeof(item.serial));
            extract_header(buf, "Location:", item.ip, sizeof(item.ip));
            extract_header(buf, "DevName.bambu.com:", item.name, sizeof(item.name));
            extract_header(buf, "DevModel.bambu.com:", item.model, sizeof(item.model));

            if (item.ip[0] == '\0') {
                inet_ntoa_r(src.sin_addr, item.ip, sizeof(item.ip));
            }
            if (item.name[0] == '\0') {
                snprintf(item.name, sizeof(item.name), "%s", item.model[0] ? item.model : "Bambu Printer");
            }
            upsert_printer(&item);
        }

        close(sock);
    }
}

esp_err_t bambu_discovery_start(void)
{
    if (!s_lock) {
        s_lock = xSemaphoreCreateMutex();
    }
    xTaskCreatePinnedToCore(ssdp_task, "bambu_ssdp", 4096, NULL, 3, NULL, 0);
    return ESP_OK;
}

size_t bambu_discovery_get(bambu_discovered_t *out, size_t max_count)
{
    if (!s_lock || !out || max_count == 0) {
        return 0;
    }
    xSemaphoreTake(s_lock, portMAX_DELAY);
    size_t n = (s_count < max_count) ? s_count : max_count;
    memcpy(out, s_list, n * sizeof(bambu_discovered_t));
    xSemaphoreGive(s_lock);
    return n;
}

void bambu_discovery_clear(void)
{
    if (!s_lock) return;
    xSemaphoreTake(s_lock, portMAX_DELAY);
    s_count = 0;
    xSemaphoreGive(s_lock);
}
