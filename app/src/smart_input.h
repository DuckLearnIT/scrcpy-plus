#ifndef SC_SMART_INPUT_H
#define SC_SMART_INPUT_H

#include "common.h"

#include <stdbool.h>

#include "input_events.h"

// Context-aware key mapping + clipboard cleaning.
// Everything on the key path is a table lookup on an atomic value: no adb
// call, no allocation, no lock, so it adds well under a millisecond.

enum sc_app_profile {
    SC_PROFILE_DEFAULT,
    SC_PROFILE_CHAT,
    SC_PROFILE_VIDEO,
    SC_PROFILE_BROWSER,
};

// Start a background thread that polls the foreground app (every 1s) through
// adb. Failure is not fatal: the profile just stays SC_PROFILE_DEFAULT.
bool
sc_smart_input_start(const char *serial);

void
sc_smart_input_stop(void);

enum sc_app_profile
sc_smart_input_profile(void);

// Rewrite the event in place according to the current profile.
// Returns true if the event was modified.
bool
sc_smart_input_map_key(struct sc_key_event *evt);

// Normalize text for the device: CRLF/CR -> LF, remove zero-width characters
// and BOM, compose Latin/Vietnamese letters to NFC.
// Returns a malloc'd string (free with free()), or NULL on OOM.
char *
sc_smart_clean_text(const char *text);

// Pure helper used by the poller, exposed for tests.
// Extracts "com.pkg" from a "mCurrentFocus=Window{... com.pkg/Activity}" line.
bool
sc_smart_parse_package(const char *line, char *out, size_t out_size);

enum sc_app_profile
sc_smart_profile_for_package(const char *pkg);

#endif
