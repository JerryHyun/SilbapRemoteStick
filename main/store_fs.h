#pragma once
/* The app protocol's card store (pc_store_t file part) on top of fsops: the same code on the device (root "/sd",
 * the SD lock, the disk gate) and in host tests (a temp folder, fake hooks). Portable: POSIX + fsops only. */
#include "proto_cmd.h"

typedef struct {
    const char *root;                         /* fsops root, e.g. "/sd" */
    void (*lock)(void), (*unlock)(void);      /* around directory reads and stat (sdcard_lock on the device) */
    uint32_t (*generation)(void);
    uint64_t (*total_bytes)(void), (*free_bytes)(void);
} store_fs_cfg_t;

/* Fills the file part of s (dir_*, stat, claim/release, remove, move, up_*, generation, space) and s->ctx. The
 * device part (identify, pairing, Wi-Fi, card) is left to the caller. cfg must outlive s. */
void store_fs_bind(pc_store_t *s, const store_fs_cfg_t *cfg);
/* fsops result -> protocol result. */
proto_result_t store_fs_result(int fs_rc);
/* Where the device tells store_fs_result the card state (CARD_* in card_layout.h): an operation that fails on a card
 * whose state is a needs-prep class (2..6) is PR_CARD_NEEDS_PREP, not a dead-end PR_CARD_ERROR. Optional. */
void store_fs_set_card_state(uint8_t (*card_state)(void));
