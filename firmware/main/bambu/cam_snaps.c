#include "cam_snaps.h"
#include "drivers/wifi_manager.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include "esp_heap_caps.h"
#include "esp_http_client.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "lwip/inet.h"
#include "lwip/netdb.h"
#include "lwip/sockets.h"
#include "mbedtls/base64.h"
#include "nvs.h"

static const char *TAG = "cam_snaps";
#define NVS_NS         "camsnaps"
#define SNAP_IMG_MAX   (1024 * 1024)
#define RTSP_FRAME_MAX (256 * 1024)

static SemaphoreHandle_t  s_lock    = NULL;
static SemaphoreHandle_t  s_wake    = NULL;
static cam_snaps_cfg_t    s_cfg     = { .mode = CAM_SNAPS_MODE_HTTP, .interval_sec = 5 };
static cam_snaps_status_t s_st      = {0};
static uint8_t           *s_img_buf = NULL;
static size_t             s_img_len = 0;
static bool               s_enabled = false;
static uint32_t           s_cfg_gen = 0;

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

/* Ensure any baseline JPEG starts with the 10-byte JFIF APP0 signature required by LVGL lv_sjpg.c */
static uint8_t *ensure_jfif_header(uint8_t *buf, size_t *io_len)
{
    static const uint8_t jfif_sig[10] = { 0xFF, 0xD8, 0xFF, 0xE0, 0x00, 0x10, 'J', 'F', 'I', 'F' };
    static const uint8_t jfif_app0[18] = {
        0xFF, 0xE0, 0x00, 0x10, 'J', 'F', 'I', 'F', 0x00,
        0x01, 0x01, 0x00, 0x00, 0x01, 0x00, 0x01, 0x00, 0x00
    };
    if (!buf || !io_len || *io_len < 4 || buf[0] != 0xFF || buf[1] != 0xD8) return buf;
    if (*io_len >= sizeof(jfif_sig) && memcmp(buf, jfif_sig, sizeof(jfif_sig)) == 0) {
        return buf;
    }
    size_t new_len = *io_len + sizeof(jfif_app0);
    uint8_t *out = heap_caps_malloc(new_len, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!out) return buf;
    out[0] = 0xFF;
    out[1] = 0xD8;
    memcpy(out + 2, jfif_app0, sizeof(jfif_app0));
    memcpy(out + 2 + sizeof(jfif_app0), buf + 2, *io_len - 2);
    free(buf);
    *io_len = new_len;
    return out;
}

static void publish_frame(uint8_t *buf, size_t len, bool is_jpeg, uint16_t w, uint16_t h, int code)
{
    if (is_jpeg) {
        buf = ensure_jfif_header(buf, &len);
    }
    xSemaphoreTake(s_lock, portMAX_DELAY);
    free(s_img_buf);
    s_img_buf           = buf;
    s_img_len           = len;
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

static void set_error(int code, const char *msg)
{
    xSemaphoreTake(s_lock, portMAX_DELAY);
    s_st.configured     = true;
    s_st.online         = false;
    s_st.last_http_code = code;
    strncpy(s_st.error_msg, msg, sizeof(s_st.error_msg) - 1);
    s_st.error_msg[sizeof(s_st.error_msg) - 1] = '\0';
    xSemaphoreGive(s_lock);
}

/* ---------------- HTTP/HTTPS Direct Snapshot Mode ---------------- */
static void fetch_http_snap(const cam_snaps_cfg_t *cfg)
{
    char full_url[CAM_SNAPS_URL_MAX + 12];
    if (strncmp(cfg->url, "http://", 7) == 0 || strncmp(cfg->url, "https://", 8) == 0) {
        snprintf(full_url, sizeof(full_url), "%s", cfg->url);
    } else {
        snprintf(full_url, sizeof(full_url), "http://%s", cfg->url);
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
        set_error(-1, "Cannot reach snapshot URL");
        return;
    }

    int content_len = esp_http_client_fetch_headers(cli);
    int code = esp_http_client_get_status_code(cli);
    if (code < 200 || code >= 300) {
        esp_http_client_close(cli);
        esp_http_client_cleanup(cli);
        char emsg[64];
        snprintf(emsg, sizeof(emsg), "HTTP %d from camera", code);
        set_error(code, emsg);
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
        set_error(code, "URL did not return a JPEG/PNG image");
        return;
    }

    publish_frame(buf, total, is_jpeg, w, h, code);
}

/* ---------------- RTSP-over-TCP MJPEG (RFC 2435) Mode ---------------- */
static const uint8_t s_luma_qt[64] = {
    16, 11, 12, 14, 12, 10, 16, 14, 13, 14, 18, 17, 16, 19, 24, 40,
    26, 24, 22, 22, 24, 49, 35, 37, 29, 40, 58, 51, 61, 60, 57, 51,
    56, 55, 64, 72, 92, 78, 64, 68, 87, 69, 55, 56, 80,109, 81, 87,
    95, 98,103,104,103, 62, 77,113,121,112,100,120, 92,101,103, 99
};
static const uint8_t s_chroma_qt[64] = {
    17, 18, 18, 24, 21, 24, 47, 26, 26, 47, 99, 66, 56, 66, 99, 99,
    99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99,
    99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99,
    99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99
};

/* Standard JPEG Annex K Huffman tables (DC lum, AC lum, DC chr, AC chr) */
static const uint8_t s_dht_dc_lum[] = {
    0x00, 0x00, 0x01, 0x05, 0x01, 0x01, 0x01, 0x01, 0x01, 0x01, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x01, 0x02, 0x03, 0x04, 0x05, 0x06, 0x07, 0x08, 0x09, 0x0A, 0x0B
};
static const uint8_t s_dht_dc_chr[] = {
    0x01, 0x00, 0x03, 0x01, 0x01, 0x01, 0x01, 0x01, 0x01, 0x01, 0x01, 0x01, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x01, 0x02, 0x03, 0x04, 0x05, 0x06, 0x07, 0x08, 0x09, 0x0A, 0x0B
};
static const uint8_t s_dht_ac_lum[] = {
    0x10, 0x00, 0x02, 0x01, 0x03, 0x03, 0x02, 0x04, 0x03, 0x05, 0x05, 0x04, 0x04, 0x00, 0x00, 0x01, 0x7D,
    0x01, 0x02, 0x03, 0x00, 0x04, 0x11, 0x05, 0x12, 0x21, 0x31, 0x41, 0x06, 0x13, 0x51, 0x61, 0x07,
    0x22, 0x71, 0x14, 0x32, 0x81, 0x91, 0xA1, 0x08, 0x23, 0x42, 0xB1, 0xC1, 0x15, 0x52, 0xD1, 0xF0,
    0x24, 0x33, 0x62, 0x72, 0x82, 0x09, 0x0A, 0x16, 0x17, 0x18, 0x19, 0x1A, 0x25, 0x26, 0x27, 0x28,
    0x29, 0x2A, 0x34, 0x35, 0x36, 0x37, 0x38, 0x39, 0x3A, 0x43, 0x44, 0x45, 0x46, 0x47, 0x48, 0x49,
    0x4A, 0x53, 0x54, 0x55, 0x56, 0x57, 0x58, 0x59, 0x5A, 0x63, 0x64, 0x65, 0x66, 0x67, 0x68, 0x69,
    0x6A, 0x73, 0x74, 0x75, 0x76, 0x77, 0x78, 0x79, 0x7A, 0x83, 0x84, 0x85, 0x86, 0x87, 0x88, 0x89,
    0x8A, 0x92, 0x93, 0x94, 0x95, 0x96, 0x97, 0x98, 0x99, 0x9A, 0xA2, 0xA3, 0xA4, 0xA5, 0xA6, 0xA7,
    0xA8, 0xA9, 0xAA, 0xB2, 0xB3, 0xB4, 0xB5, 0xB6, 0xB7, 0xB8, 0xB9, 0xBA, 0xC2, 0xC3, 0xC4, 0xC5,
    0xC6, 0xC7, 0xC8, 0xC9, 0xCA, 0xD2, 0xD3, 0xD4, 0xD5, 0xD6, 0xD7, 0xD8, 0xD9, 0xDA, 0xE1, 0xE2,
    0xE3, 0xE4, 0xE5, 0xE6, 0xE7, 0xE8, 0xE9, 0xEA, 0xF1, 0xF2, 0xF3, 0xF4, 0xF5, 0xF6, 0xF7, 0xF8,
    0xF9, 0xFA
};
static const uint8_t s_dht_ac_chr[] = {
    0x11, 0x00, 0x02, 0x01, 0x02, 0x04, 0x04, 0x03, 0x04, 0x07, 0x05, 0x04, 0x04, 0x00, 0x01, 0x02, 0x77,
    0x00, 0x01, 0x02, 0x03, 0x11, 0x04, 0x05, 0x21, 0x31, 0x06, 0x12, 0x41, 0x51, 0x07, 0x61, 0x71,
    0x13, 0x22, 0x32, 0x81, 0x08, 0x14, 0x42, 0x91, 0xA1, 0xB1, 0xC1, 0x09, 0x23, 0x33, 0x52, 0xF0,
    0x15, 0x62, 0x72, 0xD1, 0x0A, 0x16, 0x24, 0x34, 0xE1, 0x25, 0xF1, 0x17, 0x18, 0x19, 0x1A, 0x26,
    0x27, 0x28, 0x29, 0x2A, 0x35, 0x36, 0x37, 0x38, 0x39, 0x3A, 0x43, 0x44, 0x45, 0x46, 0x47, 0x48,
    0x49, 0x4A, 0x53, 0x54, 0x55, 0x56, 0x57, 0x58, 0x59, 0x5A, 0x63, 0x64, 0x65, 0x66, 0x67, 0x68,
    0x69, 0x6A, 0x73, 0x74, 0x75, 0x76, 0x77, 0x78, 0x79, 0x7A, 0x82, 0x83, 0x84, 0x85, 0x86, 0x87,
    0x88, 0x89, 0x8A, 0x92, 0x93, 0x94, 0x95, 0x96, 0x97, 0x98, 0x99, 0x9A, 0xA2, 0xA3, 0xA4, 0xA5,
    0xA6, 0xA7, 0xA8, 0xA9, 0xAA, 0xB2, 0xB3, 0xB4, 0xB5, 0xB6, 0xB7, 0xB8, 0xB9, 0xBA, 0xC2, 0xC3,
    0xC4, 0xC5, 0xC6, 0xC7, 0xC8, 0xC9, 0xCA, 0xD2, 0xD3, 0xD4, 0xD5, 0xD6, 0xD7, 0xD8, 0xD9, 0xDA,
    0xE2, 0xE3, 0xE4, 0xE5, 0xE6, 0xE7, 0xE8, 0xE9, 0xEA, 0xF2, 0xF3, 0xF4, 0xF5, 0xF6, 0xF7, 0xF8,
    0xF9, 0xFA
};

static void make_qt(uint8_t dst[64], const uint8_t base[64], int q)
{
    int factor = q;
    if (factor < 1) factor = 1;
    if (factor > 99) factor = 99;
    int scale = (factor < 50) ? (5000 / factor) : (200 - 2 * factor);
    for (int i = 0; i < 64; i++) {
        int v = ((int)base[i] * scale + 50) / 100;
        if (v < 1) v = 1;
        if (v > 255) v = 255;
        dst[i] = (uint8_t)v;
    }
}

static size_t write_jpeg_headers(uint8_t *dst, uint8_t type, uint16_t w, uint16_t h,
                                 const uint8_t *qt0, const uint8_t *qt1, uint16_t dri)
{
    uint8_t *p = dst;
    /* SOI */
    *p++ = 0xFF; *p++ = 0xD8;
    /* DQT 0 (luma) */
    *p++ = 0xFF; *p++ = 0xDB; *p++ = 0x00; *p++ = 67; *p++ = 0x00;
    memcpy(p, qt0, 64); p += 64;
    /* DQT 1 (chroma) */
    *p++ = 0xFF; *p++ = 0xDB; *p++ = 0x00; *p++ = 67; *p++ = 0x01;
    memcpy(p, qt1, 64); p += 64;
    /* DRI (optional) */
    if (dri > 0) {
        *p++ = 0xFF; *p++ = 0xDD; *p++ = 0x00; *p++ = 0x04;
        *p++ = (uint8_t)(dri >> 8); *p++ = (uint8_t)(dri & 0xFF);
    }
    /* SOF0 */
    *p++ = 0xFF; *p++ = 0xC0; *p++ = 0x00; *p++ = 17; *p++ = 8;
    *p++ = (uint8_t)(h >> 8); *p++ = (uint8_t)(h & 0xFF);
    *p++ = (uint8_t)(w >> 8); *p++ = (uint8_t)(w & 0xFF);
    *p++ = 3;
    *p++ = 1; *p++ = ((type & 1) ? 0x22 : 0x21); *p++ = 0; /* Y */
    *p++ = 2; *p++ = 0x11; *p++ = 1;                       /* Cb */
    *p++ = 3; *p++ = 0x11; *p++ = 1;                       /* Cr */
    /* DHT x4 */
    const uint8_t *dhts[4] = { s_dht_dc_lum, s_dht_dc_chr, s_dht_ac_lum, s_dht_ac_chr };
    const size_t   dlens[4] = { sizeof(s_dht_dc_lum), sizeof(s_dht_dc_chr), sizeof(s_dht_ac_lum), sizeof(s_dht_ac_chr) };
    for (int i = 0; i < 4; i++) {
        uint16_t sl = (uint16_t)(dlens[i] + 2);
        *p++ = 0xFF; *p++ = 0xC4; *p++ = (uint8_t)(sl >> 8); *p++ = (uint8_t)(sl & 0xFF);
        memcpy(p, dhts[i], dlens[i]); p += dlens[i];
    }
    /* SOS */
    *p++ = 0xFF; *p++ = 0xDA; *p++ = 0x00; *p++ = 12; *p++ = 3;
    *p++ = 1; *p++ = 0x00;
    *p++ = 2; *p++ = 0x11;
    *p++ = 3; *p++ = 0x11;
    *p++ = 0x00; *p++ = 0x3F; *p++ = 0x00;
    return (size_t)(p - dst);
}

static bool sock_read_exact(int sock, uint8_t *dst, size_t len)
{
    size_t got = 0;
    while (got < len) {
        int r = recv(sock, dst + got, len - got, 0);
        if (r <= 0) return false;
        got += (size_t)r;
    }
    return true;
}

static bool sock_write_all(int sock, const char *buf, size_t len)
{
    size_t sent = 0;
    while (sent < len) {
        int w = send(sock, buf + sent, len - sent, 0);
        if (w <= 0) return false;
        sent += (size_t)w;
    }
    return true;
}

static int rtsp_read_response(int sock, char *buf, size_t cap, int *out_code)
{
    size_t pos = 0;
    int content_len = 0;
    char *hdr_end = NULL;

    while (pos < cap - 1) {
        int r = recv(sock, buf + pos, 1, 0);
        if (r <= 0) return -1;
        pos++;
        buf[pos] = '\0';
        hdr_end = strstr(buf, "\r\n\r\n");
        if (hdr_end) break;
    }
    if (!hdr_end) return -1;

    int code = 0;
    sscanf(buf, "RTSP/%*s %d", &code);
    if (out_code) *out_code = code;

    const char *cl = strcasestr(buf, "Content-Length:");
    if (cl && cl < hdr_end) {
        content_len = atoi(cl + 15);
    }
    if (content_len > 0) {
        size_t to_read = (size_t)content_len;
        if (pos + to_read >= cap) to_read = cap - 1 - pos;
        if (to_read > 0 && !sock_read_exact(sock, (uint8_t *)(buf + pos), to_read)) {
            return -1;
        }
        pos += to_read;
        buf[pos] = '\0';
    }
    return (int)pos;
}

static void run_rtsp_session(const cam_snaps_cfg_t *cfg, uint32_t start_gen)
{
    /* Parse rtsp://[user:pass@]host[:port]/path */
    const char *p = cfg->url;
    if (strncasecmp(p, "rtsp://", 7) == 0) p += 7;

    char auth_hdr[176] = {0};
    const char *slash = strchr(p, '/');
    const char *at = strchr(p, '@');
    if (at && (!slash || at < slash)) {
        char creds[96] = {0};
        size_t clen = (size_t)(at - p);
        if (clen >= sizeof(creds)) clen = sizeof(creds) - 1;
        memcpy(creds, p, clen);
        unsigned char b64[140] = {0};
        size_t olen = 0;
        if (mbedtls_base64_encode(b64, sizeof(b64) - 1, &olen, (const unsigned char *)creds, clen) == 0) {
            snprintf(auth_hdr, sizeof(auth_hdr), "Authorization: Basic %s\r\n", (char *)b64);
        }
        p = at + 1;
    }

    char host[64] = {0};
    int port = 554;
    const char *path = slash ? slash : "/";
    size_t hlen = slash ? (size_t)(slash - p) : strlen(p);
    if (hlen >= sizeof(host)) hlen = sizeof(host) - 1;
    memcpy(host, p, hlen);
    char *colon = strchr(host, ':');
    if (colon) {
        *colon = '\0';
        port = atoi(colon + 1);
        if (port <= 0) port = 554;
    }

    char clean_url[224];
    snprintf(clean_url, sizeof(clean_url), "rtsp://%s:%d%s", host, port, path);

    struct hostent *he = gethostbyname(host);
    if (!he) {
        set_error(-1, "Cannot resolve RTSP host");
        return;
    }

    int sock = socket(AF_INET, SOCK_STREAM, IPPROTO_IP);
    if (sock < 0) return;
    struct timeval tv = { .tv_sec = 4, .tv_usec = 0 };
    setsockopt(sock, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
    setsockopt(sock, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));

    struct sockaddr_in addr = {0};
    addr.sin_family = AF_INET;
    addr.sin_port   = htons((uint16_t)port);
    memcpy(&addr.sin_addr, he->h_addr, he->h_length);

    if (connect(sock, (struct sockaddr *)&addr, sizeof(addr)) != 0) {
        close(sock);
        set_error(-1, "Cannot connect to RTSP port");
        return;
    }

    char *resp = heap_caps_malloc(4096, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    uint8_t *frame = heap_caps_malloc(RTSP_FRAME_MAX, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    uint8_t *pkt = heap_caps_malloc(4096, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!resp || !frame || !pkt) {
        free(resp); free(frame); free(pkt);
        close(sock);
        return;
    }

    do {
        char req[768];
        int code = 0;

        /* 1. DESCRIBE */
        snprintf(req, sizeof(req),
                 "DESCRIBE %s RTSP/1.0\r\nCSeq: 1\r\n%sAccept: application/sdp\r\n\r\n",
                 clean_url, auth_hdr);
        if (!sock_write_all(sock, req, strlen(req)) || rtsp_read_response(sock, resp, 4096, &code) < 0) {
            set_error(-1, "RTSP DESCRIBE failed");
            break;
        }
        if (code == 401) {
            set_error(401, "RTSP auth required (use rtsp://user:pass@ip:554/...)");
            break;
        }
        if (code != 200) {
            char em[64];
            snprintf(em, sizeof(em), "RTSP DESCRIBE HTTP %d", code);
            set_error(code, em);
            break;
        }

        /* Check SDP codec */
        bool has_mjpeg = (strcasestr(resp, "JPEG/90000") != NULL || strcasestr(resp, "m=video 0 RTP/AVP 26") != NULL);
        bool has_h26x  = (strcasestr(resp, "H264") != NULL || strcasestr(resp, "H265") != NULL || strcasestr(resp, "HEVC") != NULL);
        if (!has_mjpeg && has_h26x) {
            set_error(415, "H.264/H.265 not supported on ESP32-S3 (use MJPEG or Snapshot)");
            break;
        }

        /* Extract video track control URL from SDP */
        char track_url[384];
        strncpy(track_url, clean_url, sizeof(track_url) - 1);
        track_url[sizeof(track_url) - 1] = '\0';
        const char *mvid = strstr(resp, "m=video");
        if (mvid) {
            const char *ac = strstr(mvid, "a=control:");
            if (ac) {
                ac += 10;
                char ctl[128] = {0};
                size_t ci = 0;
                while (ac[ci] && ac[ci] != '\r' && ac[ci] != '\n' && ci < sizeof(ctl) - 1) {
                    ctl[ci] = ac[ci];
                    ci++;
                }
                if (strncasecmp(ctl, "rtsp://", 7) == 0) {
                    strncpy(track_url, ctl, sizeof(track_url) - 1);
                } else if (ctl[0] && strcmp(ctl, "*") != 0) {
                    size_t cl = strlen(clean_url);
                    if (cl > 0 && clean_url[cl - 1] == '/') {
                        snprintf(track_url, sizeof(track_url), "%s%s", clean_url, ctl);
                    } else {
                        snprintf(track_url, sizeof(track_url), "%s/%s", clean_url, ctl);
                    }
                }
            }
        }

        /* 2. SETUP (RTP over TCP interleaved) */
        snprintf(req, sizeof(req),
                 "SETUP %s RTSP/1.0\r\nCSeq: 2\r\n%sTransport: RTP/AVP/TCP;unicast;interleaved=0-1\r\n\r\n",
                 track_url, auth_hdr);
        if (!sock_write_all(sock, req, strlen(req)) || rtsp_read_response(sock, resp, 4096, &code) < 0 || code != 200) {
            set_error(code ? code : -1, "RTSP SETUP (TCP) failed");
            break;
        }

        char session[64] = {0};
        const char *sh = strcasestr(resp, "Session:");
        if (sh) {
            sh += 8;
            while (*sh == ' ') sh++;
            size_t si = 0;
            while (sh[si] && sh[si] != ';' && sh[si] != '\r' && sh[si] != '\n' && si < sizeof(session) - 1) {
                session[si] = sh[si];
                si++;
            }
        }

        /* 3. PLAY */
        snprintf(req, sizeof(req),
                 "PLAY %s RTSP/1.0\r\nCSeq: 3\r\n%sSession: %s\r\nRange: npt=0.000-\r\n\r\n",
                 clean_url, auth_hdr, session);
        if (!sock_write_all(sock, req, strlen(req)) || rtsp_read_response(sock, resp, 4096, &code) < 0 || code != 200) {
            set_error(code ? code : -1, "RTSP PLAY failed");
            break;
        }

        /* 4. Read RTP/JPEG interleaved frames (~1-2 fps cadence for smooth RGB LCD) */
        size_t flen = 0;
        bool in_frame = false;
        uint16_t cur_w = 0, cur_h = 0;
        int64_t last_pub_ms = 0;

        while (s_cfg_gen == start_gen) {
            uint8_t magic = 0;
            if (!sock_read_exact(sock, &magic, 1)) break;
            if (magic != '$') continue;

            uint8_t ihdr[3];
            if (!sock_read_exact(sock, ihdr, 3)) break;
            uint8_t chan = ihdr[0];
            uint16_t plen = ((uint16_t)ihdr[1] << 8) | ihdr[2];
            if (plen == 0 || plen > 4096) {
                /* Drain oversized packet safely */
                size_t rem = plen;
                while (rem > 0) {
                    size_t chunk = rem > 4096 ? 4096 : rem;
                    if (!sock_read_exact(sock, pkt, chunk)) { rem = 1; break; }
                    rem -= chunk;
                }
                if (rem > 0) break;
                in_frame = false;
                continue;
            }
            if (!sock_read_exact(sock, pkt, plen)) break;
            if (chan != 0 || plen < 20) continue;

            /* Parse RTP header */
            uint8_t cc = pkt[0] & 0x0F;
            bool ext = (pkt[0] & 0x10) != 0;
            bool marker = (pkt[1] & 0x80) != 0;
            uint8_t pt = pkt[1] & 0x7F;
            if (pt != 26) continue; /* Only RFC 2435 JPEG */

            size_t off = 12 + (size_t)cc * 4;
            if (ext && off + 4 <= plen) {
                uint16_t elen = ((uint16_t)pkt[off + 2] << 8) | pkt[off + 3];
                off += 4 + (size_t)elen * 4;
            }
            if (off + 8 > plen) continue;

            /* RFC 2435 JPEG Main Header */
            uint32_t frag_off = ((uint32_t)pkt[off + 1] << 16) | ((uint32_t)pkt[off + 2] << 8) | pkt[off + 3];
            uint8_t  jtype    = pkt[off + 4];
            uint8_t  jq       = pkt[off + 5];
            uint16_t jw       = (uint16_t)pkt[off + 6] * 8;
            uint16_t jh       = (uint16_t)pkt[off + 7] * 8;
            off += 8;

            uint16_t dri = 0;
            if (jtype >= 64) {
                if (off + 4 > plen) continue;
                dri = ((uint16_t)pkt[off] << 8) | pkt[off + 1];
                off += 4;
            }

            uint8_t qt0[64], qt1[64];
            bool has_qt = false;
            if (jq >= 128 && frag_off == 0) {
                if (off + 4 > plen) continue;
                uint16_t qtlen = ((uint16_t)pkt[off + 2] << 8) | pkt[off + 3];
                off += 4;
                if (off + qtlen > plen) continue;
                if (qtlen >= 128) {
                    memcpy(qt0, pkt + off, 64);
                    memcpy(qt1, pkt + off + 64, 64);
                    has_qt = true;
                }
                off += qtlen;
            }

            int64_t now_ms = esp_timer_get_time() / 1000;
            if (frag_off == 0) {
                /* Throttle to ~2 fps max to keep RGB LCD & Wi-Fi silky smooth */
                if ((now_ms - last_pub_ms) < 500) {
                    in_frame = false;
                    continue;
                }
                if (jw == 0 || jh == 0) {
                    in_frame = false;
                    continue;
                }
                if (!has_qt) {
                    make_qt(qt0, s_luma_qt, jq);
                    make_qt(qt1, s_chroma_qt, jq);
                }
                flen = write_jpeg_headers(frame, jtype & 0x3F, jw, jh, qt0, qt1, dri);
                cur_w = jw;
                cur_h = jh;
                in_frame = true;
            }

            if (in_frame && off < plen) {
                size_t dlen = plen - off;
                if (flen + dlen + 2 < RTSP_FRAME_MAX) {
                    memcpy(frame + flen, pkt + off, dlen);
                    flen += dlen;
                } else {
                    in_frame = false;
                }
            }

            if (in_frame && marker && flen > 64) {
                frame[flen++] = 0xFF;
                frame[flen++] = 0xD9;
                uint8_t *copy = heap_caps_malloc(flen, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
                if (copy) {
                    memcpy(copy, frame, flen);
                    publish_frame(copy, flen, true, cur_w, cur_h, 200);
                    last_pub_ms = now_ms;
                }
                in_frame = false;
            }
        }

        /* TEARDOWN */
        snprintf(req, sizeof(req), "TEARDOWN %s RTSP/1.0\r\nCSeq: 4\r\n%sSession: %s\r\n\r\n",
                 clean_url, auth_hdr, session);
        sock_write_all(sock, req, strlen(req));
    } while (0);

    free(resp);
    free(frame);
    free(pkt);
    close(sock);
}

static void cam_snaps_task(void *arg)
{
    (void)arg;
    while (1) {
        cam_snaps_cfg_t cfg;
        uint32_t gen;
        xSemaphoreTake(s_lock, portMAX_DELAY);
        cfg = s_cfg;
        gen = s_cfg_gen;
        xSemaphoreGive(s_lock);

        wifi_mgr_status_t wst;
        wifi_manager_get_status(&wst);

        if (cfg.url[0] == '\0') {
            xSemaphoreTake(s_lock, portMAX_DELAY);
            free(s_img_buf);
            s_img_buf = NULL;
            s_img_len = 0;
            memset(&s_st, 0, sizeof(s_st));
            xSemaphoreGive(s_lock);
            xSemaphoreTake(s_wake, pdMS_TO_TICKS(5000));
            continue;
        }

        if (wst.state != WIFI_STATE_CONNECTED) {
            xSemaphoreTake(s_wake, pdMS_TO_TICKS(3000));
            continue;
        }

        if (cfg.mode == CAM_SNAPS_MODE_RTSP) {
            run_rtsp_session(&cfg, gen);
            xSemaphoreTake(s_wake, pdMS_TO_TICKS(3000));
        } else {
            fetch_http_snap(&cfg);
            uint16_t iv = cfg.interval_sec;
            if (iv < 2) iv = 2;
            if (iv > 60) iv = 60;
            xSemaphoreTake(s_wake, pdMS_TO_TICKS((uint32_t)iv * 1000U));
        }
    }
}

esp_err_t cam_snaps_init(void)
{
    memset(&s_cfg, 0, sizeof(s_cfg));
    s_cfg.mode         = CAM_SNAPS_MODE_HTTP;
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
            uint8_t m = 0;
            if (nvs_get_u8(nvs, "mode", &m) == ESP_OK && m <= CAM_SNAPS_MODE_RTSP) {
                s_cfg.mode = (cam_snaps_mode_t)m;
            }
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
    xTaskCreatePinnedToCore(cam_snaps_task, "cam_snaps", 8192, NULL, 2, NULL, 0);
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

esp_err_t cam_snaps_set_config(cam_snaps_mode_t mode, const char *url, uint16_t interval_sec)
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
    s_cfg.mode = mode;
    strncpy(s_cfg.url, clean, sizeof(s_cfg.url) - 1);
    s_cfg.url[sizeof(s_cfg.url) - 1] = '\0';
    s_cfg.interval_sec = interval_sec;
    s_cfg_gen++;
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
        nvs_set_u8(nvs, "mode", (uint8_t)mode);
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
