#pragma once
#include <stdbool.h>
#include <stdint.h>

bool sstv_view_show(void);
bool sstv_view_visible(void);
void sstv_view_hide(void);
void sstv_view_frequencies(void);
void sstv_view_tune(uint32_t hz, unsigned mode);
