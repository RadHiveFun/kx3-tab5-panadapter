#pragma once
#include "esp_codec_dev.h"
#include "mic_samples.h"
#include <stdbool.h>

// The BSP and driver own TDM framing and ADC power. With the dev.11 power
// and input masks, slot 0 peaked at one count despite a successful register
// check. Only change input selection and gain, then check actual samples.
enum { SSTV_MIC_ERROR = -1, SSTV_MIC_SLOT_ONLY = 0, SSTV_MIC_CHUNK = 256 };

static inline bool sstv_mic_apply(esp_codec_dev_handle_t dev, const int original[4], int input)
{
    enum { GAIN1 = 0x43, SELECT = 0x10, GAIN_18_DB = 6 };
    for (int i=0; i<4; ++i) {
        int value = original[i];
        if (input) {
            value &= ~SELECT;
            if (input == i+1) value = (value & ~0x0f) | SELECT | GAIN_18_DB;
        }
        int actual;
        if (esp_codec_dev_write_reg(dev,GAIN1+i,value) != ESP_OK ||
            esp_codec_dev_read_reg(dev,GAIN1+i,&actual) != ESP_OK ||
            actual != value) return false;
    }
    return true;
}

// Discard stale DMA blocks and switching transients. Require sustained AC
// variation in the actual decoder slot. DC, +/-1 dither, a single click and
// loud signals in the other slots must not pass. No audio leaves this check.
static inline int sstv_mic_live(esp_codec_dev_handle_t dev, int16_t *raw)
{
    enum { SETTLE = 32, TEST = 12, MIN_SWING = 8 };
    int live = 0;
    for (int block=0; block<SETTLE+TEST; ++block) {
        if (esp_codec_dev_read(dev,raw,SSTV_MIC_CHUNK*SSTV_TDM_SLOTS*sizeof(*raw)) != ESP_OK)
            return SSTV_MIC_ERROR;
        if (block<SETTLE) continue;
        int lo=INT16_MAX, hi=INT16_MIN;
        for (int j=0; j<SSTV_MIC_CHUNK; ++j) {
            int sample=raw[j*SSTV_TDM_SLOTS+SSTV_MIC_SLOT];
            if (sample<lo) lo=sample;
            if (sample>hi) hi=sample;
        }
        if (hi-lo>=MIN_SWING) ++live;
    }
    return live>=8;
}

// A selector index need not match the TDM slot index. Keep consuming only
// slot 0 at all times. Never switch mid-picture or probe the headset input.
static inline int sstv_mic_route(esp_codec_dev_handle_t dev, int16_t *raw)
{
    _Static_assert(SSTV_MIC_SLOT == 0 && SSTV_TDM_SLOTS == 4, "Expected Tab5 TDM layout");
    int original[4];
    for (int i=0; i<4; ++i)
        if (esp_codec_dev_read_reg(dev,0x43+i,&original[i]) != ESP_OK) return SSTV_MIC_ERROR;
    if ((original[0] & 0x1f) != 0x16) return SSTV_MIC_ERROR;  // MIC1 enabled at 18 dB
    for (int input=1; input<=2; ++input) {
        if (!sstv_mic_apply(dev,original,input)) break;
        int live=sstv_mic_live(dev,raw);
        if (live>0) return input;
        if (live<0) break;
    }
    // If neither isolated input works, restore the known dev.10 codec
    // settings. In a very quiet room the phone may be the first sound.
    if (!sstv_mic_apply(dev,original,0) || sstv_mic_live(dev,raw)<0) return SSTV_MIC_ERROR;
    return SSTV_MIC_SLOT_ONLY;
}
