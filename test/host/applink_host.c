/* The stick's protocol core on the host, for tools/applink-cli's loopback mode: request frames on stdin, response
 * frames on stdout, back to back (the header's len delimits them, as on the Wi-Fi and USB carriers). The card is a
 * folder (--root DIR, kept as it is). The link is the Wi-Fi slot after its handshake (authenticated as one bond), or
 * with --usb the USB setup channel inside an open pairing window. Same code as the firmware from applink_core down
 * to fsops; only the disk gate's host side and the clock are fakes (fake_disk.c). Diagnostics go to stderr. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/time.h>
#include <unistd.h>
#include "applink_core.h"
#include "fake_disk.h"

static pc_store_t S;
static uint32_t env_now(void) {
    struct timeval tv;
    gettimeofday(&tv, NULL);
    fd_now = (uint32_t)((uint64_t)tv.tv_sec * 1000u + (uint64_t)tv.tv_usec / 1000u);
    return fd_now;
}
static uint32_t env_rand(void) { return (uint32_t)random(); }
static void env_fill(uint8_t *p, size_t n) { for (size_t i = 0; i < n; i++) p[i] = (uint8_t)random(); }
static const alc_env_t ENV = { .now_ms = env_now, .random32 = env_rand, .fill_random = env_fill };

static int tx(int k, uint32_t g, const uint8_t *f, size_t n) {
    (void)g;
    (void)k;
    if (fwrite(f, 1, n, stdout) != n) return -1;
    fflush(stdout);
    return 0;
}
static bool rd(uint8_t *p, size_t n) {
    while (n) {
        ssize_t r = read(0, p, n);
        if (r <= 0) return false;
        p += r; n -= (size_t)r;
    }
    return true;
}

int main(int argc, char **argv) {
    const char *root = NULL;
    bool usb = false;
    for (int i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "--root") && i + 1 < argc) root = argv[++i];
        else if (!strcmp(argv[i], "--usb")) usb = true;
        else { fprintf(stderr, "usage: applink_host --root DIR [--usb]\n"); return 2; }
    }
    if (!root) { fprintf(stderr, "applink_host: --root DIR is required\n"); return 2; }
    srandom((unsigned)getpid());
    env_now();
    fd_boot(&S, root);
    S.fw_version = "host"; S.stick_id = "H0ST"; S.colour = 5;
    alc_init(&ENV, &S, NULL, "");
    int k = usb ? AL_LINK_USB : AL_LINK_WIFI;
    static const uint8_t peer[7] = { 0xFF, 1, 2, 3, 4, 5, 6 };
    if (!usb) {                                          /* the Wi-Fi session's bond, as after the key handshake */
        uint32_t pk;
        alc_passkey_start(&pk);
        alc_passkey_result(true, peer, "host");
    } else {
        alc_window_open();
    }
    alc_up(k, 1, tx, 0, true, usb ? NULL : peer);
    static uint8_t f[PF_HDR + PF_MAX_BODY];
    for (;;) {
        if (!rd(f, PF_HDR)) break;
        size_t len = (size_t)(f[6] | f[7] << 8);
        if (len > PF_MAX_BODY) { alc_cmd(k, 1, f, PF_HDR); continue; }   /* answered BAD_FRAME */
        if (!rd(f + PF_HDR, len)) break;
        env_now();
        alc_cmd(k, 1, f, PF_HDR + len);
        alc_tick();
    }
    alc_down(k, 1);                                      /* an open transfer ends: temp removed */
    return 0;
}
