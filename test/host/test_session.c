/* Scripted sessions across the whole app-link stack on the host: frames -> proto_cmd -> store_fs -> fsops (a real
 * folder) -> disk gate (disk_gate.c with a fake host), plus pairing.c and stick_id.c. Each test is one journey from
 * docs/app-link/design.md, driven through a fake transport the way the BLE/Wi-Fi glue drives the real one. */
#define _GNU_SOURCE
#include <dirent.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>
#include "t.h"
#include "fsio.h"
#include "stick_files.h"
#include "disk_gate.h"
#include "fsops.h"
#include "pairing.h"
#include "proto_cmd.h"
#include "stick_id.h"
#include "store_fs.h"

/* ---- the "device": a folder as the card, a fake USB host, the gate, a generation counter ---- */
static char root[256];
static uint32_t now_ms = 100000, gen = 1;
static dg_host_t host;
static uint32_t host_last_write;
static dg_writer_t writer;
static int detaches, attaches;
static bool attached = true;

static void lk(void) {}
static void ul(void) {}
static void nop(void) {}
static uint64_t fb(void) { return 1ull << 30; }
static int64_t nw(void) { return 1761800000; }
static int claim(void) {
    bool outer = false;
    dg_result_t r = dg_writer_take(&writer, 1, &outer);
    if (r == DG_GO && outer) {
        dg_input_t in = { .disk_ok = true, .host_released = host.released, .last_host_write = host_last_write };
        r = dg_decide(&in, now_ms);
        if (r != DG_GO) dg_writer_give(&writer, 1);
        else { attached = false; detaches++; }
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
    if (writer.depth == 1) { attached = true; attaches++; gen++; dg_host_attach(&host); }
    dg_writer_give(&writer, 1);
}
static const fs_hooks_t H = { lk, ul, nop, nop, nop, fb, nw, claim, release };
static uint32_t generation(void) { return gen; }
static uint64_t total(void) { return 4ull << 30; }
static const store_fs_cfg_t CFG = { .root = root, .generation = generation, .total_bytes = total, .free_bytes = fb };

/* device services the protocol reaches */
static pw_t window;
static bond_table_t bonds;
static bool identified;
static bool w_open(void *c) { (void)c; return pw_is_open(&window); }
static void identify(void *c) { (void)c; identified = true; }
static uint16_t open_pairing(void *c) { (void)c; pw_open(&window, now_ms); return (uint16_t)pw_seconds_left(&window, now_ms); }
static proto_result_t forget_me(void *c, void *peer) { (void)c; return bt_remove(&bonds, peer) ? PR_OK : PR_NOT_FOUND; }
static proto_result_t forget_all(void *c) { (void)c; bt_clear(&bonds); pw_open(&window, now_ms); return PR_OK; }
static uint8_t bond_count(void *c) { (void)c; return (uint8_t)bt_count(&bonds); }

static pc_store_t S;
static void rm_rf(const char *p) {
    struct stat st;
    if (lstat(p, &st)) return;
    if (S_ISDIR(st.st_mode)) {
        DIR *d = opendir(p); struct dirent *e; char c[1024];
        while (d && (e = readdir(d))) {
            if (!strcmp(e->d_name, ".") || !strcmp(e->d_name, "..")) continue;
            snprintf(c, sizeof c, "%s/%s", p, e->d_name); rm_rf(c);
        }
        if (d) closedir(d);
        rmdir(p);
    } else unlink(p);
}
static void boot(void) {
    if (root[0]) rm_rf(root);
    snprintf(root, sizeof root, "/tmp/session-XXXXXX");
    if (!mkdtemp(root)) { perror("mkdtemp"); exit(2); }
    char s[300]; snprintf(s, sizeof s, "%s/.hooploop", root); mkdir(s, 0775);
    snprintf(s, sizeof s, "%s/EMB", root); mkdir(s, 0775);
    snprintf(s, sizeof s, "%s/EMB/Embf", root); mkdir(s, 0775);
    fs_init(root, ".hooploop", &H);
    fsio_set_root(root);
    memset(&S, 0, sizeof S);
    pc_reset();                                                  /* a boot: no writer link survives */
    store_fs_bind(&S, &CFG);
    S.identify = identify; S.window_open = w_open; S.open_pairing = open_pairing; S.forget_me = forget_me;
    S.forget_all = forget_all; S.bond_count = bond_count; S.card_state = 1;
    S.fw_version = "test"; S.stick_id = "K7QX"; S.colour = 2;
    memset(&host, 0, sizeof host); host_last_write = 0; memset(&writer, 0, sizeof writer);
    detaches = attaches = 0; attached = true; identified = false;
    pw_init(&window); bt_init(&bonds);
}
static bool exists(const char *rel) { char p[600]; struct stat st; snprintf(p, sizeof p, "%s/%s", root, rel); return !stat(p, &st); }
static int count_tmp(void) { return stick_leftovers(root); }

/* ---- the fake transport: a link sends a request and reads one response ---- */
typedef struct { pc_link_t l; uint8_t addr[7]; uint16_t seq; pf_frame_t r; pf_rd_t rd; uint8_t resp[PF_HDR + PF_MAX_BODY]; } dev_t_;
static uint8_t body[PF_MAX_BODY];
static pf_wr_t W;
static void start(void) { pf_wr_init(&W, body, sizeof body); }
static int send(dev_t_ *d, uint8_t op) {
    uint8_t req[PF_HDR + PF_MAX_BODY];
    size_t n = pf_encode_hdr(req, sizeof req, op, ++d->seq, 0, 0, (uint16_t)W.at);
    memcpy(req + PF_HDR, body, W.at);
    size_t m = pc_handle(&S, &d->l, req, n, now_ms, d->resp, sizeof d->resp);
    if (pf_decode(d->resp, m, &d->r, NULL) != PR_OK || d->r.seq != d->seq) return -1;
    pf_rd_init(&d->rd, d->r.body, d->r.len);
    return d->r.status;
}
static void connect(dev_t_ *d, uint8_t tag) {
    memset(d, 0, sizeof *d);
    d->addr[0] = 1; d->addr[6] = tag;
    pc_link_init(&d->l, bt_find(&bonds, d->addr) >= 0, 0);   /* the transport says: encrypted + bonded */
    d->l.peer = d->addr;
    if (d->l.authed) bt_touch(&bonds, d->addr);
}
/* LE Secure Connections passkey pairing as the BLE glue drives pairing.c: the user types what the LCD shows. */
static bool pair(dev_t_ *d, bool type_right) {
    if (!pw_passkey_start(&window, now_ms, 123456)) return false;
    if (!type_right) { pw_passkey_result(&window, now_ms, false); return false; }
    bond_t ev; bool did;
    bt_add(&bonds, d->addr, "iPad", &ev, &did);
    pw_passkey_result(&window, now_ms, true);
    d->l.authed = true;
    return true;
}
static int begin(dev_t_ *d, const char *path, uint32_t size, uint32_t crc, uint8_t onc, uint8_t *id) {
    start(); pf_put_str(&W, path); pf_put_u32(&W, size); pf_put_u32(&W, crc); pf_put_u8(&W, onc);
    int rc = send(d, PC_SEND_BEGIN);
    if (rc == PR_OK) pf_get_u8(&d->rd, id);
    return rc;
}
static int chunk(dev_t_ *d, uint8_t id, uint32_t off, const uint8_t *p, uint32_t n) {
    start(); pf_put_u8(&W, id); pf_put_u32(&W, off); memcpy(W.p + W.at, p, n); W.at += n;
    return send(d, PC_SEND_CHUNK);
}
/* The v2 receipt; stored gets "folder/name" (as before), *reason the name-change bits. */
static uint8_t last_reason, last_changed;
static char last_orig[80];
static void receipt(dev_t_ *d, char *stored) {
    char folder[80], name[300]; uint32_t sz, crc;
    pf_get_str(&d->rd, folder, sizeof folder); pf_get_str(&d->rd, name, sizeof name);
    pf_get_str(&d->rd, last_orig, sizeof last_orig); pf_get_u8(&d->rd, &last_changed); pf_get_u8(&d->rd, &last_reason);
    pf_get_u32(&d->rd, &sz); pf_get_u32(&d->rd, &crc);
    T_CHECK(pf_rd_done(&d->rd));
    T_EQ_INT(last_changed, last_reason != 0);
    if (stored) snprintf(stored, 80, "%.40s%s%.38s", folder, folder[0] ? "/" : "", name);
}
static int commit(dev_t_ *d, uint8_t id, char *stored) {
    start(); pf_put_u8(&W, id);
    int rc = send(d, PC_SEND_COMMIT);
    if (rc == PR_OK) receipt(d, stored);
    return rc;
}
static int send_file(dev_t_ *d, const char *path, const uint8_t *p, uint32_t n, char *stored) {
    uint8_t id; int rc = begin(d, path, n, pf_crc32(0, p, n), 2, &id);
    if (rc) return rc;
    for (uint32_t off = 0; off < n; off += 900) {
        rc = chunk(d, id, off, p + off, n - off < 900 ? n - off : 900);
        if (rc) return rc;
        now_ms += 10;
    }
    return commit(d, id, stored);
}
static uint8_t design[20000];

/* First pairing: a stick with no bonds opens the window; HELLO and IDENTIFY work unbonded; everything else needs the
 * bond; the passkey pairing closes the window; TEST_FILE writes TEST.TXT and answers a receipt. */
static void j_first_pairing(void) {
    boot();
    dev_t_ ipad; connect(&ipad, 1);
    pw_open(&window, now_ms);                                    /* boot with zero bonds */
    start(); pf_put_u8(&W, PROTO_VERSION); pf_put_u8(&W, PROTO_VERSION); pf_put_u32(&W, 0); pf_put_str(&W, "iPad");
    T_EQ_INT(send(&ipad, PC_HELLO), PR_OK);
    start(); T_EQ_INT(send(&ipad, PC_IDENTIFY), PR_OK); T_CHECK(identified);
    start(); T_EQ_INT(send(&ipad, PC_INFO), PR_NOT_PAIRED);
    T_CHECK(pair(&ipad, true));
    T_EQ_INT(window.st, PW_CLOSED); T_EQ_INT(bt_count(&bonds), 1);
    start(); T_EQ_INT(send(&ipad, PC_INFO), PR_OK);
    start(); pf_put_str(&W, "");
    T_EQ_INT(send(&ipad, PC_TEST_FILE), PR_OK);
    char stored[80]; receipt(&ipad, stored); T_EQ_STR(stored, "TEST.TXT");
    T_CHECK(exists("TEST.TXT")); T_CHECK(attached); T_EQ_INT(detaches, 1);
    T_EQ_INT(send(&ipad, PC_TEST_FILE), PR_OK);                  /* the stick's own TEST.TXT is replaced */
    receipt(&ipad, stored); T_EQ_STR(stored, "TEST.TXT");
    char tp[600]; snprintf(tp, sizeof tp, "%s/TEST.TXT", root);
    FILE *tf = fopen(tp, "w"); fputs("the person's notes", tf); fclose(tf);
    T_EQ_INT(send(&ipad, PC_TEST_FILE), PR_OK);                  /* a person's TEST.TXT is kept (review-2 Minor) */
    receipt(&ipad, stored); T_EQ_STR(stored, "TEST (2).TXT");
    char got[40] = ""; tf = fopen(tp, "r"); if (tf) { if (!fgets(got, sizeof got, tf)) got[0] = 0; fclose(tf); }
    T_EQ_STR(got, "the person's notes");
    dev_t_ phone; connect(&phone, 2);                            /* window closed: a stranger can only say hello */
    start(); T_EQ_INT(send(&phone, PC_IDENTIFY), PR_PAIRING_CLOSED);
}

/* Send: one detach for the whole reception, the receipt names the stored file, STAT ("다시 확인") agrees. */
static void j_send(void) {
    boot();
    dev_t_ d; connect(&d, 1); d.l.authed = true;
    for (size_t i = 0; i < sizeof design; i++) design[i] = (uint8_t)(i * 13);
    char stored[80];
    T_EQ_INT(send_file(&d, "EMB/Embf/ROSE.JEF", design, sizeof design, stored), PR_OK);
    T_EQ_STR(stored, "EMB/Embf/ROSE.JEF"); T_EQ_INT(detaches, 1); T_EQ_INT(attaches, 1); T_CHECK(attached);
    T_EQ_INT(count_tmp(), 0);
    start(); pf_put_str(&W, "EMB/Embf/ROSE.JEF"); T_EQ_INT(send(&d, PC_STAT), PR_OK);
    uint8_t ex; uint32_t sz; pf_get_u8(&d.rd, &ex); pf_get_u32(&d.rd, &sz); T_EQ_INT(ex, 1); T_EQ_INT(sz, sizeof design);
    T_EQ_INT(send_file(&d, "EMB/Embf/ROSE.JEF", design, 100, stored), PR_OK);   /* on-conflict 2: a new name */
    T_EQ_STR(stored, "EMB/Embf/ROSE (2).JEF"); T_EQ_INT(last_reason, PC_NAME_CONFLICT); T_EQ_STR(last_orig, "ROSE.JEF");
}

/* review-2 M3 (test 2): "do not replace" (on-conflict 0) while the machine saves a file of the same name after
 * SEND_BEGIN: the commit answers EXISTS, the machine's file is untouched, the temp is gone, the disk is back. */
static void j_exists_at_commit(void) {
    boot();
    dev_t_ d; connect(&d, 1); d.l.authed = true;
    for (size_t i = 0; i < 900; i++) design[i] = (uint8_t)(i * 5);
    uint8_t id;
    T_EQ_INT(begin(&d, "EMB/Embf/A.PES", 900, pf_crc32(0, design, 900), 0, &id), PR_OK);
    T_EQ_INT(chunk(&d, id, 0, design, 900), PR_OK);
    char p[600]; snprintf(p, sizeof p, "%s/EMB/Embf/A.PES", root);
    FILE *f = fopen(p, "w"); fputs("the machine's design", f); fclose(f);   /* (the fake detach does not stop it) */
    T_EQ_INT(commit(&d, id, NULL), PR_EXISTS);
    char got[40] = ""; f = fopen(p, "r"); if (f) { if (!fgets(got, sizeof got, f)) got[0] = 0; fclose(f); }
    T_EQ_STR(got, "the machine's design");
    T_EQ_INT(count_tmp(), 0); T_CHECK(attached); T_EQ_INT(detaches, attaches);
}

/* Review I8: a name FAT cannot hold is mapped before the EXISTS check, and the receipt names the file on the card
 * (STAT finds it), with the not-representable reason. On-conflict 0 sees a mapped name that exists. */
static void j_receipt_names(void) {
    boot();
    dev_t_ d; connect(&d, 1); d.l.authed = true;
    static const struct { const char *ask, *want; } N[] = {
        { "a:b.jef", "a\xEF\xBC\x9A" "b.jef" }, { "x.jef.", "x.jef" }, { "y.jef ", "y.jef" } };
    char stored[80];
    for (size_t i = 0; i < sizeof N / sizeof N[0]; i++) {
        uint8_t id;
        T_EQ_INT(begin(&d, N[i].ask, 3, pf_crc32(0, "abc", 3), 0, &id), PR_OK);
        T_EQ_INT(chunk(&d, id, 0, (const uint8_t *)"abc", 3), PR_OK);
        T_EQ_INT(commit(&d, id, stored), PR_OK);
        T_EQ_STR(stored, N[i].want); T_EQ_INT(last_reason, PC_NAME_NOT_FAT); T_EQ_STR(last_orig, N[i].ask);
        start(); pf_put_str(&W, N[i].want); T_EQ_INT(send(&d, PC_STAT), PR_OK);
        uint8_t ex; pf_get_u8(&d.rd, &ex); T_EQ_INT(ex, 1);
        T_EQ_INT(begin(&d, N[i].ask, 3, 0, 0, &id), PR_EXISTS);    /* on-conflict 0: the mapped name exists */
    }
    T_EQ_INT(send_file(&d, "x.jef.", (const uint8_t *)"abc", 3, stored), PR_OK);   /* on-conflict 2 */
    T_EQ_STR(stored, "x (2).jef"); T_EQ_INT(last_reason, PC_NAME_NOT_FAT | PC_NAME_CONFLICT);
    T_CHECK(attached); T_EQ_INT(count_tmp(), 0);
}

/* Review I1: the CRC is checked on the bytes as the card stores them. A byte that changes on the card between the
 * write and the commit gives CRC_MISMATCH, nothing under the name, no temp file, the disk back. */
static void j_crc_readback(void) {
    boot();
    dev_t_ d; connect(&d, 1); d.l.authed = true;
    for (size_t i = 0; i < sizeof design; i++) design[i] = (uint8_t)(i * 13);
    uint8_t id;
    T_EQ_INT(begin(&d, "FLIP.PES", sizeof design, pf_crc32(0, design, sizeof design), 0, &id), PR_OK);
    for (uint32_t off = 0; off < sizeof design; off += 900)
        T_EQ_INT(chunk(&d, id, off, design + off, sizeof design - off < 900 ? sizeof design - off : 900), PR_OK);
    /* the first 16 KiB are on the card already (fsops flushes per 16 KiB): a bad card flips one of them */
    char p[600];
    stick_temp(root, p, sizeof p);                               /* the temp sits in the target folder */
    FILE *f = fopen(p, "r+b"); T_CHECK(f != NULL);
    if (f) { fseek(f, 100, SEEK_SET); fputc(design[100] ^ 0x40, f); fclose(f); }
    T_EQ_INT(commit(&d, id, NULL), PR_CRC_MISMATCH);
    T_CHECK(!exists("FLIP.PES")); T_EQ_INT(count_tmp(), 0); T_CHECK(attached); T_EQ_INT(detaches, attaches);
}

/* Review I7: a card with files at the root but no EMB/Embf (or one the user deleted): a JEF send makes the folder
 * inside the same detach and succeeds. */
static void j_embf_on_demand(void) {
    boot();
    char p[600]; snprintf(p, sizeof p, "%s/EMB/Embf", root); rmdir(p); snprintf(p, sizeof p, "%s/EMB", root); rmdir(p);
    snprintf(p, sizeof p, "%s/OLD.PES", root); FILE *f = fopen(p, "w"); fputs("x", f); fclose(f);
    dev_t_ d; connect(&d, 1); d.l.authed = true;
    char stored[80];
    T_EQ_INT(send_file(&d, "EMB/Embf/NEW.JEF", design, 1000, stored), PR_OK);
    T_EQ_STR(stored, "EMB/Embf/NEW.JEF"); T_CHECK(exists("EMB/Embf/NEW.JEF"));
    T_EQ_INT(detaches, 1); T_EQ_INT(attaches, 1);                  /* the folder and the file: one detach */
    uint8_t id; T_EQ_INT(begin(&d, "Other/NEW.JEF", 1, 0, 0, &id), PR_NOT_FOUND);   /* only EMB/Embf is made */
}

/* Owner decision (4): DELETE and MOVE answer per item. A read-only file is READ_ONLY, a missing one NOT_FOUND; MOVE
 * never overwrites: a same-name file in the target is EXISTS for that item and both files stay. */
static void j_batch_reasons(void) {
    boot();
    dev_t_ d; connect(&d, 1); d.l.authed = true;
    char stored[80];
    T_EQ_INT(send_file(&d, "A.PES", design, 10, stored), PR_OK);
    T_EQ_INT(send_file(&d, "B.PES", design, 10, stored), PR_OK);
    T_EQ_INT(send_file(&d, "EMB/Embf/B.PES", design, 20, stored), PR_OK);
    char p[600]; snprintf(p, sizeof p, "%s/RO", root); mkdir(p, 0775);
    snprintf(p, sizeof p, "%s/RO/K.PES", root); FILE *f = fopen(p, "w"); fputs("k", f); fclose(f);
    snprintf(p, sizeof p, "%s/RO", root); chmod(p, 0555);          /* POSIX stand-in for FAT's read-only attribute */
    start(); pf_put_u8(&W, 3); pf_put_str(&W, "A.PES"); pf_put_str(&W, "GONE.PES"); pf_put_str(&W, "RO/K.PES");
    T_EQ_INT(send(&d, PC_DELETE), PR_OK);
    uint32_t g; uint64_t fr; uint8_t r[3];
    pf_get_u32(&d.rd, &g); pf_get_u64(&d.rd, &fr); for (int i = 0; i < 3; i++) pf_get_u8(&d.rd, &r[i]);
    T_EQ_INT(r[0], PR_OK); T_EQ_INT(r[1], PR_NOT_FOUND); T_EQ_INT(r[2], getuid() == 0 ? PR_OK : PR_READ_ONLY);
    chmod(p, 0775);
    start(); pf_put_u8(&W, 2); pf_put_str(&W, "B.PES"); pf_put_str(&W, "EMB/Embf");
    pf_put_str(&W, "NOPE.PES"); pf_put_str(&W, "EMB/Embf");
    T_EQ_INT(send(&d, PC_MOVE), PR_OK);
    pf_get_u32(&d.rd, &g); pf_get_u8(&d.rd, &r[0]); pf_get_u8(&d.rd, &r[1]);
    T_EQ_INT(r[0], PR_EXISTS); T_EQ_INT(r[1], PR_NOT_FOUND);
    T_CHECK(exists("B.PES")); T_CHECK(exists("EMB/Embf/B.PES"));
    start(); pf_put_str(&W, "EMB/Embf/B.PES"); T_EQ_INT(send(&d, PC_STAT), PR_OK);
    uint8_t ex; uint32_t sz; pf_get_u8(&d.rd, &ex); pf_get_u32(&d.rd, &sz); T_EQ_INT(sz, 20);   /* not overwritten */
    T_EQ_INT(detaches, attaches); T_CHECK(attached);
}

/* review-3 I5: the sending link deletes or moves the folder its own send writes into. Refused per item with IN_USE;
 * the send then finishes normally, an unrelated file in that folder can still be deleted, and nothing of the
 * stick's (temp, record) is reachable. TEST_FILE during the link's own send is BUSY_STICK. */
static void j_own_send_folder(void) {
    boot();
    dev_t_ d; connect(&d, 1); d.l.authed = true;
    char stored[80];
    T_EQ_INT(send_file(&d, "EMB/Embf/OTHER.PES", design, 10, stored), PR_OK);
    uint8_t id;
    uint32_t crc = pf_crc32(0, design, 300);
    T_EQ_INT(begin(&d, "EMB/Embf/ROSE.PES", 300, crc, 2, &id), PR_OK);
    T_EQ_INT(chunk(&d, id, 0, design, 100), PR_OK);
    start(); pf_put_u8(&W, 3); pf_put_str(&W, "EMB"); pf_put_str(&W, "EMB/Embf"); pf_put_str(&W, "EMB/Embf/OTHER.PES");
    T_EQ_INT(send(&d, PC_DELETE), PR_OK);
    uint32_t g; uint64_t fr; uint8_t r[3];
    pf_get_u32(&d.rd, &g); pf_get_u64(&d.rd, &fr); for (int i = 0; i < 3; i++) pf_get_u8(&d.rd, &r[i]);
    T_EQ_INT(r[0], PR_IN_USE); T_EQ_INT(r[1], PR_IN_USE); T_EQ_INT(r[2], PR_OK);
    start(); pf_put_u8(&W, 2); pf_put_str(&W, "EMB/Embf"); pf_put_str(&W, ""); pf_put_str(&W, "EMB"); pf_put_str(&W, "A");
    T_EQ_INT(send(&d, PC_MOVE), PR_OK);
    pf_get_u32(&d.rd, &g); pf_get_u8(&d.rd, &r[0]); pf_get_u8(&d.rd, &r[1]);
    T_EQ_INT(r[0], PR_IN_USE); T_CHECK(r[1] == PR_IN_USE || r[1] == PR_NOT_FOUND);
    start(); pf_put_str(&W, ""); T_EQ_INT(send(&d, PC_TEST_FILE), PR_BUSY_STICK);
    T_EQ_INT(chunk(&d, id, 100, design + 100, 200), PR_OK);
    start(); pf_put_u8(&W, id); T_EQ_INT(send(&d, PC_SEND_COMMIT), PR_OK);
    T_CHECK(exists("EMB/Embf/ROSE.PES")); T_CHECK(!exists("EMB/Embf/OTHER.PES")); T_EQ_INT(count_tmp(), 0);
    T_EQ_INT(detaches, attaches); T_CHECK(attached);
}

/* The machine wrote a moment ago: BUSY_MACHINE, nothing touched; after the quiet window it goes; an eject at once. */
static void j_host_busy(void) {
    boot();
    dev_t_ d; connect(&d, 1); d.l.authed = true;
    host_last_write = now_ms - 500; dg_host_write(&host);
    uint8_t id;
    T_EQ_INT(begin(&d, "A.PES", 10, 0, 2, &id), PR_BUSY_MACHINE);
    T_EQ_INT(detaches, 0); T_CHECK(attached); T_EQ_INT(count_tmp(), 0);
    now_ms += DG_QUIET_MS;
    T_EQ_INT(begin(&d, "A.PES", 10, 0, 2, &id), PR_OK);
    start(); pf_put_u8(&W, id); T_EQ_INT(send(&d, PC_SEND_ABORT), PR_OK); T_CHECK(attached);
    host_last_write = now_ms; dg_host_start_stop(&host, false, true);      /* the PC ejected */
    T_EQ_INT(begin(&d, "A.PES", 10, 0, 2, &id), PR_OK);
    pc_link_end(&S, &d.l);
}

/* Link loss and inactivity mid-send: the disk goes back, no partial file, no temp file. */
static void j_link_loss(void) {
    boot();
    dev_t_ d; connect(&d, 1); d.l.authed = true;
    uint8_t id;
    T_EQ_INT(begin(&d, "B.JEF", 5000, 0, 2, &id), PR_OK);
    T_EQ_INT(chunk(&d, id, 0, design, 900), PR_OK);
    T_CHECK(!attached); T_EQ_INT(count_tmp(), 1);                 /* the temp (no record) */
    pc_link_end(&S, &d.l);                                       /* BLE disconnect */
    T_CHECK(attached); T_CHECK(!exists("B.JEF")); T_EQ_INT(count_tmp(), 0);
    T_EQ_INT(begin(&d, "B.JEF", 5000, 0, 2, &id), PR_OK);
    T_EQ_INT(chunk(&d, id, 0, design, 900), PR_OK);
    T_CHECK(!pc_tick(&S, &d.l, now_ms + XFER_IDLE_MS - 1));
    T_CHECK(pc_tick(&S, &d.l, now_ms + XFER_IDLE_MS));          /* 10 s of silence */
    T_CHECK(attached); T_CHECK(!exists("B.JEF")); T_EQ_INT(count_tmp(), 0);
    T_EQ_INT(detaches, attaches);
}

/* Power cut mid-send (review-2: the old version asserted the wrong outcome of a cut inside a replace). A cut with
 * the temp open leaves the temp and its record; the next mount's recovery removes exactly those and leaves the user's
 * file of the same name as it was. The cuts inside the commit's renames are swept on the real FatFs by
 * test_fcommit.c, at every sector write. */
static void j_power_cut(void) {
    boot();
    char p[600]; snprintf(p, sizeof p, "%s/EMB/Embf/C.JEF", root);
    FILE *f = fopen(p, "w"); fputs("old design", f); fclose(f);
    dev_t_ d; connect(&d, 1); d.l.authed = true;
    uint8_t id;
    T_EQ_INT(begin(&d, "EMB/Embf/C.JEF", 5000, 0, 1, &id), PR_OK);   /* replace */
    T_EQ_INT(chunk(&d, id, 0, design, 900), PR_OK);
    T_EQ_INT(count_tmp(), 1);                                    /* the temp (no record) */
    /* the power goes: no abort, no link end; the next boot mounts and recovers */
    fs_init(root, ".hooploop", &H);
    T_EQ_INT(fs_recover(), FS_OK);
    T_EQ_INT(count_tmp(), 0);
    pc_link_end(&S, &d.l);          /* (test only: frees the dead upload's handle; it finds nothing left to remove) */
    memset(&writer, 0, sizeof writer); attached = true; pc_reset();
    T_EQ_INT(count_tmp(), 0);
    char got[32] = ""; f = fopen(p, "r"); if (f) { if (!fgets(got, sizeof got, f)) got[0] = 0; fclose(f); }
    T_EQ_STR(got, "old design");
}

/* Paging with a generation change in the middle: the old cursor is refused, the app restarts at the top. */
static void j_list_paging(void) {
    boot();
    for (int i = 0; i < 20; i++) { char p[600]; snprintf(p, sizeof p, "%s/F%02d.PES", root, i); FILE *f = fopen(p, "w"); fputs("x", f); fclose(f); }
    dev_t_ d; connect(&d, 1); d.l.authed = true;
    start(); pf_put_str(&W, ""); for (int i = 0; i < 8; i++) pf_put_u8(&W, 0); pf_put_u8(&W, 0);
    T_EQ_INT(send(&d, PC_LIST), PR_OK);
    uint32_t g, total; uint8_t cur[8], count;
    pf_get_u32(&d.rd, &g); pf_get_u32(&d.rd, &total);
    for (int i = 0; i < 8; i++) pf_get_u8(&d.rd, &cur[i]);
    pf_get_u8(&d.rd, &count);
    T_EQ_INT(total, 21); T_EQ_INT(count, 16);                    /* 20 files + EMB; .silbap is never listed */
    gen++;                                                       /* the machine saved something meanwhile */
    start(); pf_put_str(&W, ""); for (int i = 0; i < 8; i++) pf_put_u8(&W, cur[i]); pf_put_u8(&W, 0);
    T_EQ_INT(send(&d, PC_LIST), PR_BAD_CURSOR);
    T_EQ_INT(fs_inflight(), 0);                                  /* I11: the listing's hold on re-mounts ended */
}

/* Batch delete and move: one detach each, per-item results, refused paths change nothing. */
static void j_batch(void) {
    boot();
    const char *names[] = { "A.JEF", "B.JEF", "C.JEF" };
    for (int i = 0; i < 3; i++) { char p[600]; snprintf(p, sizeof p, "%s/%s", root, names[i]); FILE *f = fopen(p, "w"); fputs("x", f); fclose(f); }
    dev_t_ d; connect(&d, 1); d.l.authed = true;
    start(); pf_put_u8(&W, 2); pf_put_str(&W, "A.JEF"); pf_put_str(&W, "EMB/Embf"); pf_put_str(&W, "B.JEF"); pf_put_str(&W, "EMB/Embf");
    T_EQ_INT(send(&d, PC_MOVE), PR_OK); T_EQ_INT(detaches, 1);
    T_CHECK(exists("EMB/Embf/A.JEF")); T_CHECK(exists("EMB/Embf/B.JEF"));
    start(); pf_put_u8(&W, 3); pf_put_str(&W, "EMB/Embf/A.JEF"); pf_put_str(&W, "NOPE.JEF"); pf_put_str(&W, "C.JEF");
    T_EQ_INT(send(&d, PC_DELETE), PR_OK); T_EQ_INT(detaches, 2);
    uint32_t g; uint64_t fr; uint8_t r1, r2, r3;
    pf_get_u32(&d.rd, &g); pf_get_u64(&d.rd, &fr); pf_get_u8(&d.rd, &r1); pf_get_u8(&d.rd, &r2); pf_get_u8(&d.rd, &r3);
    T_EQ_INT(r1, PR_OK); T_EQ_INT(r2, PR_NOT_FOUND); T_EQ_INT(r3, PR_OK);
    T_CHECK(!exists("C.JEF")); T_CHECK(exists("EMB/Embf/B.JEF")); T_CHECK(attached);
}

/* Two devices: while one sends, the other may read but gets BUSY_OTHER_DEVICE for writes. */
static void j_second_device(void) {
    boot();
    dev_t_ a, b; connect(&a, 1); connect(&b, 2); a.l.authed = b.l.authed = true;
    uint8_t id, id2;
    T_EQ_INT(begin(&a, "A.JEF", 100, 0, 2, &id), PR_OK);
    T_EQ_INT(begin(&b, "B.JEF", 100, 0, 2, &id2), PR_BUSY_OTHER_DEVICE);
    start(); pf_put_u8(&W, 1); pf_put_str(&W, "TEST.TXT"); T_EQ_INT(send(&b, PC_DELETE), PR_BUSY_OTHER_DEVICE);
    start(); T_EQ_INT(send(&b, PC_INFO), PR_OK);
    uint8_t v; for (int i = 0; i < 2; i++) pf_get_u8(&b.rd, &v);
    uint64_t q; pf_get_u64(&b.rd, &q); pf_get_u64(&b.rd, &q); uint32_t g; pf_get_u32(&b.rd, &g);
    uint8_t bc, busy; pf_get_u8(&b.rd, &bc); pf_get_u8(&b.rd, &busy); T_EQ_INT(busy, 1);
    pc_link_end(&S, &a.l);
    T_EQ_INT(begin(&b, "B.JEF", 100, 0, 2, &id2), PR_OK);
    pc_link_end(&S, &b.l);
    T_CHECK(attached);
}

/* Bonds: the 9th device evicts the least recently used; wrong codes never lock (owner, 2026-12-17): the window stays
 * open and the next attempt pairs. (applink_core's own pairing rules: test_applink.c.) */
static void j_bonds_no_lockout(void) {
    boot();
    dev_t_ d[9];
    for (int i = 0; i < 8; i++) { connect(&d[i], (uint8_t)(10 + i)); pw_open(&window, now_ms); T_CHECK(pair(&d[i], true)); now_ms += 1000; }
    connect(&d[0], 10); T_CHECK(d[0].l.authed);                 /* device 0 reconnects: now most recent */
    connect(&d[8], 99); pw_open(&window, now_ms);
    T_CHECK(pair(&d[8], true));
    T_EQ_INT(bt_count(&bonds), 8);
    T_CHECK(bt_find(&bonds, d[1].addr) < 0);                     /* device 1 was least recently used */
    T_CHECK(bt_find(&bonds, d[0].addr) >= 0);
    dev_t_ x; connect(&x, 50); pw_open(&window, now_ms);
    T_CHECK(!pair(&x, false)); T_CHECK(!pair(&x, false)); T_CHECK(!pair(&x, false));
    T_EQ_INT(window.st, PW_OPEN);
    T_CHECK(pair(&x, true));
}

/* FORGET_ME removes this device's bond; FORGET_ALL removes all and opens the window; factory reset = same + NVS. */
static void j_forget_and_reset(void) {
    boot();
    dev_t_ a, b; connect(&a, 1); connect(&b, 2);
    pw_open(&window, now_ms); pair(&a, true); pw_open(&window, now_ms); pair(&b, true);
    start(); T_EQ_INT(send(&a, PC_FORGET_ME), PR_OK);
    T_CHECK(bt_find(&bonds, a.addr) < 0); T_EQ_INT(bt_count(&bonds), 1);
    start(); T_EQ_INT(send(&b, PC_FORGET_ALL), PR_OK);
    T_EQ_INT(bt_count(&bonds), 0); T_CHECK(pw_is_open(&window));
    dev_t_ c; connect(&c, 2); start(); T_EQ_INT(send(&c, PC_INFO), PR_NOT_PAIRED);   /* reconnect needs pairing */
    bt_clear(&bonds); pw_init(&window);                          /* factory reset: files stay */
    T_CHECK(exists("EMB/Embf"));
}

/* The stick ID never changes: frozen values. */
static void j_identity(void) {
    uint8_t h[32] = { 0 }; char id[5]; uint8_t c;
    stick_id_from_hash(h, id, &c); T_EQ_STR(id, "2222"); T_EQ_INT(c, 0);
    h[0] = 0x12; h[1] = 0x34; h[2] = 0x56; h[3] = 0x78; h[4] = 13;
    stick_id_from_hash(h, id, &c);
    /* 0x12345678 % 810000 = 49896 = 1*27000 + 25*900 + 13*30 + 6 -> "3" "V" "F" "8" */
    T_EQ_STR(id, "3VF8"); T_EQ_INT(c, 5);
    for (unsigned i = 0; i < 4; i++) T_CHECK(strchr(STICK_ID_ALPHABET, id[i]) != NULL);
    T_EQ_INT(strlen(STICK_ID_ALPHABET), 30);
}

static uint8_t g_card_state;
static uint8_t card_state_now(void) { return g_card_state; }
/* A file command that fails on the card itself: what the app is told follows the card state. */
static void j_card_failure_follows_state(void) {
    const int EIO_LIKE = 9999;                 /* no mapped fsops code: the card itself failed */
    T_EQ_INT(store_fs_result(EIO_LIKE), PR_CARD_ERROR);            /* no hook: a card error */
    store_fs_set_card_state(card_state_now);
    for (int st = 0; st <= 7; st++) {
        g_card_state = (uint8_t)st;
        T_EQ_INT(store_fs_result(EIO_LIKE), st >= 2 && st <= 6 ? PR_CARD_NEEDS_PREP : PR_CARD_ERROR);
        T_EQ_INT(store_fs_result(FS_OK), PR_OK);
        T_EQ_INT(store_fs_result(FS_ENOENT), PR_NOT_FOUND);        /* mapped codes are not touched */
    }
    store_fs_set_card_state(NULL);
}

int main(void) {
    T_RUN(j_card_failure_follows_state);
    T_RUN(j_first_pairing); T_RUN(j_send); T_RUN(j_host_busy); T_RUN(j_link_loss); T_RUN(j_power_cut);
    T_RUN(j_list_paging); T_RUN(j_batch); T_RUN(j_second_device); T_RUN(j_bonds_no_lockout);
    T_RUN(j_forget_and_reset); T_RUN(j_identity);
    T_RUN(j_receipt_names); T_RUN(j_crc_readback); T_RUN(j_embf_on_demand); T_RUN(j_batch_reasons); T_RUN(j_exists_at_commit);
    T_RUN(j_own_send_folder);
    rm_rf(root);
    T_DONE();
}
