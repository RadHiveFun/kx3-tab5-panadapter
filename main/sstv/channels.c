#include "kx3_port.h"
#if KX3_PORT_RECEIVE_ONLY
#include "receiver.h"
#include "microphone.h"
#include "cat/cat.h"
#include "ui/ui.h"
#include "esp_timer.h"
#include "nvs.h"
#include <stdlib.h>
#include <stdio.h>
#include <string.h>

// Common analogue SSTV activity frequencies, not exclusive channels.
// https://www.qsl.net/nf4rc/ARES%20SSTV%20Primer%20-%20Rev%2001%20-%207-17-2107.pdf#page=2
static const sstv_channel_t presets[] = {
    {14230000,SSTV_DATA,20}, {21340000,SSTV_DATA,15}, {28680000,SSTV_DATA,10},
    { 7171000,SSTV_LSB,40}, { 3730000,SSTV_LSB,80}, { 3845000,SSTV_LSB,80}
};
_Static_assert(sizeof(presets)/sizeof(*presets)<=SSTV_LIST_MAX,"Preset list too long");

unsigned sstv_radio_mode(void)
{
    const char *mode=cat_get_mode_str();
    if (!mode) return 0;
    if (!strcmp(mode,"USB")) return SSTV_USB;
    if (!strcmp(mode,"LSB")) return SSTV_LSB;
    if (!strcmp(mode,"DiGi") && cat_kx3_data_a_fresh()) return SSTV_DATA;
    return 0;
}

unsigned sstv_manual_mode(uint32_t hz)
{
    return sstv_default_mode(hz);
}

// One separate key per band. Pack mode into the upper four bits. Looking at
// the menu must never create a namespace or write to the regular band memory.
static bool band_key(uint32_t hz,char key[16],uint32_t *lo,uint32_t *hi)
{
    if (!ui_validate_band_freq_hz(hz,lo,hi)) return false;
    snprintf(key,16,"b%lu",(unsigned long)*lo);
    return true;
}

unsigned sstv_channels(unsigned group,sstv_channel_t *list)
{
    if (group==SSTV_PRESETS) {
        memcpy(list,presets,sizeof(presets));
        return sizeof(presets)/sizeof(*presets);
    }
    if (group!=SSTV_NORMAL && group!=SSTV_FAVOURITES) return 0;
    nvs_handle_t store=0;
    if (group==SSTV_FAVOURITES &&
        nvs_open_from_partition("user_nvs","sstv",NVS_READONLY,&store)!=ESP_OK) return 0;
    int count=0;
    const cat_band_entry_t *bands=cat_get_band_list(&count);
    unsigned n=0;
    for (int i=0;i<count && n<SSTV_LIST_MAX;++i) {
        char key[16];
        uint32_t lo,hi,hz=bands[i].center_hz;
        if (!band_key(hz,key,&lo,&hi)) continue;
        unsigned mode;
        if (group==SSTV_NORMAL) {
            uint32_t last=ui_band_last_hz(hz);
            if (last>=lo && last<=hi) hz=last;
            mode=sstv_default_mode(hz);
        } else {
            uint32_t saved;
            if (nvs_get_u32(store,key,&saved)!=ESP_OK) continue;
            mode=saved>>28;
            hz=saved&0x0fffffff;
            if (!sstv_mode_supported(mode) || hz<lo || hz>hi) continue;
        }
        list[n++]=(sstv_channel_t){hz,mode,(unsigned)atoi(bands[i].name)};
    }
    if (group==SSTV_FAVOURITES) nvs_close(store);
    return n;
}

const char *sstv_save_channel(uint32_t expected_hz,unsigned expected_mode)
{
    if (ui_mode_get()!=UI_MODE_SSTV || sstv_mic_active() || !cat_kx3_dial_fresh() ||
        !cat_digital_rx_window_valid(esp_timer_get_time()-600000)) return "KX3 receive required";
    sstv_status_t s;
    sstv_rx_read(&s,0,0,NULL,0);
    if (s.tuning || !s.frame) return "Wait for the KX3";
    uint32_t hz=cat_get_frequency(),lo,hi;
    unsigned mode=sstv_radio_mode();
    if (hz!=expected_hz || mode!=expected_mode) return "Dial changed. Try again.";
    char key[16];
    if (!mode || !band_key(hz,key,&lo,&hi)) return "Select an amateur band and USB, LSB or DATA A";
    int count=0;
    const cat_band_entry_t *bands=cat_get_band_list(&count);
    int i=0;
    while (i<count && (bands[i].center_hz<lo || bands[i].center_hz>hi)) ++i;
    if (i==count) return "Choose a band in the KX3 list";
    nvs_handle_t store;
    if (nvs_open_from_partition("user_nvs","sstv",NVS_READWRITE,&store)!=ESP_OK)
        return "Storage unavailable";
    esp_err_t err=nvs_set_u32(store,key,hz|(mode<<28));
    if (err==ESP_OK) err=nvs_commit(store);
    nvs_close(store);
    return err==ESP_OK ? NULL : "Could not save favourite";
}
#endif
