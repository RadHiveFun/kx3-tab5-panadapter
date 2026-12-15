#pragma once

#include "decoder.h"
#include <stdbool.h>

enum { SSTV_PER_PAGE=6, SSTV_THUMB_W=72, SSTV_THUMB_H=56,
       SSTV_THUMB_PIXELS=SSTV_THUMB_W*SSTV_THUMB_H };
typedef struct {
    unsigned id, vis, hz;  // Hz is zero for a microphone test
    char utc[16];          // YYYYMMDD-HHMMSS, zeros if no clock
} sstv_photo_t;

typedef struct {
    unsigned edge;         // Exclusive ID boundary, 0 for latest
    bool newer;
    unsigned select;       // Select a specific ID if present
} sstv_query_t;

typedef struct {
    sstv_photo_t photos[SSTV_PER_PAGE];
    unsigned count, first, total, selected;
    uint16_t *preview;     // SSTV_PREVIEW_WIDTH x SSTV_PREVIEW_HEIGHT
    uint16_t *thumbs;      // Optional, one tiny RGB565 image per list entry
    unsigned thumb_mask;
    const char *error;     // Static string, can coexist with a valid list
} sstv_gallery_t;

void sstv_album_init(void);
void sstv_album_save(const sstv_info_t *info,const uint16_t *pixels,uint32_t hz);
const char *sstv_album_status(bool show_last);
// An active copy/write must finish before restarting. Pending includes any
// snapshots waiting between retries, which will be lost on power-down.
bool sstv_album_saving(void);
unsigned sstv_album_pending(void);

// LVGL owns a single gallery. A new request or cancel supersedes pending reads.
// A successful take transfers ownership of both buffers to the caller.
bool sstv_gallery_request(sstv_query_t query);
bool sstv_gallery_take(sstv_gallery_t *out);
void sstv_gallery_cancel(void);
void sstv_gallery_release(sstv_gallery_t *page);
