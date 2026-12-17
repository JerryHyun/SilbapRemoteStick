#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#define WC_PATH_MAX 512
/* Path and name rules shared by every way a file reaches the card (fsops). rel: '/' separated path from a client, '/' separated, may start with '/'. out: normalised "a/b/c" (no leading '/'; "" = root).
 * false for "..", ".", empty segments, control chars, any segment starting with ".silbap", or > WC_PATH_MAX. */
bool wc_norm_path(const char *rel, char *out, size_t out_sz);
/* One name from a client -> name safe on FAT: \ / : * ? " < > | -> full-width; control chars -> '_'; trailing '.'/' ' trimmed.
 * Returns false (reject) if empty after cleanup or > 255 UTF-8 bytes. */
bool wc_sd_safe_name(const char *in, char *out, size_t out_sz);
/* "rose.jef", n=2 -> "rose (2).jef"; "noext", 3 -> "noext (3)"; ".hidden", 2 -> ".hidden (2)". */
void wc_conflict_name(const char *name, unsigned n, char *out, size_t out_sz);
