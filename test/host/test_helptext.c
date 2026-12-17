#include "t.h"
#include "helptext.h"
/* The built-in help (GET /api/help). The help used to be copied to the card and could point at a setup file on the
 * card; both are gone: settings live in NVS only, so the text must not send anyone to a file on the card. */
static void test_header_and_sections(void) {
    static char o[16384];
    T_CHECK(help_text("v0.2.0", o, sizeof o) > 0);
    T_CHECK(!strncmp(o, "SilbapRemoteStick help v0.2.0\n", 30));   /* leading 'v' of the version is not doubled */
    T_CHECK(help_text("0.2.0", o, sizeof o) > 0);
    T_CHECK(!strncmp(o, "SilbapRemoteStick help v0.2.0\n", 30));
    T_CHECK(strstr(o, "BOOT")); T_CHECK(strstr(o, "FAT32"));
    const char *tags[] = {"\n[ko]\n", "\n[en]\n", "\n[zh]\n", "\n[ja]\n", NULL};
    for (int i = 0; i < 4; i++) {
        const char *a = strstr(o, tags[i]); T_CHECK(a);
        const char *b = tags[i + 1] ? strstr(o, tags[i + 1]) : o + strlen(o);
        T_CHECK(a && b && (b - a) <= 2200);
    }
}
static void test_no_setup_file(void) {
    static char o[16384];
    T_CHECK(help_text("1.0", o, sizeof o) > 0);
    T_CHECK(!strstr(o, "silbap-setup"));        /* the card setup channel is gone */
    T_CHECK(!strstr(o, "silbap-help"));         /* and so is the help copy on the card */
    T_CHECK(!strstr(o, "web_password="));
}
static void test_small_buffers(void) {
    char small[8];
    T_EQ_INT(help_text("0.2.0", small, sizeof small), -1);
    T_EQ_INT(help_text("0.2.0", NULL, 100), -1);
    T_EQ_INT(help_text("0.2.0", small, 0), -1);
    static char o[16384];
    T_CHECK(help_text(NULL, o, sizeof o) > 0);   /* no version: still a valid text */
}
int main(void) {
    T_RUN(test_header_and_sections); T_RUN(test_no_setup_file); T_RUN(test_small_buffers);
    T_DONE();
}
