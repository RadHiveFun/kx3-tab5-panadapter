#pragma once

#include <stdbool.h>

/* KX3 receive-control page. Every write passes through the strict KX3 CAT
 * transport policy; transmitter control remains blocked. */
void kx3_settings_modal_show(void);
bool kx3_settings_modal_is_open(void);
