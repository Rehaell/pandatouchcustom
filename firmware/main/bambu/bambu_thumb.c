#include "bambu_thumb.h"
#include "bambuddy_client.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "lwip/inet.h"
#include "lwip/sockets.h"
#include "mbedtls/ctr_drbg.h"
#include "mbedtls/entropy.h"
#include "mbedtls/net_sockets.h"
#include "mbedtls/ssl.h"
#include "rom/miniz.h"

static const char *TAG = "bambu_thumb";

#define THUMB_TAIL_MAX   (65536)
#define THUMB_ENTRY_MAX  (256 * 1024)
#define THUMB_PNG_MAX    (256 * 1024)
#define THUMB_JPG_MAX    (384 * 1024)

typedef struct {
    bambu_printer_cfg_t cfg;
    char subtask[64];
    char gcode_file[96];
    int  plate_idx;
    int  layer_num;
} thumb_req_t;

static SemaphoreHandle_t s_lock     = NULL;
static SemaphoreHandle_t s_wake_sem = NULL;
static thumb_req_t       s_pending  = {0};
static bool              s_has_req  = false;
static char              s_last_key[140] = {0};

static uint8_t  *s_img_buf = NULL;
static size_t    s_img_len = 0;
static bool      s_is_jpeg = false;
static uint16_t  s_img_w   = 0;
static uint16_t  s_img_h   = 0;
static uint32_t  s_ver     = 0;
static bool      s_loading = false;

static uint16_t rd16(const uint8_t *p) { return (uint16_t)p[0] | ((uint16_t)p[1] << 8); }
static uint32_t rd32(const uint8_t *p) {
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}
static uint32_t rd32be(const uint8_t *p) {
    return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) | ((uint32_t)p[2] << 8) | (uint32_t)p[3];
}

/* ---------------- Minimal Implicit FTPS Client (mbedTLS) ---------------- */
typedef struct {
    mbedtls_net_context      net;
    mbedtls_ssl_context      ssl;
    mbedtls_ssl_config       conf;
    mbedtls_entropy_context  entropy;
    mbedtls_ctr_drbg_context ctr_drbg;
    mbedtls_ssl_session      session;
    bool                     has_session;
    char                     ip[24];
} ftps_ctx_t;

static int tcp_connect_timeout(const char *ip, int port, int timeout_ms)
{
    int sock = socket(AF_INET, SOCK_STREAM, IPPROTO_IP);
    if (sock < 0) return -1;

    struct timeval tv = { .tv_sec = timeout_ms / 1000, .tv_usec = (timeout_ms % 1000) * 1000 };
    setsockopt(sock, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
    setsockopt(sock, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));

    struct sockaddr_in addr = {0};
    addr.sin_family = AF_INET;
    addr.sin_port   = htons((uint16_t)port);
    addr.sin_addr.s_addr = inet_addr(ip);

    if (connect(sock, (struct sockaddr *)&addr, sizeof(addr)) != 0) {
        close(sock);
        return -1;
    }
    return sock;
}

static int ftps_read_reply(mbedtls_ssl_context *ssl, char *buf, size_t buf_sz)
{
    size_t pos = 0;
    while (pos < buf_sz - 1) {
        int r = mbedtls_ssl_read(ssl, (unsigned char *)buf + pos, 1);
        if (r <= 0) return -1;
        pos++;
        buf[pos] = '\0';
        if (buf[pos - 1] == '\n') {
            /* Single-line or final line of multi-line reply: "XYZ ..." */
            const char *line = buf;
            const char *last_nl = strrchr(buf, '\n');
            if (last_nl && last_nl > buf) {
                const char *p = last_nl - 1;
                while (p > buf && *(p - 1) != '\n') p--;
                line = p;
            }
            if (strlen(line) >= 4 && line[0] >= '0' && line[0] <= '9' &&
                line[1] >= '0' && line[1] <= '9' && line[2] >= '0' && line[2] <= '9' &&
                line[3] == ' ') {
                return atoi(line);
            }
        }
    }
    return -1;
}

static int ftps_cmd(mbedtls_ssl_context *ssl, const char *cmd, char *resp, size_t resp_sz)
{
    size_t len = strlen(cmd);
    size_t sent = 0;
    while (sent < len) {
        int w = mbedtls_ssl_write(ssl, (const unsigned char *)cmd + sent, len - sent);
        if (w <= 0) return -1;
        sent += (size_t)w;
    }
    return ftps_read_reply(ssl, resp, resp_sz);
}

static bool ftps_connect(ftps_ctx_t *c, const char *ip, const char *access_code)
{
    memset(c, 0, sizeof(*c));
    strncpy(c->ip, ip, sizeof(c->ip) - 1);
    mbedtls_net_init(&c->net);
    mbedtls_ssl_init(&c->ssl);
    mbedtls_ssl_config_init(&c->conf);
    mbedtls_entropy_init(&c->entropy);
    mbedtls_ctr_drbg_init(&c->ctr_drbg);
    mbedtls_ssl_session_init(&c->session);

    if (mbedtls_ctr_drbg_seed(&c->ctr_drbg, mbedtls_entropy_func, &c->entropy, NULL, 0) != 0) {
        return false;
    }
    if (mbedtls_ssl_config_defaults(&c->conf, MBEDTLS_SSL_IS_CLIENT,
                                    MBEDTLS_SSL_TRANSPORT_STREAM, MBEDTLS_SSL_PRESET_DEFAULT) != 0) {
        return false;
    }
    mbedtls_ssl_conf_authmode(&c->conf, MBEDTLS_SSL_VERIFY_NONE);
    mbedtls_ssl_conf_rng(&c->conf, mbedtls_ctr_drbg_random, &c->ctr_drbg);

    int sock = tcp_connect_timeout(ip, 990, 5000);
    if (sock < 0) {
        return false;
    }
    c->net.fd = sock;

    if (mbedtls_ssl_setup(&c->ssl, &c->conf) != 0) {
        return false;
    }
    mbedtls_ssl_set_bio(&c->ssl, &c->net, mbedtls_net_send, mbedtls_net_recv, NULL);

    int ret;
    while ((ret = mbedtls_ssl_handshake(&c->ssl)) != 0) {
        if (ret != MBEDTLS_ERR_SSL_WANT_READ && ret != MBEDTLS_ERR_SSL_WANT_WRITE) {
            return false;
        }
    }
    if (mbedtls_ssl_get_session(&c->ssl, &c->session) == 0) {
        c->has_session = true;
    }

    char resp[512];
    if (ftps_read_reply(&c->ssl, resp, sizeof(resp)) != 220) return false;
    if (ftps_cmd(&c->ssl, "USER bblp\r\n", resp, sizeof(resp)) != 331) return false;

    char pass_cmd[48];
    snprintf(pass_cmd, sizeof(pass_cmd), "PASS %s\r\n", access_code);
    if (ftps_cmd(&c->ssl, pass_cmd, resp, sizeof(resp)) != 230) return false;

    ftps_cmd(&c->ssl, "PBSZ 0\r\n", resp, sizeof(resp));
    ftps_cmd(&c->ssl, "PROT P\r\n", resp, sizeof(resp));
    ftps_cmd(&c->ssl, "TYPE I\r\n", resp, sizeof(resp));
    return true;
}

static void ftps_close(ftps_ctx_t *c)
{
    mbedtls_ssl_close_notify(&c->ssl);
    mbedtls_net_free(&c->net);
    mbedtls_ssl_session_free(&c->session);
    mbedtls_ssl_free(&c->ssl);
    mbedtls_ssl_config_free(&c->conf);
    mbedtls_ctr_drbg_free(&c->ctr_drbg);
    mbedtls_entropy_free(&c->entropy);
}

static bool ftps_size(ftps_ctx_t *c, const char *path, size_t *out_size)
{
    char cmd[192], resp[256];
    snprintf(cmd, sizeof(cmd), "SIZE %s\r\n", path);
    if (ftps_cmd(&c->ssl, cmd, resp, sizeof(resp)) == 213) {
        const char *sp = strchr(resp, ' ');
        if (sp) {
            *out_size = (size_t)strtoull(sp + 1, NULL, 10);
            return (*out_size > 0);
        }
    }
    return false;
}

static size_t ftps_retr_range(ftps_ctx_t *c, const char *path, size_t offset,
                              uint8_t *dst, size_t max_bytes)
{
    char cmd[192], resp[256];
    if (ftps_cmd(&c->ssl, "PASV\r\n", resp, sizeof(resp)) != 227) {
        return 0;
    }
    const char *lp = strchr(resp, '(');
    if (!lp) return 0;
    int h1, h2, h3, h4, p1, p2;
    if (sscanf(lp + 1, "%d,%d,%d,%d,%d,%d", &h1, &h2, &h3, &h4, &p1, &p2) != 6) {
        return 0;
    }
    int dport = p1 * 256 + p2;

    if (offset > 0) {
        snprintf(cmd, sizeof(cmd), "REST %u\r\n", (unsigned)offset);
        int rc = ftps_cmd(&c->ssl, cmd, resp, sizeof(resp));
        if (rc != 350) return 0;
    }

    int dsock = tcp_connect_timeout(c->ip, dport, 5000);
    if (dsock < 0) return 0;

    snprintf(cmd, sizeof(cmd), "RETR %s\r\n", path);
    int rcode = ftps_cmd(&c->ssl, cmd, resp, sizeof(resp));
    if (rcode != 150 && rcode != 125) {
        close(dsock);
        return 0;
    }

    mbedtls_net_context dnet;
    mbedtls_ssl_context dssl;
    mbedtls_net_init(&dnet);
    mbedtls_ssl_init(&dssl);
    dnet.fd = dsock;

    size_t got = 0;
    if (mbedtls_ssl_setup(&dssl, &c->conf) == 0) {
        if (c->has_session) {
            mbedtls_ssl_set_session(&dssl, &c->session);
        }
        mbedtls_ssl_set_bio(&dssl, &dnet, mbedtls_net_send, mbedtls_net_recv, NULL);
        int hs;
        while ((hs = mbedtls_ssl_handshake(&dssl)) != 0) {
            if (hs != MBEDTLS_ERR_SSL_WANT_READ && hs != MBEDTLS_ERR_SSL_WANT_WRITE) break;
        }
        if (hs == 0) {
            while (got < max_bytes) {
                int r = mbedtls_ssl_read(&dssl, dst + got, max_bytes - got);
                if (r > 0) got += (size_t)r;
                else if (r == MBEDTLS_ERR_SSL_WANT_READ || r == MBEDTLS_ERR_SSL_WANT_WRITE) continue;
                else break;
            }
        }
    }

    mbedtls_ssl_close_notify(&dssl);
    mbedtls_net_free(&dnet);
    mbedtls_ssl_free(&dssl);

    /* Drain final 226 / 426 control reply */
    ftps_read_reply(&c->ssl, resp, sizeof(resp));
    return got;
}

/* ---------------- ZIP Central Directory Parser ---------------- */
typedef struct {
    bool     found;
    int      priority;
    uint16_t method;
    uint32_t comp_size;
    uint32_t uncomp_size;
    uint32_t local_off;
} zip_entry_t;

static int score_thumb_name(const char *name, int plate_idx)
{
    char top1[48], target1[48], target2[48];
    snprintf(top1, sizeof(top1), "Metadata/top_%d.png", plate_idx);
    snprintf(target1, sizeof(target1), "Metadata/plate_%d_small.png", plate_idx);
    snprintf(target2, sizeof(target2), "Metadata/plate_%d.png", plate_idx);

    /* Prioritize top-down layer/plate preview for Current Layer view */
    if (strcasecmp(name, top1) == 0) return 110;
    if (strcasecmp(name, "Metadata/top_1.png") == 0) return 105;
    if (strcasecmp(name, target1) == 0) return 100;
    if (strcasecmp(name, target2) == 0) return 90;
    if (strcasecmp(name, "Metadata/plate_1_small.png") == 0) return 80;
    if (strcasecmp(name, "Metadata/plate_1.png") == 0) return 70;
    if (strcasecmp(name, "Metadata/thumbnail.png") == 0) return 60;
    if (strncasecmp(name, "Metadata/", 9) == 0 && strstr(name, ".png") != NULL) return 40;
    return 0;
}

static bool find_thumb_in_tail(const uint8_t *tail, size_t tail_len, size_t tail_file_off,
                               int plate_idx, zip_entry_t *best)
{
    memset(best, 0, sizeof(*best));
    if (tail_len < 22) return false;

    /* Find End of Central Directory (PK\x05\x06) */
    int eocd = -1;
    for (int i = (int)tail_len - 22; i >= 0; i--) {
        if (rd32(tail + i) == 0x06054b50U) {
            eocd = i;
            break;
        }
    }
    if (eocd < 0) return false;

    uint32_t cd_size = rd32(tail + eocd + 12);
    uint32_t cd_off  = rd32(tail + eocd + 16);
    if (cd_off < tail_file_off) return false;

    size_t pos = cd_off - tail_file_off;
    size_t end = pos + cd_size;
    if (end > tail_len) end = tail_len;

    while (pos + 46 <= end) {
        if (rd32(tail + pos) != 0x02014b50U) break;
        uint16_t method  = rd16(tail + pos + 10);
        uint32_t csize   = rd32(tail + pos + 20);
        uint32_t usize   = rd32(tail + pos + 24);
        uint16_t nlen    = rd16(tail + pos + 28);
        uint16_t xlen    = rd16(tail + pos + 30);
        uint16_t clen    = rd16(tail + pos + 32);
        uint32_t loff    = rd32(tail + pos + 42);

        if (pos + 46 + nlen > end) break;
        char fname[96] = {0};
        size_t cp = nlen < sizeof(fname) - 1 ? nlen : sizeof(fname) - 1;
        memcpy(fname, tail + pos + 46, cp);

        int score = score_thumb_name(fname, plate_idx);
        if (score > best->priority && (method == 0 || method == 8) &&
            csize > 0 && csize < THUMB_ENTRY_MAX && usize > 0 && usize < THUMB_PNG_MAX) {
            best->found       = true;
            best->priority    = score;
            best->method      = method;
            best->comp_size   = csize;
            best->uncomp_size = usize;
            best->local_off   = loff;
        }
        pos += 46 + nlen + xlen + clen;
    }
    return best->found;
}

/* ---------------- Live Bambu Camera Snapshot (TLS Port 6000) ---------------- */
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

static bool ssl_read_exact(mbedtls_ssl_context *ssl, uint8_t *dst, size_t len)
{
    size_t got = 0;
    while (got < len) {
        int r = mbedtls_ssl_read(ssl, dst + got, len - got);
        if (r > 0) got += (size_t)r;
        else if (r == MBEDTLS_ERR_SSL_WANT_READ || r == MBEDTLS_ERR_SSL_WANT_WRITE) continue;
        else return false;
    }
    return true;
}

static bool fetch_camera_jpeg(const bambu_printer_cfg_t *cfg)
{
    mbedtls_net_context      net;
    mbedtls_ssl_context      ssl;
    mbedtls_ssl_config       conf;
    mbedtls_entropy_context  entropy;
    mbedtls_ctr_drbg_context ctr_drbg;

    mbedtls_net_init(&net);
    mbedtls_ssl_init(&ssl);
    mbedtls_ssl_config_init(&conf);
    mbedtls_entropy_init(&entropy);
    mbedtls_ctr_drbg_init(&ctr_drbg);

    bool ok = false;
    uint8_t *jpg = NULL;

    do {
        if (mbedtls_ctr_drbg_seed(&ctr_drbg, mbedtls_entropy_func, &entropy, NULL, 0) != 0) break;
        if (mbedtls_ssl_config_defaults(&conf, MBEDTLS_SSL_IS_CLIENT,
                                        MBEDTLS_SSL_TRANSPORT_STREAM, MBEDTLS_SSL_PRESET_DEFAULT) != 0) break;
        mbedtls_ssl_conf_authmode(&conf, MBEDTLS_SSL_VERIFY_NONE);
        mbedtls_ssl_conf_rng(&conf, mbedtls_ctr_drbg_random, &ctr_drbg);

        int sock = tcp_connect_timeout(cfg->ip, 6000, 4000);
        if (sock < 0) break;
        net.fd = sock;

        if (mbedtls_ssl_setup(&ssl, &conf) != 0) break;
        mbedtls_ssl_set_bio(&ssl, &net, mbedtls_net_send, mbedtls_net_recv, NULL);

        int ret;
        while ((ret = mbedtls_ssl_handshake(&ssl)) != 0) {
            if (ret != MBEDTLS_ERR_SSL_WANT_READ && ret != MBEDTLS_ERR_SSL_WANT_WRITE) break;
        }
        if (ret != 0) break;

        /* 80-byte Bambu P1/A1 camera auth packet */
        uint8_t auth[80] = {0};
        auth[0] = 0x40;               /* payload_size = 64 */
        auth[4] = 0x00; auth[5] = 0x30; /* cmd = 0x3000 */
        memcpy(auth + 16, "bblp", 4);
        strncpy((char *)(auth + 48), cfg->access_code, 31);

        size_t sent = 0;
        while (sent < sizeof(auth)) {
            int w = mbedtls_ssl_write(&ssl, auth + sent, sizeof(auth) - sent);
            if (w <= 0) { sent = 0; break; }
            sent += (size_t)w;
        }
        if (sent != sizeof(auth)) break;

        /* Read 16-byte frame header */
        uint8_t hdr[16] = {0};
        if (!ssl_read_exact(&ssl, hdr, sizeof(hdr))) break;
        uint32_t jlen = rd32(hdr);
        if (jlen < 100 || jlen > THUMB_JPG_MAX) {
            ESP_LOGW(TAG, "Unexpected camera JPEG size: %lu", (unsigned long)jlen);
            break;
        }

        jpg = heap_caps_malloc(jlen, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
        if (!jpg) break;
        if (!ssl_read_exact(&ssl, jpg, jlen)) {
            free(jpg);
            jpg = NULL;
            break;
        }

        uint16_t w = 0, h = 0;
        if (!parse_jpeg_dimensions(jpg, jlen, &w, &h)) {
            free(jpg);
            jpg = NULL;
            break;
        }

        /* Ensure JFIF APP0 header right after SOI so LVGL lv_sjpg.c accepts the JPEG */
        static const uint8_t jfif_sig[10] = { 0xFF, 0xD8, 0xFF, 0xE0, 0x00, 0x10, 'J', 'F', 'I', 'F' };
        static const uint8_t jfif_app0[18] = {
            0xFF, 0xE0, 0x00, 0x10, 'J', 'F', 'I', 'F', 0x00,
            0x01, 0x01, 0x00, 0x00, 0x01, 0x00, 0x01, 0x00, 0x00
        };
        size_t final_len = jlen;
        if (jlen < sizeof(jfif_sig) || memcmp(jpg, jfif_sig, sizeof(jfif_sig)) != 0) {
            uint8_t *j2 = heap_caps_malloc(jlen + sizeof(jfif_app0), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
            if (j2) {
                j2[0] = 0xFF; j2[1] = 0xD8;
                memcpy(j2 + 2, jfif_app0, sizeof(jfif_app0));
                memcpy(j2 + 2 + sizeof(jfif_app0), jpg + 2, jlen - 2);
                free(jpg);
                jpg = j2;
                final_len = jlen + sizeof(jfif_app0);
            }
        }

        xSemaphoreTake(s_lock, portMAX_DELAY);
        free(s_img_buf);
        s_img_buf = jpg;
        s_img_len = final_len;
        s_is_jpeg = true;
        s_img_w   = w;
        s_img_h   = h;
        s_ver++;
        xSemaphoreGive(s_lock);

        ESP_LOGI(TAG, "Live camera frame captured from %s: %ux%u JPEG (%lu bytes, ver=%lu)",
                 cfg->ip, w, h, (unsigned long)jlen, (unsigned long)s_ver);
        ok = true;
    } while (0);

    mbedtls_ssl_close_notify(&ssl);
    mbedtls_net_free(&net);
    mbedtls_ssl_free(&ssl);
    mbedtls_ssl_config_free(&conf);
    mbedtls_ctr_drbg_free(&ctr_drbg);
    mbedtls_entropy_free(&entropy);
    return ok;
}

static void fetch_thumbnail_job(const thumb_req_t *req)
{
    /* When Bambuddy is enabled, always fetch the print thumbnail from Bambuddy */
    if (bambuddy_client_is_enabled()) {
        uint8_t *img = NULL;
        size_t len = 0;
        if (bambuddy_client_fetch_thumbnail(req->cfg.serial, req->cfg.ip, req->cfg.name,
                                            &img, &len) == ESP_OK) {
            const uint8_t png_sig[8] = { 0x89, 'P', 'N', 'G', 0x0D, 0x0A, 0x1A, 0x0A };
            uint16_t w = 0, h = 0;
            bool is_jpeg = false;
            bool valid = false;

            if (len >= 24 && memcmp(img, png_sig, 8) == 0) {
                w = (uint16_t)rd32be(img + 16);
                h = (uint16_t)rd32be(img + 20);
                is_jpeg = false;
                valid = (w > 0 && h > 0);
            } else if (parse_jpeg_dimensions(img, len, &w, &h)) {
                is_jpeg = true;
                valid = true;
            }

            if (valid) {
                xSemaphoreTake(s_lock, portMAX_DELAY);
                free(s_img_buf);
                s_img_buf = img;
                s_img_len = len;
                s_is_jpeg = is_jpeg;
                s_img_w   = w;
                s_img_h   = h;
                snprintf(s_last_key, sizeof(s_last_key), "buddy|%s|%s|%d",
                         req->cfg.ip, req->subtask, req->plate_idx);
                s_ver++;
                xSemaphoreGive(s_lock);

                ESP_LOGI(TAG, "Bambuddy thumbnail ready: %ux%u %s (%u bytes, ver=%lu)",
                         w, h, is_jpeg ? "JPEG" : "PNG", (unsigned)len, (unsigned long)s_ver);
            } else {
                free(img);
            }
        }
        return;
    }

    /* Buddy disabled: fetch directly from the printer (live camera port 6000 -> FTPS .3mf port 990) */
    if (fetch_camera_jpeg(&req->cfg)) {
        return;
    }

    /* 2. Fallback to FTPS .3mf top/plate PNG (port 990) */
    ftps_ctx_t ftps;
    if (!ftps_connect(&ftps, req->cfg.ip, req->cfg.access_code)) {
        ESP_LOGW(TAG, "FTPS connect failed to %s:990", req->cfg.ip);
        ftps_close(&ftps);
        return;
    }

    /* Try candidate .3mf paths on the printer SD card */
    char paths[5][140];
    int npaths = 0;
    if (req->subtask[0]) {
        snprintf(paths[npaths++], sizeof(paths[0]), "/%s.3mf", req->subtask);
        snprintf(paths[npaths++], sizeof(paths[0]), "/%s.gcode.3mf", req->subtask);
        snprintf(paths[npaths++], sizeof(paths[0]), "/cache/%s.3mf", req->subtask);
        snprintf(paths[npaths++], sizeof(paths[0]), "/cache/%s.gcode.3mf", req->subtask);
    }
    if (req->gcode_file[0] && strstr(req->gcode_file, ".3mf") != NULL && npaths < 5) {
        if (req->gcode_file[0] == '/') snprintf(paths[npaths++], sizeof(paths[0]), "%s", req->gcode_file);
        else                           snprintf(paths[npaths++], sizeof(paths[0]), "/%s", req->gcode_file);
    }

    const char *found_path = NULL;
    size_t file_size = 0;
    for (int i = 0; i < npaths; i++) {
        if (ftps_size(&ftps, paths[i], &file_size)) {
            found_path = paths[i];
            break;
        }
    }

    if (!found_path) {
        ESP_LOGI(TAG, "No matching .3mf found via FTPS for '%s'", req->subtask);
        ftps_close(&ftps);
        return;
    }

    ESP_LOGI(TAG, "Found %s (%u bytes), reading ZIP directory...", found_path, (unsigned)file_size);

    size_t tail_off = (file_size > THUMB_TAIL_MAX) ? (file_size - THUMB_TAIL_MAX) : 0;
    size_t tail_req = file_size - tail_off;
    uint8_t *tail = heap_caps_malloc(tail_req, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!tail) {
        ftps_close(&ftps);
        return;
    }

    size_t tail_got = ftps_retr_range(&ftps, found_path, tail_off, tail, tail_req);
    zip_entry_t entry;
    bool ok = find_thumb_in_tail(tail, tail_got, tail_off, req->plate_idx, &entry);
    free(tail);

    if (!ok) {
        ESP_LOGW(TAG, "No plate PNG found in %s ZIP directory", found_path);
        ftps_close(&ftps);
        return;
    }

    size_t fetch_sz = 30 + 256 + entry.comp_size;
    if (fetch_sz > THUMB_ENTRY_MAX) fetch_sz = THUMB_ENTRY_MAX;
    uint8_t *raw = heap_caps_malloc(fetch_sz, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!raw) {
        ftps_close(&ftps);
        return;
    }

    size_t raw_got = ftps_retr_range(&ftps, found_path, entry.local_off, raw, fetch_sz);
    ftps_close(&ftps);

    if (raw_got < 30 || rd32(raw) != 0x04034b50U) {
        free(raw);
        return;
    }
    size_t data_off = 30 + rd16(raw + 26) + rd16(raw + 28);
    if (data_off + entry.comp_size > raw_got) {
        free(raw);
        return;
    }

    uint8_t *png = heap_caps_malloc(entry.uncomp_size, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!png) {
        free(raw);
        return;
    }

    size_t out_len = 0;
    if (entry.method == 0) {
        memcpy(png, raw + data_off, entry.uncomp_size);
        out_len = entry.uncomp_size;
    } else if (entry.method == 8) {
        out_len = tinfl_decompress_mem_to_mem(png, entry.uncomp_size,
                                              raw + data_off, entry.comp_size, 0);
        if (out_len == TINFL_DECOMPRESS_MEM_TO_MEM_FAILED) {
            out_len = 0;
        }
    }
    free(raw);

    /* Validate PNG signature + IHDR */
    const uint8_t png_sig[8] = { 0x89, 'P', 'N', 'G', 0x0D, 0x0A, 0x1A, 0x0A };
    if (out_len < 24 || memcmp(png, png_sig, 8) != 0) {
        ESP_LOGW(TAG, "Extracted thumbnail is not a valid PNG (len=%u)", (unsigned)out_len);
        free(png);
        return;
    }

    uint16_t w = (uint16_t)rd32be(png + 16);
    uint16_t h = (uint16_t)rd32be(png + 20);

    xSemaphoreTake(s_lock, portMAX_DELAY);
    free(s_img_buf);
    s_img_buf = png;
    s_img_len = out_len;
    s_is_jpeg = false;
    s_img_w   = w;
    s_img_h   = h;
    s_ver++;
    xSemaphoreGive(s_lock);

    ESP_LOGI(TAG, "FTPS thumbnail ready: %ux%u PNG (%u bytes, ver=%lu)",
             w, h, (unsigned)out_len, (unsigned long)s_ver);
}

static void thumb_task(void *arg)
{
    (void)arg;
    while (1) {
        xSemaphoreTake(s_wake_sem, portMAX_DELAY);
        thumb_req_t req;
        xSemaphoreTake(s_lock, portMAX_DELAY);
        if (!s_has_req) {
            xSemaphoreGive(s_lock);
            continue;
        }
        req = s_pending;
        s_has_req = false;
        s_loading = true;
        xSemaphoreGive(s_lock);

        fetch_thumbnail_job(&req);

        xSemaphoreTake(s_lock, portMAX_DELAY);
        s_loading = false;
        xSemaphoreGive(s_lock);
    }
}

esp_err_t bambu_thumb_init(void)
{
    s_lock     = xSemaphoreCreateMutex();
    s_wake_sem = xSemaphoreCreateBinary();
    xTaskCreatePinnedToCore(thumb_task, "bambu_thumb", 10240, NULL, 2, NULL, 0);
    return ESP_OK;
}

void bambu_thumb_request(const bambu_printer_cfg_t *cfg, const char *subtask,
                         const char *gcode_file, int plate_idx, int layer_num, bool force)
{
    if (!s_lock || !cfg || !cfg->configured) return;
    bool buddy = bambuddy_client_is_enabled();
    char key[140];

    xSemaphoreTake(s_lock, portMAX_DELAY);
    /* When Buddy is enabled, cache the cover per print job once loaded; retry on layer change if not yet loaded */
    if (buddy && s_img_buf != NULL) {
        snprintf(key, sizeof(key), "buddy|%s|%s|%d", cfg->ip, subtask ? subtask : "", plate_idx);
    } else {
        snprintf(key, sizeof(key), "%s|%s|%d|%d", cfg->ip, subtask ? subtask : "", plate_idx, layer_num);
    }
    if (!force && strcmp(s_last_key, key) == 0) {
        xSemaphoreGive(s_lock);
        return;
    }
    strncpy(s_last_key, key, sizeof(s_last_key) - 1);
    s_pending.cfg = *cfg;
    strncpy(s_pending.subtask, subtask ? subtask : "", sizeof(s_pending.subtask) - 1);
    strncpy(s_pending.gcode_file, gcode_file ? gcode_file : "", sizeof(s_pending.gcode_file) - 1);
    s_pending.plate_idx = plate_idx > 0 ? plate_idx : 1;
    s_pending.layer_num = layer_num;
    s_has_req = true;
    xSemaphoreGive(s_lock);

    xSemaphoreGive(s_wake_sem);
}

void bambu_thumb_clear(void)
{
    if (!s_lock) return;
    xSemaphoreTake(s_lock, portMAX_DELAY);
    free(s_img_buf);
    s_img_buf = NULL;
    s_img_len = 0;
    s_is_jpeg = false;
    s_img_w = 0;
    s_img_h = 0;
    s_last_key[0] = '\0';
    s_ver++;
    xSemaphoreGive(s_lock);
}

void bambu_thumb_get_status(bool *ready, bool *loading, bool *is_jpeg, uint32_t *ver,
                            uint16_t *width, uint16_t *height)
{
    if (!s_lock) return;
    xSemaphoreTake(s_lock, portMAX_DELAY);
    if (ready)   *ready   = (s_img_buf != NULL && s_img_len > 0);
    if (loading) *loading = s_loading;
    if (is_jpeg) *is_jpeg = s_is_jpeg;
    if (ver)     *ver     = s_ver;
    if (width)   *width   = s_img_w;
    if (height)  *height  = s_img_h;
    xSemaphoreGive(s_lock);
}

esp_err_t bambu_thumb_copy_image(uint8_t **out_buf, size_t *out_len, bool *out_is_jpeg)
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
    if (out_is_jpeg) *out_is_jpeg = s_is_jpeg;
    xSemaphoreGive(s_lock);
    return ESP_OK;
}
