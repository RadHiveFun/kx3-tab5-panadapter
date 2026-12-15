#pragma once
#include <stdint.h>
#include <stddef.h>

enum { SSTV_TDM_SLOTS = 4, SSTV_MIC_SLOT = 0 };

// The decoder mixes the positive-frequency band to baseband and low-passes
// before discrimination. Real audio can therefore use I = mic, Q = 0.
// Compact in place. The output never reaches the next unread 4-slot frame.
static inline unsigned sstv_mic_unpack(int16_t *raw, size_t frames)
{
    unsigned peak = 0;
    for (size_t i=0; i<frames; i++) {
        int v=raw[i*SSTV_TDM_SLOTS+SSTV_MIC_SLOT];
        unsigned a=(unsigned)(v<0 ? -v : v);
        if (a>peak) peak=a;
        raw[2*i]=(int16_t)v;
        raw[2*i+1]=0;
    }
    return peak;
}
