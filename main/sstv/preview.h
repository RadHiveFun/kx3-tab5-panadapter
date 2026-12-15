#pragma once

#include "decoder.h"
#include <string.h>

enum { SSTV_PREVIEW_WIDTH=640, SSTV_PREVIEW_HEIGHT=512 };

// Only the native preview is scaled. Round absolute row boundaries so the
// result is identical whether LVGL receives a single row or an entire batch.
// The return value is the number of display rows that need invalidating.
static inline unsigned sstv_preview_rows(uint16_t *canvas, const uint16_t *src,
                                         unsigned width, unsigned height,
                                         unsigned first, unsigned count, unsigned *top)
{
    const unsigned w=SSTV_PREVIEW_WIDTH, h=SSTV_PREVIEW_HEIGHT;
    if (!width || !height || width>SSTV_MAX_WIDTH || height>SSTV_MAX_HEIGHT ||
        first>=height || count>height-first) return 0;
    unsigned scaled=(height*w+width/2)/width;
    if (!scaled || scaled>h) return 0;
    unsigned pad=(h-scaled)/2;
    unsigned y=pad+(first*scaled+height/2)/height;
    *top=y;
    for (unsigned i=0; i<count; ++i, src+=width) {
        unsigned end=pad+((first+i+1)*scaled+height/2)/height;
        if (y==end) continue;
        uint16_t *dst=canvas+y*w;
        if (width==w) memcpy(dst,src,w*sizeof(*src));
        else {
            for (unsigned x=0; x<w; ++x)
                dst[x]=src[((2*x+1)*width)/(2*w)];
        }
        while (++y<end) memcpy(canvas+y*w,dst,w*sizeof(*dst));
    }
    return y-*top;
}
