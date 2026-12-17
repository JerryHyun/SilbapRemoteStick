#pragma once
#include <stddef.h>
/* The built-in help text served by GET /api/help. It lives in the firmware only: nothing about the dongle is
 * written to the card the machine reads (settings are in NVS, see docs/app-link/design.md).
 * First line "SilbapRemoteStick help v<version>" (a leading 'v' of version is not doubled), then the ko, en, zh and
 * ja sections. Returns the byte count written (without the NUL), or -1 when out is NULL/empty or too small. */
int help_text(const char *version, char *out, size_t out_sz);
