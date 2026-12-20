#pragma once
#include <stdbool.h>

/* When a BLE connection counts as the owner's (protocol.md 3.1 Security), as pure decisions: ble_link.c reads the
 * facts from NimBLE and the bond table and acts on the verdict; the host tests run every combination.
 *
 * The rule: a link is authenticated exactly while the CONNECTION ITSELF is encrypted, authenticated (passkey) and
 * bonded, and its identity address is a bond in the stick's own table. It follows the connection's state, never
 * the status of the last security event: a later event that reports a failure (a second encryption attempt that
 * did not complete, the timeout of a security request nobody answered) says nothing about a link that is still
 * encrypted, and must not take the link away from its owner. Nothing here makes a link authenticated that the
 * old rule would not have: every input that used to be required still is. */
typedef struct {
    bool conn;           /* the connection exists (ble_gap_conn_find) */
    bool encrypted;      /* its security state, as NimBLE holds it now */
    bool authenticated;
    bool bonded;
    bool bond_known;     /* its identity address is in the stick's bond table */
} ba_state_t;

/* The link's own security is the one a bond gives: encrypted + authenticated + bonded. The bond table is asked only
 * for such a link (asking marks the bond as used). */
bool ba_secure(const ba_state_t *s);

/* The link is the owner's. */
bool ba_authed(const ba_state_t *s);

typedef struct {
    bool authed;         /* what the link is from now on */
    bool drop;           /* delete the peer's bond and end the connection */
} ba_verdict_t;

/* An encryption-change event with this status, on a connection in this state. `drop`: the event says encryption is on
 * (status 0) and the link is not the owner's (Just Works, a bond the stick evicted): as before. A nonzero status
 * never drops and never clears a link that is still the owner's. */
ba_verdict_t ba_on_enc_change(int status, const ba_state_t *s);

/* A connection came up: ask the peer to encrypt (a bonded phone does not always do it by itself)? Only when NimBLE
 * holds a bond for it and the link is not encrypted yet. */
bool ba_request_security(bool bond_stored, const ba_state_t *s);
