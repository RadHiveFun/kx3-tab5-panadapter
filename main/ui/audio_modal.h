#pragma once
#include <stdbool.h>

/* The one audio window (operator, 2026-12-26): three tabs.
 *
 * Listen  what you reach for while listening. A tap on the S-meter opens it
 *         (Samuel W7STF, 2026-10-22: one tap, not four gestures).
 * Sound   the AGC timing and the binaural split.
 * Input   where the audio comes from, and the line-in gain.
 *
 * It replaces the two windows there were and the two gain cards in the drawer,
 * so each audio setting has one home. */
typedef enum { AUDIO_TAB_LISTEN, AUDIO_TAB_SOUND, AUDIO_TAB_INPUT } audio_tab_t;

void audio_modal_init(void);
void audio_modal_show(void);                    /* the Listen tab */
void audio_modal_show_tab(audio_tab_t tab);
bool audio_modal_is_open(void);

/* True once, after the restart that a change of input asked for: the caller
 * opens the Input tab so the operator sees the result. */
bool audio_modal_reopen_pending(void);
