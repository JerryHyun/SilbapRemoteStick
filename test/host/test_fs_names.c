#include "t.h"
#include "fs_names.h"

/* The hide rule shared by the web listing, the upload listing and the "is the card empty" check. */
static void test_hidden_name(void) {
    T_CHECK(fs_hidden_name("System Volume Information")); T_CHECK(fs_hidden_name("$RECYCLE.BIN"));
    T_CHECK(fs_hidden_name(".silbap")); T_CHECK(fs_hidden_name("Thumbs.db"));
    T_CHECK(fs_hidden_name("DESKTOP.INI"));
    T_CHECK(!fs_hidden_name("EMB")); T_CHECK(!fs_hidden_name("silbap-setup.jef"));
}
/* Settings live in NVS only: the files an older firmware left on the card are ordinary files now, shown so the
 * user can see and delete them (silbap-setup.txt may still hold a Wi-Fi password in plain text). */
static void test_old_setup_files_are_visible(void) {
    T_CHECK(!fs_hidden_name("silbap-setup.txt"));
    T_CHECK(!fs_hidden_name("silbap-setup.done.txt"));
    T_CHECK(!fs_hidden_name("silbap-setup-ko.txt"));
    T_CHECK(!fs_hidden_name("silbap-help.txt"));
}
static void test_layout_dirs(void) {
    T_CHECK(fs_layout_dir("EMB")); T_CHECK(fs_layout_dir("EMB/Embf")); T_CHECK(fs_layout_dir("emb/EMBF"));
    T_CHECK(!fs_layout_dir("EMB/Embf/x")); T_CHECK(!fs_layout_dir("Embf")); T_CHECK(!fs_layout_dir("EMB2")); T_CHECK(!fs_layout_dir(""));
}
int main(void) { T_RUN(test_layout_dirs); T_RUN(test_hidden_name); T_RUN(test_old_setup_files_are_visible); T_DONE(); }
