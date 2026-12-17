#include "t.h"
#include "webcore.h"
static void test_norm_path(void) {
    char o[WC_PATH_MAX];
    T_CHECK(wc_norm_path("/EMB/Embf/", o, sizeof o)); T_EQ_STR(o, "EMB/Embf");
    T_CHECK(wc_norm_path("", o, sizeof o)); T_EQ_STR(o, "");
    T_CHECK(wc_norm_path("/꽃/작은 꽃", o, sizeof o)); T_EQ_STR(o, "꽃/작은 꽃");
    T_CHECK(!wc_norm_path("/a/../b", o, sizeof o));
    T_CHECK(!wc_norm_path("/a//b", o, sizeof o));
    T_CHECK(!wc_norm_path("/.silbap/catalog.bin", o, sizeof o));
    T_CHECK(!wc_norm_path("/x/.silbapX", o, sizeof o));
    T_CHECK(!wc_norm_path("/a\x01" "b", o, sizeof o));
    /* '\' is a separator to FatFs (ff.c IsSeparator), so a path that hides one behind a segment
     * test would resolve differently there than here: "\\.silbap\\log" normalised to itself and
     * FatFs then opened .silbap/log; "..\\..\\x" escaped the root the same way. */
    T_CHECK(!wc_norm_path("\\.silbap\\usb-diag.log", o, sizeof o));
    T_CHECK(!wc_norm_path("..\\..\\etc", o, sizeof o));
    T_CHECK(!wc_norm_path("EMB\\..\\..\\.silbap", o, sizeof o));
    T_CHECK(!wc_norm_path("EMB/Embf\\x.jef", o, sizeof o));
    T_CHECK(!wc_norm_path("a\\b", o, sizeof o));
    T_CHECK(wc_norm_path("/.hidden/x", o, sizeof o));
    T_CHECK(!wc_norm_path("/.SILBAP/x", o, sizeof o));
    T_CHECK(!wc_norm_path("/a/.Silbap", o, sizeof o));
    char lp[600]; memset(lp, 'a', sizeof lp);
    lp[0] = '/'; lp[512] = 0;  /* 511 chars */
    T_CHECK(wc_norm_path(lp, o, sizeof o));
    lp[512] = 'a'; lp[513] = 0;  /* 512 chars */
    T_CHECK(!wc_norm_path(lp, o, sizeof o));
}
static void test_sd_safe_name(void) {
    char o[300];
    T_CHECK(wc_sd_safe_name("a:b?.jef", o, sizeof o)); T_EQ_STR(o, "a：b？.jef");
    T_CHECK(wc_sd_safe_name("x|y\"z<>*\\.pes", o, sizeof o)); T_EQ_STR(o, "x｜y＂z＜＞＊＼.pes");
    T_CHECK(wc_sd_safe_name("name. . ", o, sizeof o)); T_EQ_STR(o, "name");
    T_CHECK(wc_sd_safe_name("tab\tname", o, sizeof o)); T_EQ_STR(o, "tab_name");
    T_CHECK(!wc_sd_safe_name("...", o, sizeof o));
    T_CHECK(!wc_sd_safe_name(".SilBap", o, sizeof o));
    /* review-3 minor: Windows device names (any case, any extension) cannot be opened on a PC: prefixed */
    T_CHECK(wc_sd_safe_name("CON.JEF", o, sizeof o)); T_EQ_STR(o, "_CON.JEF");
    T_CHECK(wc_sd_safe_name("nul", o, sizeof o)); T_EQ_STR(o, "_nul");
    T_CHECK(wc_sd_safe_name("com1.pes.dst", o, sizeof o)); T_EQ_STR(o, "_com1.pes.dst");
    T_CHECK(wc_sd_safe_name("Lpt9 .jef", o, sizeof o)); T_EQ_STR(o, "_Lpt9 .jef");
    T_CHECK(wc_sd_safe_name("CONSOLE.JEF", o, sizeof o)); T_EQ_STR(o, "CONSOLE.JEF");
    T_CHECK(wc_sd_safe_name("COM0.JEF", o, sizeof o)); T_EQ_STR(o, "COM0.JEF");
    /* Windows reserves the superscript forms too: COM¹ COM² COM³ LPT¹ LPT² LPT³ */
    T_CHECK(wc_sd_safe_name("COM\xc2\xb9.JEF", o, sizeof o)); T_EQ_STR(o, "_COM\xc2\xb9.JEF");
    T_CHECK(wc_sd_safe_name("lpt\xc2\xb3", o, sizeof o)); T_EQ_STR(o, "_lpt\xc2\xb3");
    T_CHECK(wc_sd_safe_name("COM\xc2\xb4.JEF", o, sizeof o)); T_EQ_STR(o, "COM\xc2\xb4.JEF");
    char big[400]; memset(big, 'a', 256); big[256] = 0;
    T_CHECK(!wc_sd_safe_name(big, o, sizeof o));
    T_CHECK(wc_sd_safe_name("장미.jef", o, sizeof o)); T_EQ_STR(o, "장미.jef");
}
static void test_conflict_name(void) {
    char o[64];
    wc_conflict_name("rose.jef", 2, o, sizeof o); T_EQ_STR(o, "rose (2).jef");
    wc_conflict_name("noext", 3, o, sizeof o); T_EQ_STR(o, "noext (3)");
    wc_conflict_name(".hidden", 2, o, sizeof o); T_EQ_STR(o, ".hidden (2)");
    wc_conflict_name("a.b.dst", 10, o, sizeof o); T_EQ_STR(o, "a.b (10).dst");
}
int main(void) { T_RUN(test_norm_path); T_RUN(test_sd_safe_name); T_RUN(test_conflict_name); T_DONE(); }
