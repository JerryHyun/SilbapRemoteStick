#include "ble_auth.h"

bool ba_secure(const ba_state_t *s) { return s && s->conn && s->encrypted && s->authenticated && s->bonded; }

bool ba_authed(const ba_state_t *s) { return ba_secure(s) && s->bond_known; }

ba_verdict_t ba_on_enc_change(int status, const ba_state_t *s) {
    ba_verdict_t v = { .authed = ba_authed(s), .drop = false };
    if (status == 0 && !v.authed) v.drop = true;
    return v;
}

bool ba_request_security(bool bond_stored, const ba_state_t *s) {
    return bond_stored && s && s->conn && !s->encrypted;
}
