/* The disk's hide rule, shared by the web listing, the upload listing and the "is the card empty" check. */
#include "fs_names.h"

static char lc(char c) { return c >= 'A' && c <= 'Z' ? (char)(c + 32) : c; }
static bool ieq(const char *a, const char *b) { for (; *a && lc(*a) == *b; a++, b++) {} return !*a && !*b; }
const char *const fs_layout_dirs[FS_LAYOUT_DIRS_N] = { "EMB", "EMB/Embf" };
bool fs_layout_dir(const char *rel) {
    for (int i = 0; i < FS_LAYOUT_DIRS_N; i++) {
        const char *a = rel, *b = fs_layout_dirs[i];
        while (*a && lc(*a) == lc(*b)) { a++; b++; }
        if (!*a && !*b) return true;
    }
    return false;
}
bool fs_hidden_name(const char *n) {
    return n[0] == '.' || ieq(n, "thumbs.db") || ieq(n, "desktop.ini") ||
           ieq(n, "system volume information") || ieq(n, "$recycle.bin");
}
