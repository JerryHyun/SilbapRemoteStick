#pragma once
#include <stdbool.h>
/* true for names the disk does not show as "content" (dot names, Windows/macOS clutter). The dongle writes no
 * settings or help files to the card (settings live in NVS only), so a silbap-setup*.txt or silbap-help.txt left
 * by an older firmware is an ordinary file the user can see and delete. Used by the web listing, the upload
 * listing and the empty-card check. */
bool fs_hidden_name(const char *name);
