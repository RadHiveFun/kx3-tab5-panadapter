#pragma once

#ifdef __cplusplus
extern "C" {
#endif

/* Full-screen SWR graph (F47). Build once at boot, like tune_modal_init().
 * It opens by itself when a sweep starts from the web UI, so whoever is at the
 * Tab5 sees that the radio transmits and can stop it. */
void swr_sweep_view_init(void);
void swr_sweep_view_show(void);

#ifdef __cplusplus
}
#endif
