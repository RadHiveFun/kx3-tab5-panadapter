#pragma once

#include "tuning.h"
#include <math.h>

// Base FFT, one point per bin including both ends. Independent of pan/zoom.
enum { SSTV_FFT=1024, SSTV_POINTS=257, SSTV_SPAN=12000,
       SSTV_MIC_SAMPLES=512, SSTV_MIC_POINTS=49, SSTV_MIC_SPAN=4500 };

static inline uint8_t sstv_level(float db, float floor, float range)
{
    float a=(db-floor)/range;
    return !(a>0) ? 0 : a>=1 ? 255 : (uint8_t)(a*255+0.5f);
}

static inline void sstv_rf_bins(uint8_t *levels, const float *fft, int if_hz)
{
    float center=if_hz*(SSTV_FFT/48000.0f);
    int base=(int)floorf(center);
    float frac=center-base;
    for (int i=0;i<SSTV_POINTS;i++) {
        int k=base+i-SSTV_POINTS/2;
        // Negative frequencies wrap at DC. Do not wrap past Nyquist.
        if (k < -SSTV_FFT/2 || k >= SSTV_FFT/2) { levels[i]=0; continue; }
        float db=fft[k & (SSTV_FFT-1)];
        if (frac && k+1<SSTV_FFT/2)
            db+=frac*(fft[(k+1) & (SSTV_FFT-1)]-db);
        levels[i]=sstv_level(db,-145.0f,100.0f);
    }
}

// Mic test starts before the radio FFT is initialised. Use a Hann window
// and Goertzel for only the positive audio bins shown on the local display.
static inline void sstv_audio_bins(uint8_t *levels, const int16_t *pcm, float *work)
{
    const float step=6.28318530718f/SSTV_MIC_SAMPLES;
    for (int i=0;i<SSTV_MIC_SAMPLES;i++)
        work[i]=pcm[i]*(1.0f-cosf(i*step))/(16384.0f*SSTV_MIC_SAMPLES);
    for (int k=0;k<SSTV_MIC_POINTS;k++) {
        float c=2.0f*cosf(step*k), a=0, b=0;
        for (int i=0;i<SSTV_MIC_SAMPLES;i++) {
            float t=work[i]+c*a-b;
            b=a;
            a=t;
        }
        float power=a*a+b*b-c*a*b;
        levels[k]=sstv_level(10*log10f(fmaxf(power,1e-10f)),-80.0f,80.0f);
    }
}

bool sstv_radio_spectrum(float *work, uint8_t *levels, uint32_t *dial, unsigned *mode);
