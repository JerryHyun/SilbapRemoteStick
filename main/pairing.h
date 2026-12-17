#pragma once
/* Pairing window, passkeys and the bond table (docs/app-link/design.md 6.2, 6.3, 7.2). Pure: time comes in as
 * milliseconds, storage of the table is the caller's (NVS blob on the device). Host-tested through applink_core in
 * test_applink.c and test_session.c. There is no lockout (owner, 2026-12-17): every attempt gets a fresh passkey,
 * and a failed or cancelled attempt only returns the window to OPEN. */
#include <stdbool.h>
#include <stdint.h>

#define PAIR_MAX_BONDS     8
#define PAIR_WINDOW_MS     (5u * 60u * 1000u)
#define PAIR_PASSKEY_MS    60000u
#define PAIR_PLATFORM_MAX  16

/* ---- window (7.2) ---- */
typedef enum { PW_CLOSED, PW_OPEN, PW_PASSKEY } pw_state_t;
typedef struct {
    pw_state_t st;
    uint32_t since;          /* when the current state began */
    uint32_t window_start;   /* when the window opened (the 5 minutes count from here, passkeys included) */
    uint32_t passkey;        /* 0..999999 while PW_PASSKEY */
    uint32_t last_passkey;   /* the one shown last: the next attempt never shows it again */
    bool shown;              /* last_passkey is valid */
} pw_t;

void pw_init(pw_t *p);
/* BOOT 2 s, OPEN_PAIRING, FORGET_ALL, boot with no bonds. Reopening restarts the 5 minutes. */
void pw_open(pw_t *p, uint32_t now);
void pw_close(pw_t *p, uint32_t now);
/* A central starts pairing: allowed only while OPEN. rnd is the new passkey source (any 32-bit random); the passkey is
 * new for every attempt and never equal to the previous one. */
bool pw_passkey_start(pw_t *p, uint32_t now, uint32_t rnd);
/* The pairing ended: ok = authenticated and bonded (window closes); otherwise (wrong passkey, cancelled, link lost)
 * back to OPEN with nothing else changed. */
void pw_passkey_result(pw_t *p, uint32_t now, bool ok);
/* Expiries: window 5 min, passkey 60 s. Returns true when the state changed. */
bool pw_tick(pw_t *p, uint32_t now);
bool pw_is_open(const pw_t *p);           /* OPEN or PASSKEY: unbonded devices may pair, the setup channel is up */
uint32_t pw_seconds_left(const pw_t *p, uint32_t now);

/* ---- bond table (6.2): LRU of 8 ---- */
typedef struct {
    uint8_t addr[7];         /* identity address type + 6 bytes, as NimBLE stores the peer */
    uint32_t last_used;      /* monotonic use counter, larger = more recent */
    char platform[PAIR_PLATFORM_MAX + 1];
    uint8_t app_key[32];
    bool has_key;
    bool used;
} bond_t;
typedef struct { bond_t b[PAIR_MAX_BONDS]; uint32_t counter; } bond_table_t;

void bt_init(bond_table_t *t);
int  bt_find(const bond_table_t *t, const uint8_t addr[7]);
/* Marks a bonded peer as just used; -1 when unknown. */
int  bt_touch(bond_table_t *t, const uint8_t addr[7]);
/* Before NimBLE stores a new bond: returns the slot to use. When the table is full the least recently used BLE bond
 * is removed first and copied to *evicted (the caller deletes it from NimBLE's store too); *did_evict says so. The
 * USB channel's bond (type BT_USB_TYPE) is never evicted, and a new USB bond replaces the old one in place. */
int  bt_add(bond_table_t *t, const uint8_t addr[7], const char *platform, bond_t *evicted, bool *did_evict);
bool bt_remove(bond_table_t *t, const uint8_t addr[7]);
/* The least recently used bond (-1 when empty); ble_only skips the USB setup channel's bonds (type byte 0xFF), which
 * live in this table only and free nothing in NimBLE's store. */
int  bt_lru(const bond_table_t *t, bool ble_only);
#define BT_USB_TYPE 0xFF
void bt_clear(bond_table_t *t);
int  bt_count(const bond_table_t *t);
