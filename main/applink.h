#pragma once
/* The app link on the device (docs/app-link/design.md 4, protocol.md): one task owns the protocol state of every
 * link (2 BLE, 1 Wi-Fi TCP, 1 USB setup channel) and is the only caller of pc_handle/pc_data, so the card is
 * written from one task and a slow card write back-pressures the transports (their queue fills; BLE data writes
 * that do not fit are dropped and the app resends from the acknowledged offset). */
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "pairing.h"

enum { AL_LINK_BLE0 = 0, AL_LINK_BLE1 = 1, AL_LINK_WIFI = 2, AL_LINK_USB = 3, AL_LINKS = 4 };

/* A transport's way back to its peer: sends one complete frame (the transport fragments it if it must). gen is the
 * connection the frame answers (applink_up's return): a transport whose slot holds a newer connection drops the frame,
 * so an answer never reaches the next phone on the same slot (review-2 I5). */
typedef int (*al_send_fn)(int link, uint32_t gen, const uint8_t *frame, size_t n);

void applink_start(void);
/* Before a restart (review-2 I3): the protocol task ends every link (an open send is aborted: temp removed, disk back)
 * and handles nothing more. Waits for it at most wait_ms (a card operation in progress finishes first); false if
 * the task did not get there in time. */
bool applink_end_all(uint32_t wait_ms);
/* Transport events. Safe from any task; never block longer than wait_ms (a full queue drops the event: for data
 * writes that is the flow control, for commands the app times out and retries). */
/* Returns the connection's generation: the transport keeps it and compares it in its send function. */
uint32_t applink_up(int link, al_send_fn send, uint16_t mtu_payload, bool authed, const uint8_t peer[7]);
/* The link became (or stopped being) an authenticated bonded link; mtu_payload 0 = unchanged. */
void applink_auth(int link, bool authed, const uint8_t peer[7], uint16_t mtu_payload);
void applink_down(int link);
bool applink_cmd(int link, const uint8_t *frame, size_t n, uint32_t wait_ms);
bool applink_data(int link, const uint8_t *data, size_t n);

/* The pairing window and bonds, shared with the BLE glue (locked inside). */
void     applink_window_open(void);                 /* BOOT 2 s, OPEN_PAIRING, FORGET_ALL, first boot */
void     applink_window_close(void);                /* short press, USB setup done, factory reset */
bool     applink_window_is_open(void);
bool     applink_boot_window(void);                 /* before applink_start: no bonds stored, so the window opens at boot (D7) */
bool     applink_passkey_start(uint32_t *passkey);  /* a central starts pairing: false = refuse it */
void     applink_passkey_result(bool ok, const uint8_t peer[7], const char *platform);   /* ok: authenticated + bonded */
/* NimBLE's bond store overflowed while persisting a pairing that passed its passkey: evict the LRU BLE bond.
 * victim: delete it from NimBLE's store. False: refuse the write (no attempt running, or a known peer). */
bool     applink_make_room(const uint8_t newcomer[7], uint8_t victim[7]);
bool     applink_bonded(const uint8_t peer[7]);     /* known bond: marks it used */
int      applink_bond_count(void);
/* For the Wi-Fi transport: walks every bond with an app key; returns false at the end. */
bool     applink_app_key_at(int i, uint8_t peer[7], uint8_t key[32]);
void     applink_factory_reset(void);               /* bonds and window (the button's 15 s) */
