/* The app protocol over TCP on the local network (protocol.md "Wi-Fi"). One client at a time. A session starts
 * with a key handshake: only a device that set an app key over BLE (APP_KEY_SET) gets in, and every frame then
 * carries a truncated HMAC-SHA-256 tag under a per-session key. Peers outside the station's subnet are refused. */
#include "wifi_link.h"
#include <string.h>
#include "applink.h"
#include "esp_log.h"
#include "esp_random.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "lwip/sockets.h"
#include "mbedtls/md.h"
#include "netif.h"
#include "proto_cmd.h"

static const char *TAG = "wifilink";

#define MAGIC        "HLW1"
#define NONCE        16
#define TAG_LEN      16
#define IDLE_S       60
#define SEND_TIMEOUT_S 2

static int s_sock = -1;
static uint8_t s_session[32];
static uint64_t s_tx_ctr;
static SemaphoreHandle_t s_tx_mx;

static void hmac(const uint8_t *key, const uint8_t *a, size_t an, const uint8_t *b, size_t bn, const uint8_t *c,
                 size_t cn, uint8_t out[32]) {
    mbedtls_md_context_t m;
    mbedtls_md_init(&m);
    mbedtls_md_setup(&m, mbedtls_md_info_from_type(MBEDTLS_MD_SHA256), 1);
    mbedtls_md_hmac_starts(&m, key, 32);
    mbedtls_md_hmac_update(&m, a, an);
    if (bn) mbedtls_md_hmac_update(&m, b, bn);
    if (cn) mbedtls_md_hmac_update(&m, c, cn);
    mbedtls_md_hmac_finish(&m, out);
    mbedtls_md_free(&m);
}
static bool same(const uint8_t *a, const uint8_t *b, size_t n) {
    uint8_t d = 0;
    for (size_t i = 0; i < n; i++) d |= a[i] ^ b[i];
    return d == 0;
}
static bool rd(int s, void *p, size_t n) {
    uint8_t *q = p;
    while (n) {
        int r = recv(s, q, n, 0);
        if (r <= 0) return false;
        q += r; n -= (size_t)r;
    }
    return true;
}
static bool wr(int s, const void *p, size_t n) {
    const uint8_t *q = p;
    while (n) {
        int r = send(s, q, n, 0);
        if (r <= 0) return false;
        q += r; n -= (size_t)r;
    }
    return true;
}
/* tag = HMAC(session, dir || counter LE || frame)[0..16] */
static void frame_tag(uint8_t dir, uint64_t ctr, const uint8_t *f, size_t n, uint8_t out[TAG_LEN]) {
    uint8_t hdr[9] = { dir };
    for (int i = 0; i < 8; i++) hdr[1 + i] = (uint8_t)(ctr >> (8 * i));
    uint8_t full[32];
    hmac(s_session, hdr, sizeof hdr, f, n, NULL, 0, full);
    memcpy(out, full, TAG_LEN);
}

static uint32_t s_gen;                       /* the session applink_up numbered; 0 = none (I5) */
static int send_frame(int link, uint32_t gen, const uint8_t *f, size_t n) {
    (void)link;
    xSemaphoreTake(s_tx_mx, portMAX_DELAY);
    int rc = -1;
    if (s_sock >= 0 && gen == s_gen) {           /* a frame of an ended session never enters the next one */
        uint8_t t[TAG_LEN];
        frame_tag('S', s_tx_ctr++, f, n, t);
        rc = wr(s_sock, f, n) && wr(s_sock, t, TAG_LEN) ? 0 : -1;
        /* A peer that stops reading must not hold the protocol task (review I12): with SO_SNDTIMEO the send fails
         * after 2 s and the session ends here; the receive loop then sees the shutdown and posts the link down. */
        if (rc) shutdown(s_sock, SHUT_RDWR);
    }
    xSemaphoreGive(s_tx_mx);
    return rc;
}

/* Returns the bond address of the proven key, or false. */
static bool handshake(int s, uint8_t peer[7]) {
    uint8_t m[4 + NONCE], nc[NONCE], ns[NONCE], proof[32], want[32], key[32];
    if (!rd(s, m, sizeof m) || memcmp(m, MAGIC, 4)) return false;
    memcpy(nc, m + 4, NONCE);
    esp_fill_random(ns, NONCE);
    memcpy(m + 4, ns, NONCE);
    if (!wr(s, m, sizeof m) || !rd(s, proof, sizeof proof)) return false;
    bool found = false;
    for (int i = 0; i < PAIR_MAX_BONDS && !found; i++) {
        if (!applink_app_key_at(i, peer, key)) continue;
        hmac(key, (const uint8_t *)"client", 6, nc, NONCE, ns, NONCE, want);
        found = same(want, proof, 32);
    }
    if (!found) { memset(key, 0, sizeof key); return false; }
    hmac(key, (const uint8_t *)"stick", 5, ns, NONCE, nc, NONCE, want);
    hmac(key, (const uint8_t *)"session", 7, nc, NONCE, ns, NONCE, s_session);
    memset(key, 0, sizeof key);
    return wr(s, want, 32);
}

static void serve(int s) {
    static uint8_t f[PF_HDR + PF_MAX_BODY + TAG_LEN];
    uint8_t peer[7];
    struct timeval tv = { .tv_sec = 10 }, stv = { .tv_sec = SEND_TIMEOUT_S };
    setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof tv);
    setsockopt(s, SOL_SOCKET, SO_SNDTIMEO, &stv, sizeof stv);
    if (!handshake(s, peer)) { ESP_LOGW(TAG, "handshake refused"); return; }
    tv.tv_sec = IDLE_S;
    setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof tv);
    xSemaphoreTake(s_tx_mx, portMAX_DELAY);
    s_tx_ctr = 0;
    s_sock = s;
    s_gen = applink_up(AL_LINK_WIFI, send_frame, 0, true, peer);
    xSemaphoreGive(s_tx_mx);
    uint64_t rx_ctr = 0;
    for (;;) {
        if (!rd(s, f, PF_HDR)) break;
        size_t len = (size_t)(f[6] | f[7] << 8);
        if (len > PF_MAX_BODY || !rd(s, f + PF_HDR, len + TAG_LEN)) break;
        uint8_t t[TAG_LEN];
        frame_tag('A', rx_ctr++, f, PF_HDR + len, t);
        if (!same(t, f + PF_HDR + len, TAG_LEN)) { ESP_LOGW(TAG, "bad frame tag: closing"); break; }
        if (!applink_cmd(AL_LINK_WIFI, f, PF_HDR + len, 5000)) break;   /* a slow card back-pressures TCP here */
    }
    applink_down(AL_LINK_WIFI);                  /* an open transfer is aborted and the disk goes back */
    xSemaphoreTake(s_tx_mx, portMAX_DELAY);
    s_sock = -1;
    s_gen = 0;
    xSemaphoreGive(s_tx_mx);
    memset(s_session, 0, sizeof s_session);
}

static void task(void *arg) {
    (void)arg;
    /* The TCP/IP stack starts with Wi-Fi (netif.c, only once switched on): no socket before that. */
    while (net_state() == NET_OFF) vTaskDelay(pdMS_TO_TICKS(1000));
    int ls = socket(AF_INET, SOCK_STREAM, IPPROTO_IP);
    struct sockaddr_in a = { .sin_family = AF_INET, .sin_port = htons(NET_APP_PORT), .sin_addr.s_addr = htonl(INADDR_ANY) };
    int one = 1;
    setsockopt(ls, SOL_SOCKET, SO_REUSEADDR, &one, sizeof one);
    if (ls < 0 || bind(ls, (struct sockaddr *)&a, sizeof a) != 0 || listen(ls, 1) != 0) {
        ESP_LOGE(TAG, "listen on %d failed", NET_APP_PORT);
        vTaskDelete(NULL);
        return;
    }
    for (;;) {
        struct sockaddr_in p;
        socklen_t pl = sizeof p;
        int s = accept(ls, (struct sockaddr *)&p, &pl);
        if (s < 0) { vTaskDelay(pdMS_TO_TICKS(500)); continue; }
        if (!net_on() || !net_local_peer(p.sin_addr.s_addr)) { close(s); continue; }   /* LAN only, and only when on */
        serve(s);
        shutdown(s, SHUT_RDWR);
        close(s);
    }
}

static proto_result_t svc_wifi_set(void *c, const char *ssid, const char *pw) {
    (void)c;
    return net_apply_credentials(ssid, pw) == ESP_OK ? PR_OK : PR_INTERNAL;
}
static uint8_t svc_wifi_enable(void *c, bool on) { (void)c; return net_app_enable(on); }
static uint8_t svc_wifi_state(void *c) { (void)c; return (uint8_t)net_state(); }

void wifi_link_services(pc_store_t *s) {
    s->wifi_set = svc_wifi_set;
    s->wifi_enable = svc_wifi_enable;
    s->wifi_state = svc_wifi_state;
}

void wifi_link_start(void) {
    s_tx_mx = xSemaphoreCreateMutex();
    xTaskCreatePinnedToCore(task, "wifilink", 6144, NULL, 4, NULL, 1);
}
