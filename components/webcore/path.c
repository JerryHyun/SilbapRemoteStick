#include "webcore.h"
#include <stdio.h>
#include <string.h>

static bool starts_ci(const char *s, size_t len, const char *pre) {
    size_t k = strlen(pre);
    if (len < k) return false;
    for (size_t i = 0; i < k; i++) {
        char c = s[i];
        if (c >= 'A' && c <= 'Z') c = (char)(c + 32);
        if (c != pre[i]) return false;
    }
    return true;
}
/* The stick's folders, old and new (review-2 I7): never a path segment. Their 8.3 aliases are refused where the
 * volume is at hand (store_fs.c vol_path_ok). */
static bool starts_silbap(const char *s, size_t len) { return starts_ci(s, len, ".silbap") || starts_ci(s, len, ".hooploop"); }

bool wc_norm_path(const char *rel, char *out, size_t out_sz) {
    if (!rel || !out || out_sz == 0) return false;
    if (*rel == '/') rel++;
    size_t n = 0;
    out[0] = 0;
    while (*rel) {
        const char *end = strchr(rel, '/');
        size_t len = end ? (size_t)(end - rel) : strlen(rel);
        if (len == 0) {
            /* a single trailing slash is fine; anything else is an empty segment */
            if (end && end[1] == 0) break;
            return false;
        }
        if ((len == 1 && rel[0] == '.') || (len == 2 && rel[0] == '.' && rel[1] == '.')) return false;
        if (starts_silbap(rel, len)) return false;
        for (size_t i = 0; i < len; i++) {
            unsigned char c = (unsigned char)rel[i];
            /* '\' is a path separator to FatFs (ff.c: IsSeparator(c) is '/' or '\\'), so accepting it here
             * would let "\\.silbap\\log" or "..\\..\\x" through: the segment walk below would see one long
             * name, pass the .silbap and ".." tests, and FatFs would then split it on the backslash itself.
             * Reject the byte outright; no file name this device creates needs it. */
            if (c < 0x20 || c == 0x7F || c == '\\') return false;
        }
        size_t need = len + (n ? 1 : 0);
        if (n + need > WC_PATH_MAX - 1 || n + need + 1 > out_sz) return false;
        if (n) out[n++] = '/';
        memcpy(out + n, rel, len);
        n += len;
        out[n] = 0;
        if (!end) break;
        rel = end + 1;
    }
    return true;
}

static const char *fullwidth(char c) {
    switch (c) {
    case '\\': return "\xEF\xBC\xBC";
    case '/':  return "\xEF\xBC\x8F";
    case ':':  return "\xEF\xBC\x9A";
    case '*':  return "\xEF\xBC\x8A";
    case '?':  return "\xEF\xBC\x9F";
    case '"':  return "\xEF\xBC\x82";
    case '<':  return "\xEF\xBC\x9C";
    case '>':  return "\xEF\xBC\x9E";
    case '|':  return "\xEF\xBD\x9C";
    default:   return NULL;
    }
}

/* CON, PRN, AUX, NUL, COM1-9, LPT1-9 as the part before the first dot (trailing spaces ignored, any case): Windows
 * opens the device instead, so a design saved under such a name could not be copied off the card on a PC. */
static bool win_device(const char *s) {
    size_t b = strcspn(s, ".");
    while (b > 0 && s[b - 1] == ' ') b--;
    static const char *three[] = { "con", "prn", "aux", "nul" };
    for (int i = 0; i < 4; i++) if (b == 3 && starts_ci(s, 3, three[i])) return true;
    if (b < 4 || !(starts_ci(s, 3, "com") || starts_ci(s, 3, "lpt"))) return false;
    if (b == 4) return s[3] >= '1' && s[3] <= '9';
    /* the superscript digits 1, 2, 3 (U+00B9, U+00B2, U+00B3): Windows reserves COM¹ and the like as well */
    return b == 5 && (unsigned char)s[3] == 0xC2 &&
           ((unsigned char)s[4] == 0xB9 || (unsigned char)s[4] == 0xB2 || (unsigned char)s[4] == 0xB3);
}

bool wc_sd_safe_name(const char *in, char *out, size_t out_sz) {
    if (!in || !out || out_sz == 0) return false;
    size_t n = 0;
    for (; *in; in++) {
        unsigned char c = (unsigned char)*in;
        const char *fw = fullwidth((char)c);
        const char *rep = fw;
        char one[2] = {0, 0};
        if (!rep) {
            one[0] = (c < 0x20 || c == 0x7F) ? '_' : (char)c;
            rep = one;
        }
        size_t l = strlen(rep);
        if (n + l > 255 || n + l + 1 > out_sz) return false;
        memcpy(out + n, rep, l);
        n += l;
    }
    while (n > 0 && (out[n - 1] == '.' || out[n - 1] == ' ')) n--;
    out[n] = 0;
    if (n > 0 && win_device(out)) {               /* review-3 minor: "_CON.JEF" */
        if (n + 2 > out_sz || n + 1 > 255) return false;
        memmove(out + 1, out, n + 1);
        out[0] = '_';
        n++;
    }
    return n > 0 && !starts_silbap(out, n);
}

void wc_conflict_name(const char *name, unsigned n, char *out, size_t out_sz) {
    if (!out || out_sz == 0) return;
    size_t len = strlen(name);
    const char *dot = strrchr(name, '.');
    size_t stem = (dot && dot != name) ? (size_t)(dot - name) : len;
    int r = snprintf(out, out_sz, "%.*s (%u)%s", (int)stem, name, n, name + stem);
    if (r < 0) out[0] = 0;
}
