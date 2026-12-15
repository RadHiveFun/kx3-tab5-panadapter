#pragma once

#include "spectrum.h"

// Whole LCD width. Leave the full 640 x 512 preview below the scale.
enum { SSTV_PLOT_W=1280, SSTV_PLOT_H=66 };

static inline void sstv_plot(uint16_t *dst, const uint8_t *levels, unsigned mode, bool mic,
                             uint8_t work[2*SSTV_PLOT_W])
{
    const int width=SSTV_PLOT_W, h=SSTV_PLOT_H;
    const int n=mic ? SSTV_MIC_POINTS : SSTV_POINTS;
    const int span=mic ? SSTV_MIC_SPAN : SSTV_SPAN;
    const int origin=mic ? 0 : span/2;
    const int left=origin+(mode==SSTV_LSB ? -2300 : 1200);
    const int right=origin+(mode==SSTV_LSB ? -1200 : 2300);
    const int x1=(left*width+span/2)/span, x2=(right*width+span/2)/span;
    // Precompute the trace, then write contiguous scanlines to PSRAM.
    uint8_t *y=work, *ticks=work+width;
    for (int x=0;x<width;x++) {
        // Linear interpolation includes the last endpoint, even on the mic scale.
        int pos=x*(n-1), k=pos/(width-1), rem=pos%(width-1);
        int value=levels[k];
        if (rem) value+=(levels[k+1]-value)*rem/(width-1);
        y[x]=h-2-(value*(h-3)+127)/255;
        int divisions=mic?9:6;
        ticks[x]=((x*divisions+divisions/2)%width)<divisions;
    }
    for (int j=0;j<h;j++) {
        int last=y[0];
        bool grid=(j==16 || j==32 || j==48);
        for (int x=0;x<width;x++) {
            bool band=x>=x1 && x<=x2;
            int line=y[x];
            uint16_t color;
            if (j>line) color=band ? 0x12f0 : 0x0968;
            else if (ticks[x] || grid) color=band ? 0x126d : 0x1126;
            else color=band ? 0x09ca : 0x0062;
            if (x==x1 || x==x2) color=0x2491;
            if (!mic && x==width/2) color=0xfdc8;
            // Join adjacent heights, including narrow single-bin signals.
            int top=last<line?last:line, bottom=last>line?last:line;
            *dst++=(j>=top && j<=bottom+1) ? 0x57f9 : color;
            last=line;
        }
    }
}
