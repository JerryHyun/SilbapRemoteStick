/* The app protocol over TCP on the local network (protocol.md "Wi-Fi"). One session at a time; who gets the
 * handshake slot is decided by wifi_accept.c (total deadline, newcomers displace slow unauthenticated peers). A session starts
 * with a key handshake: only a device that set an app key over BLE (APP_KEY_SET) gets in, and every frame then
 * carries a truncated HMAC-SHA-256 tag under a per-session key. Peers outside the station's subnet are refused. */
#include "wifi_link.h"
#include <errno.h>
#include <string.h>
#include "applink.h"
#include "esp_log.h"
#include "esp_random.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "lwip/sockets.h"
#include "mbedtls/md.h"
#include "netif.h"
#include "proto_cmd.h"
#include "wifi_accept.h"
#include "wifi_session.h"
#include <fcntl.h>

static const char *TAG = "wifilink";

#define MAGIC        "HLW1"
#define NONCE        WS_NONCE
#define TAG_LEN      WS_TAG
#define IDLE_S       60
#define SEND_TIMEOUT_S 2

static int s_sock = -1;
static ws_t s_ws;                                /* the session's key and counters (wifi_session.c) */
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
static uint32_t s_gen;                       /* the session applink_up numbered; 0 = none (I5) */
static int send_frame(int link, uint32_t gen, const uint8_t *f, size_t n) {
    (void)link;
    xSemaphoreTake(s_tx_mx, portMAX_DELAY);
    int rc = -1;
    if (s_sock >= 0 && gen == s_gen) {           /* a frame of an ended session never enters the next one */
        uint8_t t[TAG_LEN];
        ws_tx(&s_ws, f, n, t);
        rc = wr(s_sock, f, n) && wr(s_sock, t, TAG_LEN) ? 0 : -1;
        /* A peer that stops reading must not hold the protocol task (review I12): with SO_SNDTIMEO the send fails
         * after 2 s and the session ends here; the receive loop then sees the shutdown and posts the link down. */
        if (rc) shutdown(s_sock, SHUT_RDWR);
    }
    xSemaphoreGive(s_tx_mx);
    return rc;
}

static bool key_at(int i, uint8_t peer[7], uint8_t key[32]) { return applink_app_key_at(i, peer, key); }

static uint32_t now_ms(void) { return (uint32_t)(esp_timer_get_time() / 1000); }

static wa_t s_wa;                                /* only the accept task touches it */

static void close_all(const int *fds, int n) {
    for (int i = 0; i < n; i++) { shutdown(fds[i], SHUT_RDWR); close(fds[i]); }
}
/* Takes one connection off the listen socket into the accept table (LAN only, and only when on). */
static void take_one(int ls) {
    struct sockaddr_in p;
    socklen_t pl = sizeof p;
    int s = accept(ls, (struct sockaddr *)&p, &pl);
    if (s < 0) return;
    if (!net_on() || !net_local_peer(p.sin_addr.s_addr)) { close(s); return; }
    int cl[WA_SLOTS + 1];
    close_all(cl, wa_arrive(&s_wa, s, p.sin_addr.s_addr, now_ms(), cl));
}
/* Waits up to `ms` for the listen socket and, if `s` >= 0, for `s`; returns select()'s answer. */
static int wait_fds(int ls, int s, uint32_t ms, bool *ls_ready, bool *s_ready) {
    fd_set rs;
    FD_ZERO(&rs);
    FD_SET(ls, &rs);
    if (s >= 0) FD_SET(s, &rs);
    struct timeval tv = { .tv_sec = (time_t)(ms / 1000), .tv_usec = (suseconds_t)(ms % 1000) * 1000 };
    int r = select((s > ls ? s : ls) + 1, &rs, NULL, NULL, &tv);
    *ls_ready = r > 0 && FD_ISSET(ls, &rs);
    *s_ready = r > 0 && s >= 0 && FD_ISSET(s, &rs);
    return r;
}
/* Reads n bytes inside the handshake's one total deadline. Newcomers are taken in meanwhile. False: closed, timed
 * out, displaced (wa_preempt) or replaced by a reconnect of the same peer; the caller then ends this attempt. */
static bool rd_dl(int ls, int s, void *p, size_t n) {
    uint8_t *q = p;
    while (n) {
        uint32_t now = now_ms();
        if (wa_current(&s_wa) != s || wa_timed_out(&s_wa, now) || wa_preempt(&s_wa, now)) return false;
        bool lr, sr;
        if (wait_fds(ls, s, wa_wake_ms(&s_wa, now) + 1, &lr, &sr) < 0) return false;
        if (lr) take_one(ls);
        if (sr) {
            int r = recv(s, q, n, MSG_DONTWAIT);
            if (r == 0 || (r < 0 && errno != EWOULDBLOCK && errno != EAGAIN)) return false;
            if (r > 0) { q += r; n -= (size_t)r; }
        }
    }
    return wa_current(&s_wa) == s;
}

/* Returns the bond address of the proven key, or false (wifi_session.c decides). */
static bool handshake(int ls, int s, uint8_t peer[7]) {
    uint8_t m[4 + NONCE], nc[NONCE], ns[NONCE], proof[32], reply[32];
    if (!rd_dl(ls, s, m, sizeof m) || memcmp(m, MAGIC, 4)) return false;
    memcpy(nc, m + 4, NONCE);
    esp_fill_random(ns, NONCE);
    memcpy(m + 4, ns, NONCE);
    if (!wr(s, m, sizeof m) || !rd_dl(ls, s, proof, sizeof proof)) return false;
    xSemaphoreTake(s_tx_mx, portMAX_DELAY);
    bool ok = ws_accept(&s_ws, nc, ns, proof, key_at, PAIR_MAX_BONDS, peer, reply);
    xSemaphoreGive(s_tx_mx);
    return ok && wr(s, reply, 32);
}

static void serve(int s, const uint8_t peer[7]) {
    static uint8_t f[PF_HDR + PF_MAX_BODY + TAG_LEN];
    struct timeval tv = { .tv_sec = IDLE_S }, stv = { .tv_sec = SEND_TIMEOUT_S };
    setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof tv);
    setsockopt(s, SOL_SOCKET, SO_SNDTIMEO, &stv, sizeof stv);
    fcntl(s, F_SETFL, fcntl(s, F_GETFL, 0) & ~O_NONBLOCK);   /* blocking again for the session's reads */
    xSemaphoreTake(s_tx_mx, portMAX_DELAY);
    s_sock = s;
    s_gen = applink_up(AL_LINK_WIFI, send_frame, 0, true, peer);
    xSemaphoreGive(s_tx_mx);
    for (;;) {
        if (!rd(s, f, PF_HDR)) break;
        size_t len = (size_t)(f[6] | f[7] << 8);
        if (len > PF_MAX_BODY || !rd(s, f + PF_HDR, len + TAG_LEN)) break;
        if (!ws_rx(&s_ws, f, PF_HDR + len, f + PF_HDR + len)) { ESP_LOGW(TAG, "bad frame tag: closing"); break; }
        if (!applink_cmd(AL_LINK_WIFI, f, PF_HDR + len, 5000)) break;   /* a slow card back-pressures TCP here */
    }
    applink_down(AL_LINK_WIFI);                  /* an open transfer is aborted and the disk goes back */
    xSemaphoreTake(s_tx_mx, portMAX_DELAY);
    s_sock = -1;
    s_gen = 0;
    ws_close(&s_ws);
    xSemaphoreGive(s_tx_mx);
}

static void task(void *arg) {
    (void)arg;
    /* The TCP/IP stack starts with Wi-Fi (netif.c, only once switched on): no socket before that. */
    while (net_state() == NET_OFF) vTaskDelay(pdMS_TO_TICKS(1000));
    int ls = socket(AF_INET, SOCK_STREAM, IPPROTO_IP);
    struct sockaddr_in a = { .sin_family = AF_INET, .sin_port = htons(NET_APP_PORT), .sin_addr.s_addr = htonl(INADDR_ANY) };
    int one = 1;
    setsockopt(ls, SOL_SOCKET, SO_REUSEADDR, &one, sizeof one);
    if (ls < 0 || bind(ls, (struct sockaddr *)&a, sizeof a) != 0 || listen(ls, WA_SLOTS) != 0) {
        ESP_LOGE(TAG, "listen on %d failed", NET_APP_PORT);
        vTaskDelete(NULL);
        return;
    }
    fcntl(ls, F_SETFL, fcntl(ls, F_GETFL, 0) | O_NONBLOCK);
    wa_init(&s_wa);
    for (;;) {
        int cl[WA_SLOTS + 1];
        if (wa_current(&s_wa) < 0) {
            close_all(cl, wa_promote(&s_wa, now_ms(), cl));
            if (wa_current(&s_wa) < 0) {         /* idle: wait for a connection */
                bool lr, sr;
                wait_fds(ls, -1, 1000, &lr, &sr);
                if (lr) take_one(ls);
                continue;
            }
        }
        int s = wa_current(&s_wa);
        struct timeval stv = { .tv_sec = 1 };
        setsockopt(s, SOL_SOCKET, SO_SNDTIMEO, &stv, sizeof stv);
        fcntl(s, F_SETFL, fcntl(s, F_GETFL, 0) | O_NONBLOCK);
        uint8_t peer[7];
        bool ok = handshake(ls, s, peer);
        if (wa_current(&s_wa) != s) {            /* the same peer reconnected: its old fd is closed, go again */
            continue;
        }
        wa_finish(&s_wa);
        if (!ok) { ESP_LOGW(TAG, "handshake refused"); shutdown(s, SHUT_RDWR); close(s); continue; }
        close_all(cl, wa_drop_waiting(&s_wa, cl));   /* during a session newcomers retry; none displaces it */
        serve(s, peer);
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
static uint8_t svc_wifi_reason(void *c) { (void)c; return net_fail_reason(); }

void wifi_link_services(pc_store_t *s) {
    s->wifi_set = svc_wifi_set;
    s->wifi_enable = svc_wifi_enable;
    s->wifi_state = svc_wifi_state;
    s->wifi_reason = svc_wifi_reason;
}

void wifi_link_start(void) {
    s_tx_mx = xSemaphoreCreateMutex();
    ws_init(&s_ws, hmac);
    xTaskCreatePinnedToCore(task, "wifilink", 6144, NULL, 4, NULL, 1);
}
