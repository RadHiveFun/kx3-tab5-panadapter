#pragma once

#include "album.h"
#include <time.h>

// Background task only, with the card lock held. File access stays out of
// both the decoder and LVGL. These functions also run against a host directory.
bool sstv_picture_write(const char *dir,unsigned vis,unsigned hz,time_t utc,
                        const uint16_t *pixels);
bool sstv_picture_list(const char *dir,sstv_query_t query,sstv_gallery_t *page);
// Pass NULL for preview to read only the thumbnail, with no full frame I/O.
bool sstv_picture_read(const char *dir,const sstv_photo_t *photo,
                       uint16_t *preview,uint16_t *thumbnail);
