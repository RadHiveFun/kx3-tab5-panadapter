#include "ui_mode.h"
#include "kx3_port.h"

#if KX3_PORT_RECEIVE_ONLY
#include "cat.h"
#include "esp_timer.h"
#include "rtty_tx.h"
#endif

static volatile ui_mode_t s_ui_mode = UI_MODE_PANADAPTER;

ui_mode_t ui_mode_get(void)
{
    return s_ui_mode;
}

void ui_mode_set(ui_mode_t mode)
{
    s_ui_mode = mode;
}

bool ui_mode_holds_tx_spectrum(ui_mode_t mode)
{
#if KX3_PORT_RECEIVE_ONLY
    if (mode != UI_MODE_CW && mode != UI_MODE_RTTY) return false;
    if (mode == UI_MODE_CW && cat_kx3_cw_busy()) return true;
    if (mode == UI_MODE_RTTY && rtty_tx_keyed()) return true;
    /* Bridge short CW key-up gaps and let the zoom FFT acquire RX samples
     * after the radio returns to receive. This is a display-only delay. */
    const int64_t rx_settle_us = mode == UI_MODE_CW ? 700000 : 350000;
    return !cat_digital_rx_window_valid(esp_timer_get_time() - rx_settle_us);
#else
    (void)mode;
    return false;
#endif
}
