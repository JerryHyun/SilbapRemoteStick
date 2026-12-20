#include "t.h"
#include "ble_auth.h"

static ba_state_t st(int conn, int enc, int auth, int bonded, int known) {
    ba_state_t s = { .conn = conn, .encrypted = enc, .authenticated = auth, .bonded = bonded, .bond_known = known };
    return s;
}

/* The link is the owner's only with all five facts; any one missing and it is not. */
static void test_authed_needs_everything(void) {
    for (int m = 0; m < 32; m++) {
        ba_state_t s = st(m & 1, (m >> 1) & 1, (m >> 2) & 1, (m >> 3) & 1, (m >> 4) & 1);
        T_EQ_INT(ba_authed(&s), m == 31);
        T_EQ_INT(ba_secure(&s), (m & 15) == 15);
    }
    T_EQ_INT(ba_authed(NULL), 0);
    T_EQ_INT(ba_secure(NULL), 0);
}

/* Every event status x every connection state x bond known or not: the verdict follows the state alone, and a link
 * is dropped only by an event that says encryption is on (status 0) for a link that is not the owner's. */
static void test_enc_change_table(void) {
    static const int statuses[] = { 0, 13 /* a timeout */, 7, 0x0206 /* an HCI error */, -1 };
    for (unsigned i = 0; i < sizeof statuses / sizeof statuses[0]; i++) {
        for (int m = 0; m < 32; m++) {
            ba_state_t s = st(m & 1, (m >> 1) & 1, (m >> 2) & 1, (m >> 3) & 1, (m >> 4) & 1);
            ba_verdict_t v = ba_on_enc_change(statuses[i], &s);
            T_EQ_INT(v.authed, m == 31);
            T_EQ_INT(v.drop, statuses[i] == 0 && m != 31);
        }
    }
}

/* The cases by name. */
static void test_enc_change_cases(void) {
    ba_state_t owner = st(1, 1, 1, 1, 1), plain = st(1, 0, 0, 0, 0), just_works = st(1, 1, 0, 1, 0),
               evicted = st(1, 1, 1, 1, 0), gone = st(0, 0, 0, 0, 0);
    ba_verdict_t v;
    v = ba_on_enc_change(0, &owner);            /* a bonded phone encrypted: the owner's */
    T_CHECK(v.authed && !v.drop);
    v = ba_on_enc_change(13, &owner);           /* a later attempt failed, the link is still encrypted: unchanged */
    T_CHECK(v.authed && !v.drop);
    v = ba_on_enc_change(13, &plain);           /* an attempt failed on a link that is not encrypted: not the owner's, kept */
    T_CHECK(!v.authed && !v.drop);
    v = ba_on_enc_change(0, &just_works);       /* encrypted without the passkey: dropped, its bond deleted */
    T_CHECK(!v.authed && v.drop);
    v = ba_on_enc_change(0, &evicted);          /* a bond NimBLE still holds and the stick's table does not: dropped */
    T_CHECK(!v.authed && v.drop);
    v = ba_on_enc_change(13, &evicted);         /* the same on a failed event: not the owner's, and not dropped by it */
    T_CHECK(!v.authed && !v.drop);
    v = ba_on_enc_change(13, &gone);            /* the connection ended under the event */
    T_CHECK(!v.authed && !v.drop);
}

/* The order seen on a computer (Chrome on macOS, 2026-12-20): the stick asks for security as the bonded computer
 * reconnects, the computer encrypts on its own, and an event with a nonzero status follows on the encrypted link.
 * Before: that event cleared the link and every command was NOT_PAIRED while the Pair characteristic still read. */
static void test_racing_events_keep_the_owner(void) {
    ba_state_t s = st(1, 0, 0, 0, 0);
    T_EQ_INT(ba_request_security(true, &s), 1);            /* connect: a bond is stored, the link is plain */
    bool authed = false;
    s = st(1, 1, 1, 1, 1);                                 /* the computer's own encryption completed */
    authed = ba_on_enc_change(0, &s).authed;
    T_EQ_INT(authed, 1);
    authed = ba_on_enc_change(13, &s).authed;              /* the stick's request ends unanswered */
    T_EQ_INT(authed, 1);
    authed = ba_on_enc_change(7, &s).authed;               /* and any other failed attempt */
    T_EQ_INT(authed, 1);
    /* the other order: the failure first, then the link's own state at the first write (ble_link.c look_again) */
    s = st(1, 0, 0, 0, 0);
    T_EQ_INT(ba_on_enc_change(13, &s).authed, 0);
    s = st(1, 1, 1, 1, 1);
    T_EQ_INT(ba_authed(&s), 1);
    /* a link whose bond the stick forgot stays out, whatever the order */
    s = st(1, 1, 1, 1, 0);
    T_EQ_INT(ba_authed(&s), 0);
}

/* The stick asks for security only where it holds a bond and the link is not encrypted yet. */
static void test_request_security(void) {
    ba_state_t plain = st(1, 0, 0, 0, 0), enc = st(1, 1, 1, 1, 1), gone = st(0, 0, 0, 0, 0);
    T_EQ_INT(ba_request_security(true, &plain), 1);
    T_EQ_INT(ba_request_security(false, &plain), 0);       /* a stranger: nothing to restore */
    T_EQ_INT(ba_request_security(true, &enc), 0);          /* already encrypted */
    T_EQ_INT(ba_request_security(true, &gone), 0);
    T_EQ_INT(ba_request_security(true, NULL), 0);
}

int main(void) {
    T_RUN(test_authed_needs_everything);
    T_RUN(test_enc_change_table);
    T_RUN(test_enc_change_cases);
    T_RUN(test_racing_events_keep_the_owner);
    T_RUN(test_request_security);
    T_DONE();
}
