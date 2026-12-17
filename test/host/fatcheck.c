/* See fatcheck.h. Written from the FAT specification (Microsoft "FAT: General Overview of On-Disk Format"), not from
 * any fsck source. */
#include "fatcheck.h"
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef struct {
    fc_read_fn rd; void *ctx; uint64_t vol;
    uint32_t bps, spc, rsvd, nfats, root_ents, fatsz, tot, root_clus;
    uint64_t fat_lba, root_lba, data_lba;
    uint32_t nclus;           /* data clusters: valid numbers are 2 .. nclus+1 */
    int bits;
    uint32_t *fat;            /* decoded FAT 1 */
    uint32_t *owner;          /* 0 = free/unowned, else entry id */
    uint32_t next_id;
    fatcheck_t *o;
} vol_t;

static uint16_t le16(const uint8_t *p) { return (uint16_t)(p[0] | p[1] << 8); }
static uint32_t le32(const uint8_t *p) { return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24; }

static void err(vol_t *v, const char *fmt, ...) {
    v->o->errors++;
    if (v->o->first_error[0]) return;
    va_list ap; va_start(ap, fmt);
    vsnprintf(v->o->first_error, sizeof v->o->first_error, fmt, ap);
    va_end(ap);
}

static void rdsec(vol_t *v, uint64_t lba, uint8_t *out) {   /* lba relative to the volume, bps-sized sector */
    uint32_t k = v->bps / 512;
    for (uint32_t i = 0; i < k; i++) v->rd(v->ctx, v->vol + lba * k + i, out + 512 * i);
}

static uint32_t eoc(vol_t *v) { return v->bits == 12 ? 0xFF8 : v->bits == 16 ? 0xFFF8 : 0x0FFFFFF8; }
static uint32_t bad(vol_t *v) { return v->bits == 12 ? 0xFF7 : v->bits == 16 ? 0xFFF7 : 0x0FFFFFF7; }

static bool load_fat(vol_t *v) {
    size_t bytes = (size_t)v->fatsz * v->bps;
    uint8_t *a = malloc(bytes), *b = malloc(v->bps);
    if (!a || !b) { free(a); free(b); return false; }
    for (uint32_t s = 0; s < v->fatsz; s++) rdsec(v, v->fat_lba + s, a + (size_t)s * v->bps);
    for (uint32_t f = 1; f < v->nfats; f++)
        for (uint32_t s = 0; s < v->fatsz; s++) {
            rdsec(v, v->fat_lba + (uint64_t)f * v->fatsz + s, b);
            if (memcmp(a + (size_t)s * v->bps, b, v->bps)) v->o->fat_copy_diff++;
        }
    v->fat = calloc((size_t)v->nclus + 2, sizeof *v->fat);
    v->owner = calloc((size_t)v->nclus + 2, sizeof *v->owner);
    for (uint32_t c = 0; c < v->nclus + 2; c++) {
        if (v->bits == 32) v->fat[c] = le32(a + 4 * (size_t)c) & 0x0FFFFFFF;
        else if (v->bits == 16) v->fat[c] = le16(a + 2 * (size_t)c);
        else { uint32_t x = le16(a + c + c / 2); v->fat[c] = (c & 1) ? x >> 4 : x & 0xFFF; }
    }
    free(a); free(b);
    return true;
}

/* Follows a chain from start, claims every cluster for id; returns its length (0 on a broken chain). */
static uint32_t chain(vol_t *v, uint32_t start, uint32_t id, const char *what) {
    uint32_t n = 0, c = start;
    for (;;) {
        if (c < 2 || c > v->nclus + 1) { err(v, "%s: cluster %u out of range", what, c); return 0; }
        if (v->owner[c]) {
            if (v->owner[c] == id) { err(v, "%s: chain loops at %u", what, c); return 0; }
            v->o->crosslinks++;
            err(v, "%s: cluster %u cross-linked", what, c);
            return 0;
        }
        uint32_t nx = v->fat[c];
        if (nx == 0) { err(v, "%s: cluster %u in a chain is marked free", what, c); return 0; }
        if (nx == bad(v)) { err(v, "%s: bad cluster %u in a chain", what, c); return 0; }
        v->owner[c] = id;
        n++;
        if (nx >= eoc(v)) return n;
        c = nx;
    }
}

static void walk(vol_t *v, uint32_t dclus, bool fixed_root, uint32_t parent, int depth, const char *path);

/* Reads a directory's sectors one at a time: fixed root (FAT12/16) or a cluster chain already claimed. */
static void walk(vol_t *v, uint32_t dclus, bool fixed_root, uint32_t parent, int depth, const char *path) {
    if (depth > 32) { err(v, "%s: too deep", path); return; }
    uint8_t *sec = malloc(v->bps);
    uint32_t c = dclus, secs = fixed_root ? (v->root_ents * 32 + v->bps - 1) / v->bps : v->spc;
    int lfn_pending = 0;
    bool end = false;
    for (;;) {
        for (uint32_t s = 0; s < secs && !end; s++) {
            uint64_t lba = fixed_root ? v->root_lba + s : v->data_lba + (uint64_t)(c - 2) * v->spc + s;
            rdsec(v, lba, sec);
            for (uint32_t off = 0; off < v->bps; off += 32) {
                uint8_t *e = sec + off;
                if (e[0] == 0) { end = true; break; }
                if (e[0] == 0xE5) { lfn_pending = 0; continue; }
                uint8_t attr = e[11];
                if ((attr & 0x3F) == 0x0F) { lfn_pending++; continue; }
                lfn_pending = 0;
                if (attr & 0x08) continue;                       /* volume label */
                char name[13];
                int k = 0;
                for (int i = 0; i < 8 && e[i] != ' '; i++) name[k++] = (char)(i == 0 && e[0] == 0x05 ? 0xE5 : e[i]);
                if (e[8] != ' ') { name[k++] = '.'; for (int i = 8; i < 11 && e[i] != ' '; i++) name[k++] = (char)e[i]; }
                name[k] = 0;
                uint32_t first = le16(e + 26) | (v->bits == 32 ? (uint32_t)le16(e + 20) << 16 : 0);
                uint32_t size = le32(e + 28);
                char p[600];
                snprintf(p, sizeof p, "%s/%s", path, name);
                if (!strcmp(name, ".") || !strcmp(name, "..")) {
                    if (!(attr & 0x10)) err(v, "%s: dot entry is not a folder", p);
                    if (!strcmp(name, ".") && first != dclus && !fixed_root) err(v, "%s: '.' points to %u, not %u", p, first, dclus);
                    if (!strcmp(name, "..") && first != parent && !(first == 0 && parent == v->root_clus)) err(v, "%s: '..' points to %u", p, first);
                    continue;
                }
                uint32_t id = ++v->next_id;
                if (attr & 0x10) {
                    v->o->dirs++;
                    if (first == 0) { err(v, "%s: folder without a cluster", p); continue; }
                    if (!chain(v, first, id, p)) continue;
                    walk(v, first, false, fixed_root ? (v->bits == 32 ? v->root_clus : 0) : dclus, depth + 1, p);
                } else {
                    v->o->files++;
                    uint64_t cb = (uint64_t)v->spc * v->bps;
                    uint32_t want = (uint32_t)((size + cb - 1) / cb);
                    if (first == 0) { if (size) err(v, "%s: %u bytes but no cluster", p, size); continue; }
                    uint32_t n = chain(v, first, id, p);
                    if (n && n != want) err(v, "%s: %u clusters for %u bytes (want %u)", p, n, size, want);
                }
            }
        }
        if (end || fixed_root) break;
        uint32_t nx = v->fat[c];
        if (nx >= eoc(v)) break;
        c = nx;
    }
    free(sec);
}

void fatcheck(fc_read_fn rd, void *ctx, uint64_t vol_lba, fatcheck_t *o) {
    memset(o, 0, sizeof *o);
    vol_t v = { .rd = rd, .ctx = ctx, .vol = vol_lba, .o = o, .bps = 512 };
    uint8_t b[512];
    rd(ctx, vol_lba, b);
    if (b[510] != 0x55 || b[511] != 0xAA) { err(&v, "boot sector has no 55AA"); return; }
    v.bps = le16(b + 11); v.spc = b[13]; v.rsvd = le16(b + 14); v.nfats = b[16]; v.root_ents = le16(b + 17);
    v.tot = le16(b + 19) ? le16(b + 19) : le32(b + 32);
    v.fatsz = le16(b + 22) ? le16(b + 22) : le32(b + 36);
    if (v.bps != 512 && v.bps != 1024 && v.bps != 2048 && v.bps != 4096) { err(&v, "bytes/sector %u", v.bps); return; }
    if (!v.spc || (v.spc & (v.spc - 1)) || !v.rsvd || !v.nfats || !v.fatsz || !v.tot) { err(&v, "BPB fields invalid"); return; }
    uint32_t root_secs = (v.root_ents * 32 + v.bps - 1) / v.bps;
    v.fat_lba = v.rsvd;
    v.root_lba = v.rsvd + (uint64_t)v.nfats * v.fatsz;
    v.data_lba = v.root_lba + root_secs;
    if (v.data_lba >= v.tot) { err(&v, "no data area"); return; }
    v.nclus = (uint32_t)((v.tot - v.data_lba) / v.spc);
    v.bits = v.nclus < 4085 ? 12 : v.nclus < 65525 ? 16 : 32;
    o->fat_bits = v.bits;
    if ((v.bits == 32) != (le16(b + 22) == 0)) { err(&v, "FAT type and BPB disagree (%u clusters)", v.nclus); return; }
    uint64_t need = v.bits == 32 ? ((uint64_t)v.nclus + 2) * 4 : v.bits == 16 ? ((uint64_t)v.nclus + 2) * 2 : ((uint64_t)v.nclus + 2) * 3 / 2;
    if ((uint64_t)v.fatsz * v.bps < need) { err(&v, "FAT too small for %u clusters", v.nclus); return; }
    if (v.bits == 32) {
        v.root_clus = le32(b + 44);
        if (root_secs) { err(&v, "FAT32 with a fixed root"); return; }
        uint16_t fsi = le16(b + 48);
        if (fsi && fsi != 0xFFFF) {
            uint8_t f[512];
            rd(ctx, vol_lba + (uint64_t)fsi * (v.bps / 512), f);
            if (le32(f) != 0x41615252 || le32(f + 484) != 0x61417272 || f[510] != 0x55 || f[511] != 0xAA) err(&v, "FSINFO signatures");
        }
    } else if (!root_secs) { err(&v, "FAT12/16 without a root folder"); return; }
    if (!load_fat(&v)) { err(&v, "out of memory"); return; }
    if (v.fat[0] < (v.bits == 12 ? 0xF00u : v.bits == 16 ? 0xFF00u : 0x0FFFFF00u)) err(&v, "FAT[0] is not the media mark");
    if (v.bits == 32) {
        uint32_t id = ++v.next_id;
        if (chain(&v, v.root_clus, id, "/")) walk(&v, v.root_clus, false, v.root_clus, 0, "");
    } else {
        walk(&v, 0, true, 0, 0, "");
    }
    for (uint32_t c = 2; c < v.nclus + 2; c++)
        if (v.fat[c] && v.fat[c] != bad(&v) && !v.owner[c]) o->lost++;
    free(v.fat);
    free(v.owner);
}
