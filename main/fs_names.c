/* The disk's hide rule, shared by the web listing, the upload listing and the "is the card empty" check. */
#include "fs_names.h"

static char lc(char c) { return c >= 'A' && c <= 'Z' ? (char)(c + 32) : c; }
static bool ieq(const char *a, const char *b) { for (; *a && lc(*a) == *b; a++, b++) {} return !*a && !*b; }
bool fs_hidden_name(const char *n) {
    return n[0] == '.' || ieq(n, "thumbs.db") || ieq(n, "desktop.ini") ||
           ieq(n, "system volume information") || ieq(n, "$recycle.bin");
}
