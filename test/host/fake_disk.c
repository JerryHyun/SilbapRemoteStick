#define _GNU_SOURCE
#include "fake_disk.h"
#include <dirent.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>
#include "disk_gate.h"
#include "fsops.h"
#include "store_fs.h"

#ifndef FD_STICK_DIR
#define FD_STICK_DIR ".hooploop"         /* the stick's hidden folder on the card (main/fsops_esp.c SILBAP_DIR) */
#endif

char fd_root[256];
uint32_t fd_now = 100000, fd_gen = 1;
int fd_detaches, fd_attaches;
bool fd_attached = true;

static char s_tmp[320];
static bool s_temp_root;
static dg_host_t s_host;
static uint32_t s_last_write;
static dg_writer_t s_writer;

static void nop(void) {}
static uint64_t fb(void) { return 1ull << 30; }
static int64_t nw(void) { return 1761800000; }
static int claim(void) {
    bool outer = false;
    dg_result_t r = dg_writer_take(&s_writer, 1, &outer);
    if (r == DG_GO && outer) {
        dg_input_t in = { .disk_ok = true, .host_released = s_host.released, .last_host_write = s_last_write };
        r = dg_decide(&in, fd_now);
        if (r != DG_GO) dg_writer_give(&s_writer, 1);
        else { fd_attached = false; fd_detaches++; }
    }
    switch (r) {
    case DG_GO: return FS_OK;
    case DG_BUSY_HOST: return FS_EBUSY_HOST;
    case DG_BUSY_WRITER: return FS_EBUSY_WRITER;
    case DG_BUSY_STICK: return FS_EBUSY;
    default: return FS_EIO;
    }
}
static void release(void) {
    if (s_writer.depth == 1) { fd_attached = true; fd_attaches++; fd_gen++; dg_host_attach(&s_host); }
    dg_writer_give(&s_writer, 1);
}
static const fs_hooks_t H = { nop, nop, nop, nop, nop, fb, nw, claim, release };
static uint32_t generation(void) { return fd_gen; }
static uint64_t total(void) { return 4ull << 30; }
static const store_fs_cfg_t CFG = { .root = fd_root, .generation = generation, .total_bytes = total, .free_bytes = fb };

static void rm_rf(const char *p) {
    struct stat st;
    if (lstat(p, &st)) return;
    if (S_ISDIR(st.st_mode)) {
        chmod(p, 0775);
        DIR *d = opendir(p); struct dirent *e; char c[1024];
        while (d && (e = readdir(d))) {
            if (!strcmp(e->d_name, ".") || !strcmp(e->d_name, "..")) continue;
            snprintf(c, sizeof c, "%s/%s", p, e->d_name); rm_rf(c);
        }
        if (d) closedir(d);
        rmdir(p);
    } else unlink(p);
}

void fd_boot(pc_store_t *s, const char *dir) {
    if (s_temp_root && fd_root[0]) rm_rf(fd_root);
    s_temp_root = !dir;
    if (dir) snprintf(fd_root, sizeof fd_root, "%s", dir);
    else {
        snprintf(fd_root, sizeof fd_root, "/tmp/applink-XXXXXX");
        if (!mkdtemp(fd_root)) { perror("mkdtemp"); exit(2); }
    }
    char p[400];
    snprintf(p, sizeof p, "%s/" FD_STICK_DIR, fd_root); mkdir(p, 0775);
    snprintf(s_tmp, sizeof s_tmp, "%s/" FD_STICK_DIR "/tmp", fd_root); mkdir(s_tmp, 0775);
    snprintf(p, sizeof p, "%s/EMB", fd_root); mkdir(p, 0775);
    snprintf(p, sizeof p, "%s/EMB/Embf", fd_root); mkdir(p, 0775);
    fs_init(fd_root, s_tmp, &H);
    fs_cleanup_tmp();
    memset(&s_host, 0, sizeof s_host); s_last_write = 0; memset(&s_writer, 0, sizeof s_writer);
    fd_detaches = fd_attaches = 0; fd_attached = true;
    memset(s, 0, sizeof *s);
    store_fs_bind(s, &CFG);
    s->card_state = 1;
}

void fd_host_write(void) { s_last_write = fd_now; dg_host_write(&s_host); }

bool fd_exists(const char *rel) { char p[600]; struct stat st; snprintf(p, sizeof p, "%s/%s", fd_root, rel); return !stat(p, &st); }

int fd_count_tmp(void) {
    DIR *d = opendir(s_tmp); struct dirent *e; int n = 0;
    while (d && (e = readdir(d))) if (e->d_name[0] != '.') n++;
    if (d) closedir(d);
    return n;
}

void fd_touch(const char *rel, const char *text) {
    char p[600]; snprintf(p, sizeof p, "%s/%s", fd_root, rel);
    FILE *f = fopen(p, "w");
    if (f) { fputs(text, f); fclose(f); }
}
