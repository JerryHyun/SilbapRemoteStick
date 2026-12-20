#pragma once
/* The app link's state without an operating system (docs/app-link/design.md 4): the four links, their protocol
 * state, the pairing window and the bond table, and the device services the protocol reaches. applink.c is the
 * FreeRTOS shell around it (queues, the task, NVS, the LCD); test/host/test_applink.c drives it end to end through a
 * fake transport and test/host/applink_host.c serves it on stdin/stdout for tools/applink-cli.
 *
 * Every link event carries the link's generation, stamped by the shell when the transport posted it. An event of an
 * older generation (a command still queued from a connection that has ended) is dropped, so a new connection on the
 * same slot never runs with the previous one's authentication (review I5). */
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "applink.h"
#include "pairing.h"
#include "proto_cmd.h"

typedef struct {
    uint32_t (*now_ms)(void);
    uint32_t (*random32)(void);
    void (*fill_random)(uint8_t *p, size_t n);
    void (*lock)(void), (*unlock)(void);                  /* window + bonds: the BLE glue calls in from its task */
    void (*save_bonds)(const bond_table_t *t);            /* persist the table (NVS blob) */
    bool (*save_name)(const char *name);
    void (*unpair)(const uint8_t addr[7]);                /* delete a BLE bond from NimBLE's store */
    void (*unpair_all)(void);
    void (*close_link)(int k, uint32_t gen);              /* end this BLE connection (the transport checks gen) */
    void (*send_ended)(bool ok);                          /* a send ended: committed (ok) or not; once per send */
} alc_env_t;

/* BLE slot rules (review-2 I1): a stranger in radio range needs no pairing to connect, and the stick has two slots. */
#define ALC_UNAUTH_MS       60000u   /* an unauthenticated BLE link is closed after this, frames or not */
#define ALC_IDLE_MS         60000u   /* an authenticated BLE link with no frame for this long (protocol.md) */
#define ALC_UNAUTH_GRACE_MS  3000u   /* a bonded phone encrypts within this after connecting */

/* env and store must outlive the core. Fills the device part of store (window, identify, name, pairing, forget,
 * app key, bond count); the caller adds Wi-Fi and card services afterwards. bonds/name: as loaded (may be NULL). */
void alc_init(const alc_env_t *env, pc_store_t *store, const bond_table_t *bonds, const char *name);

/* ---- links (the protocol task only) ---- */
void alc_up(int k, uint32_t gen, al_send_fn send, uint16_t mtu_payload, bool authed, const uint8_t peer[7]);
void alc_down(int k, uint32_t gen);
void alc_auth(int k, uint32_t gen, bool authed, const uint8_t peer[7], uint16_t mtu_payload);
void alc_cmd(int k, uint32_t gen, const uint8_t *frame, size_t n);
void alc_data(int k, uint32_t gen, const uint8_t *data, size_t n);
/* Transfer idle timeouts, window expiry, and the BLE slot rules: closes an unauthenticated BLE link after
 * ALC_UNAUTH_MS and an authenticated one silent for ALC_IDLE_MS, except while a passkey attempt runs. */
void alc_tick(void);
/* Before a restart (review-2 I3): every link ends as on a disconnect (an open send is aborted, the disk goes back),
 * and every later event is ignored until alc_init. */
void alc_end_all(void);
/* A link event could not be queued (review-2 I6): end whatever runs on link k, whatever its generation, and ask the
 * transport to drop the connection (close_link with the transport's newest generation is the shell's part). */
void alc_lost(int k);
const pc_link_t *alc_link(int k);                         /* NULL when the link is down */

/* What the LCD shows. */
/* apps: authenticated links that are up; bonds: paired apps; while receiving, the file (path as sent, trimmed to
 * fit), bytes so far and its announced size (the LCD shows them). */
typedef struct {
    pw_t win; bool identify, receiving; uint8_t percent; uint8_t apps; uint8_t bonds;
    char rx_path[48]; uint32_t rx_have, rx_size;
} alc_view_t;
void alc_view(alc_view_t *v);

/* ---- pairing window and bonds (any task; locked inside) ---- */
void alc_window_open(void);
void alc_window_close(void);          /* an OPEN window closes (not a passkey in progress) */
bool alc_window_is_open(void);
/* A central starts passkey pairing: false = refuse (window closed, or another attempt runs). A fresh passkey for
 * every attempt. Nothing persistent changes. */
bool alc_passkey_start(uint32_t *passkey);
/* The attempt ended. ok: authenticated and bonded: peer is added, and only now, when the table is full, the least
 * recently used bond is evicted (review I4). Otherwise nothing persistent changes and the window is OPEN again. */
void alc_passkey_result(bool ok, const uint8_t peer[7], const char *platform);
/* NimBLE's store is full while it persists the keys of a pairing that just passed the passkey: evict the least
 * recently used BLE bond from the table; *victim is the bond to delete from NimBLE's store. False (refuse the write)
 * when no passkey attempt is running or the newcomer is already known. */
bool alc_make_room(const uint8_t newcomer[7], uint8_t victim[7]);
bool alc_bonded(const uint8_t peer[7]);                   /* known bond: marks it used */
int  alc_bond_count(void);
bool alc_app_key_at(int i, uint8_t peer[7], uint8_t key[32]);
void alc_forget_everything(void);                         /* factory reset: table cleared (NVS is the shell's) */
const bond_table_t *alc_bonds(void);                      /* tests */
