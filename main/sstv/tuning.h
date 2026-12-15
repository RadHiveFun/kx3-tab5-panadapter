#pragma once
#include <stdbool.h>
#include <stdint.h>

// Mode numbers match KX3 MD. DATA means DATA A, confirmed separately by DT.
enum { SSTV_LSB=1, SSTV_USB=2, SSTV_DATA=6 };
enum { SSTV_DATA_BW_HZ=4000 };
enum { SSTV_PRESETS, SSTV_FAVOURITES, SSTV_NORMAL, SSTV_LISTS, SSTV_LIST_MAX=16 };
typedef struct { uint32_t hz; unsigned mode; unsigned band; } sstv_channel_t;
typedef struct {
    sstv_channel_t target;
    int64_t started, after;
    unsigned mode_writes;
    bool dial_sent, corrected, on_entry, bw_sent;
} sstv_tune_t;
typedef enum {
    SSTV_TUNE_WAIT, SSTV_TUNE_FA, SSTV_TUNE_MD, SSTV_TUNE_BW, SSTV_TUNE_DONE, SSTV_TUNE_FAILED
} sstv_step_t;

// Normal DATA A uses the upper sideband. Keep the lower-band LSB presets.
static inline unsigned sstv_default_mode(uint32_t hz)
{
    return hz<10000000 ? SSTV_LSB : SSTV_DATA;
}

static inline bool sstv_mode_supported(unsigned mode)
{
    return mode==SSTV_USB || mode==SSTV_LSB || mode==SSTV_DATA;
}

static inline const char *sstv_mode_name(unsigned mode)
{
    return mode==SSTV_LSB ? "LSB" : mode==SSTV_USB ? "USB" :
           mode==SSTV_DATA ? "DATA A" : "";
}

static inline bool sstv_dial_valid(uint32_t hz)
{
    return (hz>=500000 && hz<=30000000) || (hz>=48000000 && hz<=54000000);
}

// One command per CAT poll. Cross the band first because its tune can recall
// a different mode. Only a newer IF reply can complete a step. If switching
// out of CW moved the dial, allow one final correction after the mode change.
static inline sstv_step_t sstv_tune_step(sstv_tune_t *t,int64_t now,int64_t reply,
                                        uint32_t dial,unsigned mode,int bw,bool rit,bool rx)
{
    if (!rx || now-t->started>=5000000) return SSTV_TUNE_FAILED;
    if (reply<=t->after || now-reply>1500000) return SSTV_TUNE_WAIT;
    if (dial!=t->target.hz || (rit && !t->on_entry)) {
        // Never pull the dial back if the operator tuned during page entry.
        if (t->on_entry) return SSTV_TUNE_FAILED;
        bool *sent=t->mode_writes ? &t->corrected : &t->dial_sent;
        if (*sent) return SSTV_TUNE_WAIT;
        *sent=true;
        // Ignore the response to an IF query already in flight this poll.
        t->after=now+60000;
        return SSTV_TUNE_FA;
    }
    if (mode!=t->target.mode) {
        if (t->bw_sent) return SSTV_TUNE_WAIT;
        // MD6 may need a subsequent DT0 to select DATA A.
        if (t->mode_writes >= (t->target.mode==SSTV_DATA ? 2u : 1u))
            return SSTV_TUNE_WAIT;
        ++t->mode_writes;
        t->after=now+60000;
        return SSTV_TUNE_MD;
    }
    // MD6 can recall another data submode and its filter. Only touch BW
    // once the destination's DT0 has confirmed DATA A.
    if (mode==SSTV_DATA && bw!=SSTV_DATA_BW_HZ) {
        if (t->bw_sent) return SSTV_TUNE_WAIT;
        t->bw_sent=true;
        t->after=now+60000;
        return SSTV_TUNE_BW;
    }
    return SSTV_TUNE_DONE;
}
