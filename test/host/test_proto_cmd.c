#include <stdio.h>
#include <string.h>
#include "t.h"
#include "proto_cmd.h"

/* ---- a fake store: up to 8 files in memory, a gate that can say busy, claim/release accounting ---- */
typedef struct { char path[80]; uint32_t size, crc; bool used; } ffile_t;
static ffile_t F[8];
static int depth, claims, releases, aborts;
static proto_result_t gate = PR_OK;
static uint64_t free_b = 1u << 20;
static struct pc_upload { char path[64]; uint32_t size, crc, have; bool open; } U;
static uint32_t gen = 5;

static ffile_t *find(const char *p) { for (int i = 0; i < 8; i++) if (F[i].used && !strcmp(F[i].path, p)) return &F[i]; return NULL; }
static proto_result_t claim(void *c) { (void)c; claims++; if (gate) return gate; depth++; return PR_OK; }
static void release(void *c) { (void)c; releases++; depth--; gen++; }
static int di;
static proto_result_t dopen(void *c, const char *p) { (void)c; di = 0; return p[0] ? PR_NOT_FOUND : PR_OK; }
static bool dnext(void *c, ls_entry_t *e) {
    (void)c;
    while (di < 8 && !F[di].used) di++;
    if (di >= 8) return false;
    e->name = F[di].path; e->size = F[di].size; e->kind = 0; di++;
    return true;
}
static void dclose(void *c) { (void)c; }
static proto_result_t fstat_(void *c, const char *p, uint32_t *sz, bool *d) {
    (void)c; ffile_t *f = find(p); if (!f) return PR_NOT_FOUND; *sz = f->size; *d = false; return PR_OK;
}
static proto_result_t fremove(void *c, const char *p) { (void)c; ffile_t *f = find(p); if (!f) return PR_NOT_FOUND; f->used = false; return PR_OK; }
static proto_result_t ubegin(void *c, const char *p, uint32_t size, uint8_t onc, pc_upload_t **u) {
    (void)onc;
    if (size > free_b) return PR_NO_SPACE;                    /* checked before the disk is taken */
    proto_result_t rc = claim(c);
    if (rc) return rc;
    snprintf(U.path, sizeof U.path, "%s", p); U.size = size; U.crc = 0; U.have = 0; U.open = true;
    *u = &U;
    return PR_OK;
}
static proto_result_t write_err = PR_OK;
static proto_result_t uwrite(void *c, pc_upload_t *u, const uint8_t *d, uint32_t n) {
    if (write_err) return write_err;
    (void)c; u->crc = pf_crc32(u->crc, d, n); u->have += n; return PR_OK;
}
static proto_result_t ucommit(void *c, pc_upload_t *u, uint32_t size, uint32_t crc, pc_receipt_t *r) {
    if (u->have != size || u->crc != crc) { u->open = false; release(c); return PR_CRC_MISMATCH; }
    for (int i = 0; i < 8; i++) if (!F[i].used) {
        F[i].used = true; snprintf(F[i].path, sizeof F[i].path, "%s", u->path); F[i].size = u->have; F[i].crc = u->crc;
        break;
    }
    const char *sl = strrchr(u->path, '/');
    snprintf(r->folder, sizeof r->folder, "%.*s", sl ? (int)(sl - u->path) : 0, u->path);
    snprintf(r->name, sizeof r->name, "%s", sl ? sl + 1 : u->path);
    snprintf(r->original, sizeof r->original, "%s", sl ? sl + 1 : u->path);
    r->reason = 0;
    u->open = false;
    release(c);
    return PR_OK;
}
static void uabort(void *c, pc_upload_t *u) { aborts++; u->open = false; release(c); }
static uint32_t generation(void *c) { (void)c; return gen; }
static void space(void *c, uint64_t *t, uint64_t *f) { (void)c; *t = 4u << 20; *f = free_b; }

static pc_store_t S = {
    .dir_open = dopen, .dir_next = dnext, .dir_close = dclose, .stat = fstat_, .claim = claim, .release = release,
    .remove = fremove, .up_begin = ubegin, .up_write = uwrite, .up_commit = ucommit, .up_abort = uabort,
    .generation = generation, .space = space, .card_state = 1, .fw_version = "1.2.3", .stick_id = "K7QX",
    .name = "", .colour = 3,
};
static void reset(void) {
    memset(F, 0, sizeof F); depth = claims = releases = aborts = 0; gate = PR_OK; free_b = 1u << 20; S.card_state = 1; S.disk_kind = 0;
}

/* ---- frame helpers ---- */
static uint8_t req[PF_HDR + PF_MAX_BODY], resp[PF_HDR + PF_MAX_BODY];
static pf_wr_t W;
static uint16_t seqno;
static void start(void) { pf_wr_init(&W, req + PF_HDR, PF_MAX_BODY); }
static pf_frame_t R;
static pf_rd_t RD;
static uint8_t reason_two(void *c) { (void)c; return 2; }
static int call(pc_link_t *l, uint8_t op, uint32_t now) {
    size_t n = pf_encode_hdr(req, sizeof req, op, ++seqno, 0, 0, (uint16_t)W.at);
    size_t m = pc_handle(&S, l, req, n, now, resp, sizeof resp);
    T_CHECK(m >= PF_HDR);
    T_EQ_INT(pf_decode(resp, m, &R, NULL), PR_OK);
    T_EQ_INT(R.op, op | PF_OP_RESPONSE); T_EQ_INT(R.seq, seqno);
    pf_rd_init(&RD, R.body, R.len);
    return R.status;
}

static void test_hello_and_auth(void) {
    reset();
    pc_link_t l; pc_link_init(&l, false, 0);
    start(); pf_put_u8(&W, PROTO_VERSION); pf_put_u8(&W, PROTO_VERSION); pf_put_u32(&W, 0); pf_put_str(&W, "iPad");
    T_EQ_INT(call(&l, PC_HELLO, 0), PR_OK);
    uint8_t v; uint32_t caps; char fw[16], id[8];
    pf_get_u8(&RD, &v); pf_get_u32(&RD, &caps); pf_get_str(&RD, fw, sizeof fw); pf_get_str(&RD, id, sizeof id);
    T_EQ_INT(v, PROTO_VERSION); T_EQ_STR(fw, "1.2.3"); T_EQ_STR(id, "K7QX");
    start(); T_EQ_INT(call(&l, PC_INFO, 0), PR_NOT_PAIRED);           /* unbonded: HELLO only */
    start(); pf_put_u8(&W, PROTO_VERSION + 1); pf_put_u8(&W, PROTO_VERSION + 2); pf_put_u32(&W, 0); pf_put_str(&W, "x");
    T_EQ_INT(call(&l, PC_HELLO, 0), PR_VERSION);
    pf_get_u8(&RD, &v); T_EQ_INT(v, PROTO_VERSION);                   /* the stick says what it speaks */
    pc_link_init(&l, true, 0);
    start(); T_EQ_INT(call(&l, 0x55, 0), PR_UNSUPPORTED);
    start(); T_EQ_INT(call(&l, PC_INFO, 0), PR_OK);
    S.wifi_reason = reason_two;                                      /* INFO ends with the Wi-Fi join reason (protocol.md) */
    start(); T_EQ_INT(call(&l, PC_INFO, 0), PR_OK);
    T_EQ_INT(R.len, 1 + 1 + 8 + 8 + 4 + 1 + 1 + 1 + 1 + 1); T_EQ_INT(R.body[R.len - 1], 2);
    S.wifi_reason = NULL;
    uint8_t garbage[3] = { 9, 9, 9 };
    size_t m = pc_handle(&S, &l, garbage, sizeof garbage, 0, resp, sizeof resp);
    T_CHECK(m == PF_HDR); T_EQ_INT(resp[4], PR_BAD_FRAME);
}

/* SEND_BEGIN .. chunks .. SEND_COMMIT: the disk is taken once at BEGIN and given back once at COMMIT. */
static void send_file(pc_link_t *l, const char *path, const uint8_t *data, uint32_t n, uint32_t crc, uint8_t *id) {
    start(); pf_put_str(&W, path); pf_put_u32(&W, n); pf_put_u32(&W, crc); pf_put_u8(&W, 0);
    T_EQ_INT(call(l, PC_SEND_BEGIN, 0), PR_OK);
    pf_get_u8(&RD, id);
    for (uint32_t off = 0; off < n; off += 1000) {
        start(); pf_put_u8(&W, *id); pf_put_u32(&W, off);
        uint32_t k = n - off < 1000 ? n - off : 1000;
        memcpy(W.p + W.at, data + off, k); W.at += k;
        T_EQ_INT(call(l, PC_SEND_CHUNK, off), PR_OK);
    }
}
static void test_send(void) {
    reset();
    static uint8_t data[5000]; for (int i = 0; i < 5000; i++) data[i] = (uint8_t)(i * 7);
    uint32_t crc = pf_crc32(0, data, sizeof data);
    pc_link_t l; pc_link_init(&l, true, 0);
    uint8_t id; send_file(&l, "EMB/Embf/A.JEF", data, sizeof data, crc, &id);
    T_EQ_INT(depth, 1);                                               /* detached for the whole reception */
    start(); pf_put_u8(&W, id); T_EQ_INT(call(&l, PC_SEND_COMMIT, 0), PR_OK);
    char folder[80], name[80], orig[80]; uint8_t changed, reason; uint32_t sz, c2;
    pf_get_str(&RD, folder, sizeof folder); pf_get_str(&RD, name, sizeof name); pf_get_str(&RD, orig, sizeof orig);
    pf_get_u8(&RD, &changed); pf_get_u8(&RD, &reason); pf_get_u32(&RD, &sz); pf_get_u32(&RD, &c2);
    T_CHECK(pf_rd_done(&RD));                                         /* v2 receipt: nothing else */
    T_EQ_STR(folder, "EMB/Embf"); T_EQ_STR(name, "A.JEF"); T_EQ_STR(orig, "A.JEF"); T_EQ_INT(changed, 0);
    T_EQ_INT(reason, 0); T_EQ_INT(sz, 5000); T_EQ_INT(c2, crc);
    T_EQ_INT(depth, 0); T_EQ_INT(claims, 1); T_EQ_INT(releases, 1);
    ffile_t *f = find("EMB/Embf/A.JEF"); T_CHECK(f && f->crc == crc);
    start(); pf_put_u8(&W, id); T_EQ_INT(call(&l, PC_SEND_COMMIT, 0), PR_XFER_UNKNOWN);   /* done is done */
}

static void test_send_refusals(void) {
    reset();
    pc_link_t l; pc_link_init(&l, true, 0);
    gate = PR_BUSY_MACHINE;
    start(); pf_put_str(&W, "A.JEF"); pf_put_u32(&W, 10); pf_put_u32(&W, 0); pf_put_u8(&W, 0);
    T_EQ_INT(call(&l, PC_SEND_BEGIN, 0), PR_BUSY_MACHINE); T_EQ_INT(R.len, 0); T_EQ_INT(depth, 0);
    gate = PR_OK; free_b = 5;
    start(); pf_put_str(&W, "A.JEF"); pf_put_u32(&W, 10); pf_put_u32(&W, 0); pf_put_u8(&W, 0);
    T_EQ_INT(call(&l, PC_SEND_BEGIN, 0), PR_NO_SPACE); T_EQ_INT(claims, 1);   /* only the busy attempt claimed */
    free_b = 1u << 20;
    start(); pf_put_str(&W, ".silbap/x"); pf_put_u32(&W, 10); pf_put_u32(&W, 0); pf_put_u8(&W, 0);
    T_EQ_INT(call(&l, PC_SEND_BEGIN, 0), PR_BAD_PATH);
    S.card_state = 0;
    start(); pf_put_str(&W, "A.JEF"); pf_put_u32(&W, 10); pf_put_u32(&W, 0); pf_put_u8(&W, 0);
    T_EQ_INT(call(&l, PC_SEND_BEGIN, 0), PR_NO_CARD);
    T_EQ_INT(depth, 0);
}

/* Internal flash disk (stage 8): the slot is empty, yet INFO says disk kind 2 with its space and files go there. */
static void test_internal_disk(void) {
    reset();
    pc_link_t l; pc_link_init(&l, true, 0);
    S.card_state = 0; S.disk_kind = 2;
    start(); T_EQ_INT(call(&l, PC_INFO, 0), PR_OK);
    uint8_t kind, cs; uint64_t total;
    pf_get_u8(&RD, &kind); pf_get_u8(&RD, &cs); pf_get_u64(&RD, &total);
    T_EQ_INT(kind, 2); T_EQ_INT(cs, 0); T_EQ_INT(total, 4u << 20);
    static const uint8_t d[4] = { 1, 2, 3, 4 };
    uint8_t id;
    send_file(&l, "A.JEF", d, 4, pf_crc32(0, d, 4), &id);
    start(); pf_put_u8(&W, id); T_EQ_INT(call(&l, PC_SEND_COMMIT, 0), PR_OK);
    T_CHECK(find("A.JEF") != NULL); T_EQ_INT(depth, 0);
    S.disk_kind = 0;
    start(); T_EQ_INT(call(&l, PC_INFO, 0), PR_OK);
    pf_get_u8(&RD, &kind); T_EQ_INT(kind, 0);
}

/* Every way a transfer can die gives the disk back exactly once and leaves no file. */
/* review-2 I8: CARD_PREPARE formats the card. From the link that has a send open it would format under the open temp
 * file: refused with BUSY_STICK, the send untouched; after the send ends it goes through. */
static int preps;
static proto_result_t prep(void *c, uint8_t prof, uint32_t confirm, bool erase, pc_exists_t *ex) { (void)c; (void)prof; (void)confirm; (void)erase; (void)ex; preps++; return PR_OK; }
static void test_prepare_refused_during_own_send(void) {
    reset(); preps = 0;
    S.card_prepare = prep;
    pc_link_t l; pc_link_init(&l, true, 0); uint8_t id;
    start(); pf_put_str(&W, "P.JEF"); pf_put_u32(&W, 300); pf_put_u32(&W, 0); pf_put_u8(&W, 0);
    T_EQ_INT(call(&l, PC_SEND_BEGIN, 0), PR_OK); pf_get_u8(&RD, &id);
    start(); pf_put_u8(&W, 0); pf_put_u32(&W, 0x50524550u); pf_put_u8(&W, 0);
    T_EQ_INT(call(&l, PC_CARD_PREPARE, 0), PR_BUSY_STICK); T_EQ_INT(preps, 0); T_EQ_INT(aborts, 0);
    start(); pf_put_u8(&W, id); T_EQ_INT(call(&l, PC_SEND_ABORT, 0), PR_OK);
    start(); pf_put_u8(&W, 0); pf_put_u32(&W, 0x50524550u); pf_put_u8(&W, 0);
    T_EQ_INT(call(&l, PC_CARD_PREPARE, 0), PR_OK); T_EQ_INT(preps, 1);
    S.card_prepare = NULL;
}

static void test_send_endings(void) {
    reset();
    uint8_t data[300]; memset(data, 'z', sizeof data);
    pc_link_t l; pc_link_init(&l, true, 0); uint8_t id;
    /* wrong CRC */
    send_file(&l, "A.JEF", data, sizeof data, 1234, &id);
    start(); pf_put_u8(&W, id); T_EQ_INT(call(&l, PC_SEND_COMMIT, 0), PR_CRC_MISMATCH);
    T_EQ_INT(depth, 0); T_CHECK(!find("A.JEF")); T_EQ_INT(aborts, 1);
    /* commit before all bytes: the transfer stays, the answer carries the offset */
    start(); pf_put_str(&W, "B.JEF"); pf_put_u32(&W, 300); pf_put_u32(&W, 0); pf_put_u8(&W, 0);
    T_EQ_INT(call(&l, PC_SEND_BEGIN, 0), PR_OK); pf_get_u8(&RD, &id);
    start(); pf_put_u8(&W, id); pf_put_u32(&W, 0); memcpy(W.p + W.at, data, 100); W.at += 100;
    T_EQ_INT(call(&l, PC_SEND_CHUNK, 0), PR_OK);
    start(); pf_put_u8(&W, id); T_EQ_INT(call(&l, PC_SEND_COMMIT, 0), PR_XFER_INCOMPLETE);
    uint32_t have; pf_get_u32(&RD, &have); T_EQ_INT(have, 100); T_EQ_INT(depth, 1);
    /* 10 s without data */
    T_CHECK(!pc_tick(&S, &l, XFER_IDLE_MS - 1));
    T_CHECK(pc_tick(&S, &l, XFER_IDLE_MS)); T_EQ_INT(depth, 0); T_CHECK(!find("B.JEF"));
    start(); pf_put_u8(&W, id); T_EQ_INT(call(&l, PC_SEND_STATUS, 0), PR_XFER_UNKNOWN);
    /* link lost */
    send_file(&l, "C.JEF", data, 100, 0, &id);
    pc_link_end(&S, &l); T_EQ_INT(depth, 0); T_CHECK(!find("C.JEF"));
    /* explicit abort; and a new BEGIN replaces a live transfer without leaking the disk */
    send_file(&l, "D.JEF", data, 100, 0, &id);
    send_file(&l, "E.JEF", data, 100, 0, &id);
    T_EQ_INT(depth, 1);
    start(); pf_put_u8(&W, id); T_EQ_INT(call(&l, PC_SEND_ABORT, 0), PR_OK);
    T_EQ_INT(depth, 0); T_EQ_INT(claims, releases);
}

/* review-2 Minor: a card error on the BLE data channel (no answer frame there) ends the transfer; SEND_STATUS and
 * SEND_COMMIT for that id then answer the reason (NO_SPACE), not XFER_UNKNOWN. */
static void test_data_channel_error_reason(void) {
    reset();
    uint8_t data[300]; memset(data, 'q', sizeof data);
    pc_link_t l; pc_link_init(&l, true, 185);
    start(); pf_put_str(&W, "F.PES"); pf_put_u32(&W, 300); pf_put_u32(&W, 0); pf_put_u8(&W, 1);
    T_EQ_INT(call(&l, PC_SEND_BEGIN, 0), PR_OK);
    uint8_t id; pf_get_u8(&RD, &id);
    uint8_t wbuf[5 + 100]; wbuf[0] = id; memset(wbuf + 1, 0, 4); memcpy(wbuf + 5, data, 100);
    write_err = PR_NO_SPACE;
    pc_data(&S, &l, wbuf, sizeof wbuf, 0);
    write_err = PR_OK;
    T_EQ_INT(depth, 0);                                                /* ended: disk back */
    start(); pf_put_u8(&W, id); T_EQ_INT(call(&l, PC_SEND_STATUS, 0), PR_NO_SPACE);
    start(); pf_put_u8(&W, id); T_EQ_INT(call(&l, PC_SEND_COMMIT, 0), PR_NO_SPACE);
    start(); pf_put_u8(&W, (uint8_t)(id + 1)); T_EQ_INT(call(&l, PC_SEND_STATUS, 0), PR_XFER_UNKNOWN);
}

/* BLE-style data writes: out of order is dropped and acked at the contiguous offset. */
static void test_data_channel(void) {
    reset();
    uint8_t data[9000]; for (int i = 0; i < 9000; i++) data[i] = (uint8_t)i;
    pc_link_t l; pc_link_init(&l, true, 185);
    start(); pf_put_str(&W, "X.PES"); pf_put_u32(&W, 9000); pf_put_u32(&W, pf_crc32(0, data, 9000)); pf_put_u8(&W, 1);
    T_EQ_INT(call(&l, PC_SEND_BEGIN, 0), PR_OK);
    uint8_t id; uint16_t mc; pf_get_u8(&RD, &id); pf_get_u16(&RD, &mc); T_EQ_INT(mc, 180);
    uint8_t pkt[5 + 180]; int acks = 0;
    for (uint32_t off = 0; off < 9000; off += 180) {
        if (off == 1800) {                                            /* one packet lost: next one is a gap */
            pkt[0] = id; pkt[1] = (uint8_t)(off + 180); pkt[2] = (uint8_t)((off + 180) >> 8); pkt[3] = pkt[4] = 0;
            memcpy(pkt + 5, data + off + 180, 180);
            T_CHECK(pc_data(&S, &l, pkt, sizeof pkt, 1)); T_EQ_INT(l.x.have, 1800);
        }
        pkt[0] = id; pkt[1] = (uint8_t)off; pkt[2] = (uint8_t)(off >> 8); pkt[3] = pkt[4] = 0;
        uint32_t k = 9000 - off < 180 ? 9000 - off : 180;
        memcpy(pkt + 5, data + off, k);
        if (pc_data(&S, &l, pkt, 5 + k, 1)) acks++;
    }
    T_EQ_INT(acks, 2);                                                /* 4 KiB after the gap ack at 1800, and the end */
    pkt[0] = (uint8_t)(id + 1); T_CHECK(!pc_data(&S, &l, pkt, 10, 1));   /* another id: ignored */
    start(); pf_put_u8(&W, id); T_EQ_INT(call(&l, PC_SEND_COMMIT, 0), PR_OK);
    T_EQ_INT(depth, 0);
}

static void test_delete_list_stat(void) {
    reset();
    pc_link_t l; pc_link_init(&l, true, 0);
    const char *names[] = { "A.JEF", "B.JEF", "C.PES" };
    for (int i = 0; i < 3; i++) { F[i].used = true; strcpy(F[i].path, names[i]); F[i].size = (uint32_t)i + 1; }
    start(); pf_put_str(&W, ""); for (int i = 0; i < 8; i++) pf_put_u8(&W, 0); pf_put_u8(&W, 0);
    T_EQ_INT(call(&l, PC_LIST, 0), PR_OK);
    uint32_t g, total; pf_get_u32(&RD, &g); pf_get_u32(&RD, &total); T_EQ_INT(total, 3);
    start(); pf_put_str(&W, "nope"); for (int i = 0; i < 8; i++) pf_put_u8(&W, 0); pf_put_u8(&W, 0);
    T_EQ_INT(call(&l, PC_LIST, 0), PR_NOT_FOUND);
    start(); pf_put_str(&W, "B.JEF"); T_EQ_INT(call(&l, PC_STAT, 0), PR_OK);
    uint8_t ex; uint32_t sz; pf_get_u8(&RD, &ex); pf_get_u32(&RD, &sz); T_EQ_INT(ex, 1); T_EQ_INT(sz, 2);
    start(); pf_put_str(&W, "Z.JEF"); T_EQ_INT(call(&l, PC_STAT, 0), PR_OK);
    pf_get_u8(&RD, &ex); T_EQ_INT(ex, 0);
    T_EQ_INT(claims, 0);                                              /* reads never take the disk */
    start(); pf_put_u8(&W, 3); pf_put_str(&W, "A.JEF"); pf_put_str(&W, "Z.JEF"); pf_put_str(&W, "C.PES");
    T_EQ_INT(call(&l, PC_DELETE, 0), PR_OK);
    uint64_t fr; uint8_t r1, r2, r3;
    pf_get_u32(&RD, &g); pf_get_u64(&RD, &fr); pf_get_u8(&RD, &r1); pf_get_u8(&RD, &r2); pf_get_u8(&RD, &r3);
    T_EQ_INT(r1, PR_OK); T_EQ_INT(r2, PR_NOT_FOUND); T_EQ_INT(r3, PR_OK);
    T_EQ_INT(claims, 1); T_EQ_INT(releases, 1);                       /* one detach for the batch */
    T_CHECK(find("B.JEF")); T_CHECK(!find("A.JEF"));
    start(); pf_put_u8(&W, 2); pf_put_str(&W, "B.JEF"); pf_put_str(&W, "../x");
    T_EQ_INT(call(&l, PC_DELETE, 0), PR_BAD_PATH); T_CHECK(find("B.JEF"));   /* all or nothing */
    gate = PR_BUSY_MACHINE;
    start(); pf_put_u8(&W, 1); pf_put_str(&W, "B.JEF");
    T_EQ_INT(call(&l, PC_DELETE, 0), PR_BUSY_MACHINE); T_CHECK(find("B.JEF"));
}

/* Review C1: Wi-Fi frames are not encrypted, so a key, a Wi-Fi password and the commands that wipe or hand out the
 * stick are refused there (WRONG_LINK); the same commands still reach their handler over BLE. */
static void test_wifi_link_refusals(void) {
    reset();
    pc_link_t l; pc_link_init(&l, true, 0); l.kind = PC_LINK_WIFI;
    static const uint8_t ops[] = { PC_APP_KEY_SET, PC_WIFI_SET, PC_FORGET_ALL, PC_OPEN_PAIRING };
    for (size_t i = 0; i < sizeof ops; i++) { start(); T_EQ_INT(call(&l, ops[i], 0), PR_WRONG_LINK); }
    start(); T_EQ_INT(call(&l, PC_INFO, 0), PR_OK);                   /* everything else works on Wi-Fi */
    pc_link_t b; pc_link_init(&b, true, 0);                           /* BLE: the handler answers (UNSUPPORTED here) */
    start(); for (int i = 0; i < 32; i++) pf_put_u8(&W, 1);
    T_EQ_INT(call(&b, PC_APP_KEY_SET, 0), PR_UNSUPPORTED);
}

/* Owner, 2026-12-18: the cable hands over the Wi-Fi details only. Command x link, the changed rows: on USB every
 * command but HELLO, INFO, APP_KEY_SET, WIFI_SET, WIFI_ENABLE is WRONG_LINK; CARD_STATE and CARD_PREPARE are not
 * WRONG_LINK on Wi-Fi or BLE. */
static bool win_open(void *c) { (void)c; return true; }
static void test_link_matrix(void) {
    reset();
    S.window_open = win_open;
    pc_link_t usb; pc_link_init(&usb, true, 0); usb.kind = PC_LINK_USB;
    static const uint8_t no[] = { PC_CARD_STATE, PC_CARD_PREPARE, PC_READ_TEST, PC_LIST, PC_STAT, PC_DELETE, PC_MOVE,
                                  PC_SEND_BEGIN, PC_SEND_STATUS, PC_SEND_COMMIT, PC_SEND_ABORT, PC_SEND_CHUNK,
                                  PC_TEST_FILE, PC_IDENTIFY, PC_RENAME, PC_OPEN_PAIRING, PC_FORGET_ME, PC_FORGET_ALL };
    for (size_t i = 0; i < sizeof no; i++) { start(); T_EQ_INT(call(&usb, no[i], 0), PR_WRONG_LINK); }
    static const uint8_t yes[] = { PC_HELLO, PC_APP_KEY_SET, PC_WIFI_SET, PC_WIFI_ENABLE };
    for (size_t i = 0; i < sizeof yes; i++) { start(); T_CHECK(call(&usb, yes[i], 0) != PR_WRONG_LINK); }
    start(); T_EQ_INT(call(&usb, PC_INFO, 0), PR_OK);
    pc_link_t w; pc_link_init(&w, true, 0); w.kind = PC_LINK_WIFI;
    static const uint8_t wy[] = { PC_CARD_STATE, PC_CARD_PREPARE };
    for (size_t i = 0; i < sizeof wy; i++) { start(); T_CHECK(call(&w, wy[i], 0) != PR_WRONG_LINK); }
    S.window_open = NULL;
}

/* Review I9: an ATT value is at most 512 bytes, so a Data write (5-byte header + bytes) is capped at 507 data bytes
 * whatever MTU was negotiated; below the cap the MTU decides. */
static void test_ble_chunk_cap(void) {
    static const struct { uint16_t mtu_payload; uint16_t chunk; } C[] = { { 514, 507 }, { 512, 507 }, { 244, 239 },
                                                                          { 182, 177 }, { 0, 1019 } };
    for (size_t i = 0; i < sizeof C / sizeof C[0]; i++) {
        reset();
        pc_link_t l; pc_link_init(&l, true, C[i].mtu_payload);
        start(); pf_put_str(&W, "A.PES"); pf_put_u32(&W, 10); pf_put_u32(&W, 0); pf_put_u8(&W, 2);
        T_EQ_INT(call(&l, PC_SEND_BEGIN, 0), PR_OK);
        uint8_t id; uint16_t chunk; pf_get_u8(&RD, &id); pf_get_u16(&RD, &chunk);
        T_EQ_INT(chunk, C[i].chunk);
        pc_link_end(&S, &l);
    }
}

/* Review M5: a frame of another version is answered VERSION with the stick's version in the body; LIST flags other
 * than 0 and a malformed folder string are BAD_FRAME. */
static void test_version_and_list_frames(void) {
    reset();
    pc_link_t l; pc_link_init(&l, true, 0);
    uint8_t req[PF_HDR] = { 9, PC_INFO, 1, 0, 0, 0, 0, 0 }, out[PF_HDR + PF_MAX_BODY];
    size_t m = pc_handle(&S, &l, req, sizeof req, 0, out, sizeof out);
    T_EQ_INT(out[4], PR_VERSION); T_EQ_INT(m, PF_HDR + 1); T_EQ_INT(out[PF_HDR], PROTO_VERSION);
    start(); pf_put_str(&W, ""); for (int i = 0; i < 8; i++) pf_put_u8(&W, 0); pf_put_u8(&W, 1);
    T_EQ_INT(call(&l, PC_LIST, 0), PR_BAD_FRAME);
    start(); pf_put_u8(&W, 40);                                       /* a string that claims more than is there */
    T_EQ_INT(call(&l, PC_LIST, 0), PR_BAD_FRAME);
}

/* Forward compatibility (protocol.md 2): bytes after a command's known fields and unknown flag bits are ignored, a
 * body shorter than the fields is still BAD_FRAME, an unknown op is UNSUPPORTED and the link carries on, unknown
 * HELLO capability bits are ignored, and the stick sends flags 0. The fields a command knows stay exact. */
static void test_tolerance(void) {
    reset();
    pc_link_t l; pc_link_init(&l, true, 0);
    start(); pf_put_u8(&W, 1); pf_put_u8(&W, 2); pf_put_u8(&W, 3);        /* INFO has no fields: all three are extra */
    T_EQ_INT(call(&l, PC_INFO, 0), PR_OK);
    start(); pf_put_str(&W, "A.JEF"); pf_put_u8(&W, 9);
    T_EQ_INT(call(&l, PC_STAT, 0), PR_OK);                                /* a path and one extra byte */
    start();
    T_EQ_INT(call(&l, PC_STAT, 0), PR_BAD_FRAME);                         /* shorter than its fields: refused */
    start(); pf_put_u8(&W, 40);
    T_EQ_INT(call(&l, PC_STAT, 0), PR_BAD_FRAME);
    start(); pf_put_u8(&W, 1); pf_put_u8(&W, 2); pf_put_u32(&W, 0xFFFFFFFFu); pf_put_str(&W, "x"); pf_put_u8(&W, 7);
    T_EQ_INT(call(&l, PC_HELLO, 0), PR_OK);                               /* unknown capability bits, extra byte */
    /* unknown flag bits on a request: handled as if clear; the answer carries flags 0 */
    start();
    size_t n = pf_encode_hdr(req, sizeof req, PC_INFO, 77, 0, 0xF0, 0);
    uint8_t out[PF_HDR + PF_MAX_BODY];
    size_t m = pc_handle(&S, &l, req, n, 0, out, sizeof out);
    T_CHECK(m > PF_HDR); T_EQ_INT(out[4], PR_OK); T_EQ_INT(out[5], 0);
    /* an unknown op: UNSUPPORTED, nothing changes, the next command works on the same link */
    start(); pf_put_u8(&W, 5);
    T_EQ_INT(call(&l, 0x55, 0), PR_UNSUPPORTED);
    T_CHECK(l.authed);
    start(); T_EQ_INT(call(&l, PC_INFO, 0), PR_OK);
    /* the fields a security command knows stay exact; only what follows them is ignored */
    S.card_prepare = prep; preps = 0;
    start(); pf_put_u8(&W, 0); pf_put_u32(&W, 7);                         /* no erase byte */
    T_EQ_INT(call(&l, PC_CARD_PREPARE, 0), PR_BAD_FRAME);
    start(); pf_put_u8(&W, 0); pf_put_u32(&W, 7); pf_put_u8(&W, 2);       /* erase is 0 or 1 */
    T_EQ_INT(call(&l, PC_CARD_PREPARE, 0), PR_BAD_FRAME);
    start(); pf_put_u8(&W, 2); pf_put_u32(&W, 7); pf_put_u8(&W, 0);       /* profile 0 or 1 */
    T_EQ_INT(call(&l, PC_CARD_PREPARE, 0), PR_BAD_FRAME);
    T_EQ_INT(preps, 0);
    start(); pf_put_u8(&W, 1); pf_put_u32(&W, 7); pf_put_u8(&W, 1); pf_put_u8(&W, 0xAA);
    T_EQ_INT(call(&l, PC_CARD_PREPARE, 0), PR_OK); T_EQ_INT(preps, 1);
    S.card_prepare = NULL;
}

int main(void) {
    T_RUN(test_hello_and_auth); T_RUN(test_send); T_RUN(test_send_refusals); T_RUN(test_internal_disk); T_RUN(test_send_endings); T_RUN(test_prepare_refused_during_own_send);
    T_RUN(test_data_channel); T_RUN(test_data_channel_error_reason); T_RUN(test_delete_list_stat);
    T_RUN(test_wifi_link_refusals); T_RUN(test_link_matrix); T_RUN(test_ble_chunk_cap); T_RUN(test_version_and_list_frames); T_RUN(test_tolerance);
    T_DONE();
}
