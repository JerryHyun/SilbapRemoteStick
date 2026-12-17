#pragma once
#include <stdbool.h>
/* true for names the disk does not show as "content" (dot names, Windows/macOS clutter). The dongle writes no
 * settings or help files to the card (settings live in NVS only), so a silbap-setup*.txt or silbap-help.txt left
 * by an older firmware is an ordinary file the user can see and delete. Used by the web listing, the upload
 * listing and the empty-card check. */
bool fs_hidden_name(const char *name);
/* The folders the stick pre-creates on an empty card for the machine, parents first: the one list card creation and
 * the content count both use. Empty, they are not content: a card holding only these is an empty card. */
#define FS_LAYOUT_DIRS_N 2
extern const char *const fs_layout_dirs[FS_LAYOUT_DIRS_N];
bool fs_layout_dir(const char *rel_path);       /* rel_path ("EMB/Embf", no leading slash) is one of them (any case) */
