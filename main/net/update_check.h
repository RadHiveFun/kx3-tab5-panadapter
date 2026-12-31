#pragma once
#include <stdbool.h>
#include <stddef.h>   // size_t, for update_check_get_asset_url()

#include "kx3_port.h"

// Start the background poller once after Wi-Fi setup. KX3 reads only the
// RadHive stable feed (kx3_ota.c). The upstream poller stays in update_check.c.
void update_check_start(void);

// Latest version string discovered ("v1.2.3"), or "" if none/unknown. Copies
// into out (safe from any task).
void update_check_get_latest(char *out, int out_sz);

// True if a newer-than-running version has been found.
bool update_check_available(void);

#if !KX3_PORT_RECEIVE_ONLY
void update_check_get_asset_url(char *out, size_t out_sz);
#endif

// Explicit check from the version dialog.
void update_check_now(void);

// True from the moment a check is REQUESTED until its answer has landed. A
// check is a TLS fetch that takes seconds; without this, both the Tab5's update
// window and the browser's version label re-rendered the previous verdict
// within half a second of the press and said "Up to date" about a release that
// had already been published - the offer then appeared on its own moments
// later, which reads as the button not having worked (Michael KZ4LY, Samuel
// W7STF). Anything that shows the update state must show "checking" while this
// is true rather than the last known answer.
bool update_check_in_progress(void);
