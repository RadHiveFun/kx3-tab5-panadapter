// Analog SSTV from ascending-RF complex KX3 samples. Timing and colour equations
// follow J. L. Barber N7CXI, A Technical Description of SSTV Modes, Appendix B.
// https://www.classicsstv.com/downloads/daytonpaper.pdf
#include "decoder.h"
#include <math.h>
#include <stdbool.h>
#include <string.h>
#ifdef ESP_PLATFORM
#include "esp_log.h"
#endif

enum { D = 4, RATE = SSTV_IQ_RATE / D, MS = RATE / 1000, TAPS = 80,
       // Scottie DX needs 1050.3 ms plus the initial sync and search margin.
       CENTER = 1700, MAX_SCAN = 1080 * MS };
typedef enum { ROBOT36, ROBOT72, MARTIN, SCOTTIE, WRAASE, PD } family_t;
typedef struct {
    const char *name;
    family_t family;
    int vis, width, height;
    float colour_ms, sync_end_ms, line_ms;
} format_t;

// Times in ms. Scottie sync follows green and blue. Each PD scan carries
// two luminance lines with shared chroma, regardless of the picture size.
#define SCOTTIE_MODE(name, vis, c) \
    {name, SCOTTIE, vis, 320, 256, c, 12.0f + 2*(c), 13.5f + 3*(c)}
#define PD_MODE(name, vis, w, h, c) \
    {name, PD, vis, w, h, c, 20.0f, 22.08f + 4*(c)}
static const format_t formats[] = {
    {"Robot 36", ROBOT36, 8, 320, 240, 44.0f, 9.0f, 150.0f},
    {"Robot 72", ROBOT72, 12, 320, 240, 69.0f, 9.0f, 300.0f},
    {"Martin M1", MARTIN, 44, 320, 256, 146.432f, 4.862f, 446.446f},
    {"Martin M2", MARTIN, 40, 320, 256, 73.216f, 4.862f, 226.798f},
    SCOTTIE_MODE("Scottie S1", 60, 138.240f),
    SCOTTIE_MODE("Scottie S2", 56, 88.064f),
    SCOTTIE_MODE("Scottie DX", 76, 345.600f),
    {"Wraase SC2-180", WRAASE, 55, 320, 256, 235.0f, 5.5225f, 711.0225f},
    PD_MODE("PD50",  93, 320, 256,  91.520f),
    PD_MODE("PD90",  99, 320, 256, 170.240f),
    PD_MODE("PD120", 95, 640, 496, 121.600f),
    PD_MODE("PD160", 98, 512, 400, 195.584f),
    PD_MODE("PD180", 96, 640, 496, 183.040f),
    PD_MODE("PD240", 97, 640, 496, 244.480f),
    PD_MODE("PD290", 94, 800, 616, 228.800f),
};
#undef SCOTTIE_MODE
#undef PD_MODE

sstv_info_t sstv_format(unsigned vis)
{
    for (unsigned i=0; i<sizeof(formats)/sizeof(formats[0]); ++i) {
        const format_t *f=&formats[i];
        if (vis==(unsigned)f->vis)
            return (sstv_info_t){.vis=vis,.name=f->name,.width=f->width,.height=f->height};
    }
    return (sstv_info_t){0};
}

// Robot 36 microphone timing. Keep absolute sync positions in samples,
// independent of the part of the rolling line buffer currently in memory.
enum { ROBOT_NOMINAL = 150*MS, HISTORY = 16, LOOKBACK = 10,
       LEVEL_BINS = MAX_SCAN/MS+1 };
_Static_assert(HISTORY >= LOOKBACK+4, "Keep sync history through both pending pairs");
_Static_assert(MAX_SCAN >= 4*ROBOT_NOMINAL+40*MS, "Room for Robot 36 look-ahead");
typedef struct {
    int observed, section;
    float start, period;
    bool valid, damaged;
} robot_sync_t;

struct sstv_decoder {
    sstv_publish_t publish;
    void *context;
    sstv_info_t info;
    const format_t *fmt;
    float co, si, dc, ds, prev_i, prev_q;
    float re[TAPS*2], im[TAPS*2], coeff[TAPS];
    unsigned pos, phase;
    float leader, bin_sum, bit_sum;
    int bin_n, leader_ms, transition_ms, header_ms, bits, shift;
    bool header, sync_checked, acoustic, lsb;
    int16_t line[MAX_SCAN];
    int used, missing, row;
    float origin;
    int base, section;
    robot_sync_t sync[HISTORY];
    bool swapped;
    unsigned clear_pairs;
    float min_power, max_power;
    bool unstable[LEVEL_BINS];
    uint8_t plane[4][SSTV_MAX_WIDTH];
    uint16_t rgb[2*SSTV_MAX_WIDTH];
};

size_t sstv_decoder_size(void) { return sizeof(sstv_decoder_t); }

void sstv_decoder_init(sstv_decoder_t *d, int dial_iq_hz,
                       sstv_publish_t publish, void *context)
{
    memset(d, 0, sizeof(*d));
    d->publish = publish;
    d->context = context;
    d->info.name = "";
    float step = 6.28318530718f * (CENTER + dial_iq_hz) / SSTV_IQ_RATE;
    d->dc = cosf(step);
    d->ds = sinf(step);
    d->co = 1;
    // Keep VIS and video together, reject the other sideband before phase detection.
    for (int k=0; k<TAPS; ++k) {
        float x = k - (TAPS - 1)*0.5f;
        float window = 0.54f - 0.46f*cosf(6.28318530718f*k/(TAPS-1));
        d->coeff[k] = window*sinf(6.28318530718f*1220*x/SSTV_IQ_RATE)/(3.14159265359f*x);
    }
}

void sstv_decoder_init_lsb(sstv_decoder_t *d, int dial_iq_hz,
                           sstv_publish_t publish, void *context)
{
    // Conjugate the entire baseband, including the signed dial offset.
    // A tone at dial - audio now appears at -dial + audio.
    sstv_decoder_init(d,-dial_iq_hz,publish,context);
    d->lsb=true;
}

void sstv_decoder_init_mic(sstv_decoder_t *d, sstv_publish_t publish, void *context)
{
    sstv_decoder_init(d,0,publish,context);
    d->acoustic=true;
}

static void event(sstv_decoder_t *d, sstv_state_t state, unsigned rows)
{
    d->info.state = state;
    d->info.rows += rows;
    d->publish(&d->info, rows ? d->rgb : NULL, rows, d->context);
}

static void header_done(sstv_decoder_t *d)
{
    int parity = d->bits;
    for (int i=1; i<8; ++i) parity ^= d->bits >> i;
    if (parity & 1) { event(d, SSTV_WAIT, 0); return; }
    unsigned vis = d->bits & 127;
    d->info = (sstv_info_t){.vis=vis, .offset_hz=d->shift, .name=""};
    for (unsigned i=0; i<sizeof(formats)/sizeof(formats[0]); ++i) {
        const format_t *f = &formats[i];
        if ((unsigned)f->vis != vis) continue;
        d->fmt = f;
        d->info.name = f->name;
        d->info.width = f->width;
        d->info.height = f->height;
        d->missing = d->row = d->used = 0;
        d->base = d->section = 0;
        d->swapped = false;
        d->clear_pairs = 0;
        d->sync_checked = false;
        // Scottie's first sync precedes the repeating green/blue/sync/red unit.
        d->origin = f->family == SCOTTIE ? 9*MS : 0;
        event(d, SSTV_RECEIVING, 0);
        return;
    }
    event(d, SSTV_UNSUPPORTED, 0);
}

// Work in 1 ms bins for leader and VIS only. Ignore the edges of each bit.
// A ten-ms leader break fails the start-bit test and rearms for the next leader.
static void header_bin(sstv_decoder_t *d, float hz)
{
    if (!d->header) {
        // Average through noisy 1 ms bins. A single bad bin should not
        // discard most of a 300 ms leader or move the frequency estimate.
        if (d->leader_ms && fabsf(hz-d->leader)>175) {
            // A 1 ms bin can straddle the 1900-to-1200 transition. Keep
            // the established leader until we have a full start-bit bin.
            if (fabsf(hz-d->leader+700)>=210 && ++d->transition_ms<=2) return;
        } else if (fabsf(hz-1900) < 250) {
            d->transition_ms = 0;
            if (!d->leader_ms) d->leader = hz;
            // Once the mic leader is established, reduce the influence of
            // the last partial bin spanning the switch to the VIS start bit.
            float gain=d->acoustic && d->leader_ms>=180 ? 0.01f : 0.05f;
            d->leader += gain*(hz-d->leader);
            if (d->leader_ms < 300) ++d->leader_ms;
            return;
        }
        if (d->leader_ms >= 180 && fabsf(d->leader-1900)<130 &&
            fabsf(hz-d->leader+700)<210) {
            d->shift = (int)lroundf(d->leader)-1900;
            d->header = true;
            d->header_ms = d->bits = 0;
            d->bit_sum = 0;
            event(d, SSTV_HEADER, 0);
        }
        d->leader_ms = 0;
        if (!d->header) return;
    }
    int bit = d->header_ms / 30, t = d->header_ms++ % 30;
    if (t>=5 && t<25) d->bit_sum += hz-d->shift;
    if (t!=29) return;
    float f = d->bit_sum / 20;
    d->bit_sum = 0;
    if (bit==0 || bit==9) {
        if (fabsf(f-1200)>60) {
            d->header = false;
            event(d, SSTV_WAIT, 0);
        } else if (bit==9) {
            d->header = false;
            header_done(d);
        }
    } else if (fabsf(f-1100)<70) {
        d->bits |= 1 << (bit-1);
    } else if (fabsf(f-1300)>=70) {
        d->header = false;
        event(d, SSTV_WAIT, 0);
    }
}

static uint8_t clip(int v) { return v<0 ? 0 : v>255 ? 255 : v; }
static uint16_t pack(int r, int g, int b)
{
    return ((clip(r)&248)<<8) | ((clip(g)&252)<<3) | (clip(b)>>3);
}

// A clean FM carrier has a nearly constant envelope. Phase estimates near
// acoustic nulls can jump across the entire brightness range. Preserve the
// broad filter there, even when those jumps look like a sharp picture edge.
// Index by absolute time so dropping rendered samples needs no second copy.
static void robot_level(sstv_decoder_t *d, float power)
{
    int sample=d->base+d->used;
    if (sample%MS==0) {
        d->min_power=d->max_power=power;
        return;
    }
    if (power<d->min_power) d->min_power=power;
    if (power>d->max_power) d->max_power=power;
    if (sample%MS==MS-1)
        d->unstable[(sample/MS)%LEVEL_BINS]=d->max_power>2.0f*d->min_power;
}

static bool robot_clear(const sstv_decoder_t *d, int k)
{
    int mid=(d->base+k)/MS;
    if (mid<2 || (mid+3)*MS>d->base+d->used) return false;
    for (int j=mid-2;j<=mid+2;++j)
        if (d->unstable[j%LEVEL_BINS]) return false;
    return true;
}

static int video_hz(int hz)
{
    return hz<1350 ? 1350 : hz>2450 ? 2450 : hz;
}

// Reflections beat against the wanted tone. Average the discriminator in a
// triangular window, limiting phase spikes at deep nulls. Stay inside the
// component so sync, separators and adjacent planes never tint the edges.
static int acoustic_video(const sstv_decoder_t *d, int k, int lo, int hi, bool colour)
{
    const int16_t *line=d->line;
    int radius=colour?33:23;
    // Compare two neighbourhoods, not individual noisy samples. Reduce the
    // brightness window at transitions while preserving the quiet margins.
    if (!colour && k-26>=lo && k+26<hi && robot_clear(d,k)) {
        int contrast=0;
        for (int j=11;j<=26;++j)
            contrast+=video_hz(line[k-j])-video_hz(line[k+j]);
        int hz=(contrast<0?-contrast:contrast)/16;
        if (hz>145) radius=hz>=385 ? 6 : 23-(hz-145)*17/240;
        // Repeated fine detail can average out on both sides. Measure
        // contrast over four-sample blocks too, dropping the largest and
        // smallest block to keep a single phase spike from opening the filter.
        int min1=10000,min2=10000,max1=0,max2=0;
        for (int j=-20;j<20;j+=4) {
            int v=0;
            for (int n=0;n<4;++n) v+=video_hz(line[k+j+n]);
            if (v<min1) { min2=min1; min1=v; }
            else if (v<min2) min2=v;
            if (v>max1) { max2=max1; max1=v; }
            else if (v>max2) max2=v;
        }
        if (max2-min2>4*390) radius=3;
    }
    int sum=0, weight=0;
    for (int i=1-radius;i<radius;++i) {
        if (k+i<lo || k+i>=hi) continue;
        int w=radius-(i<0?-i:i);
        sum+=video_hz(line[k+i])*w;
        weight+=w;
    }
    return weight?(sum+weight/2)/weight:line[k];
}

static void component(sstv_decoder_t *d, int channel, float start, float length)
{
    int width = d->fmt->width;
    float step = length * MS / width;
    float at = d->origin + start*MS + 0.5f*step;
    int lo=(int)lroundf(d->origin+start*MS);
    int hi=(int)lroundf(d->origin+(start+length)*MS);
    const bool phone=d->acoustic && d->fmt->family==ROBOT36;
    const bool colour=channel==1 || channel==2;
    if (phone) {
        // Keep nearby separator and sync transitions out of the window.
        // Extend the last clean estimate to the edge without scaling the row.
        if (colour) lo+=MS;
        hi-=2*MS;
    }
    if (lo<0) lo=0;
    if (hi>d->used) hi=d->used;
    if (phone && hi<=lo) {
        memset(d->plane[channel],colour?128:16,width);
        return;
    }
    for (int x=0; x<width; ++x, at+=step) {
        int k = (int)at;
        if (k<0) k=0;
        if (k>=d->used) k=d->used-1;
        int v = d->line[k];
        if (phone) {
            if (k<lo) k=lo;
            if (k>=hi) k=hi-1;
            v=acoustic_video(d,k,lo,hi,colour);
        } else if (step>=3 && k>0 && k+1<d->used)
            v = (2*v+d->line[k-1]+d->line[k+1]+2)/4;
        d->plane[channel][x] = clip(((v-1500)*255+400)/800);
    }
}

// Both Robot formats use a 9 ms pulse. A phone speaker can smear its trailing
// edge, so check a run of half-ms averages on both sides of the transition.
// A single narrow dip in the picture cannot stand in for a sync pulse.
static int robot_edge(const sstv_decoder_t *d, int expected)
{
    const int bin=MS/2;
    int best=100000, found=0;
    for (int edge=expected-6*MS; edge<=expected+6*MS; ++edge) {
        if (edge<3*MS || edge+2*MS>d->used) continue;
        int pre=edge/bin;
        if (pre>16) pre=16;
        int locked=0, porch=0, cost=0;
        for (int i=-pre; i<4; ++i) {
            int sum=0;
            for (int j=0;j<bin;++j) sum+=d->line[edge+i*bin+j];
            int hz=sum/bin;
            if (i<0 && hz>=1060 && hz<=1340) ++locked;
            if (i>=0 && hz>=1340 && hz<=1740) ++porch;
            int err=hz-(i<0?1200:1500);
            if (err<0) err=-err;
            cost+=err>300 ? 300 : err;
        }
        if (locked*3<pre*2 || porch<2) continue;
        int delta=edge-expected;
        cost=cost*16/(pre+4) + (delta<0?-delta:delta)*3;
        if (cost<best) { best=cost; found=edge; }
    }
    return found;
}

// Once a Robot pulse has been validated, prefer its picture-to-sync edge
// for timing. The larger frequency step is clearer in a room with echoes.
static int robot_start(const sstv_decoder_t *d, int edge)
{
    const int nominal=edge-9*MS;
    if (nominal<5*MS) return nominal;
    int best=0, start=nominal;
    for (int i=nominal-3*MS;i<=nominal+3*MS;++i) {
        int score=0;
        for (int j=-2*MS;j<2*MS;++j) {
            int v=d->line[i+j];
            if (v<1200) v=1200;
            if (v>1700) v=1700;
            score+=j<0?v:-v;
        }
        if (score>best) { best=score; start=i; }
    }
    return best>=2*MS*140?start:nominal;
}

// A short gap in the input moves the next pulse into the current scan.
// Require a sustained sync run and a valid porch before moving the boundary.
static int early_robot_start(const sstv_decoder_t *d, int end)
{
    int run=0;
    for (int i=end-75*MS;i>=0 && i+3*MS<=d->used;i+=MS) {
        int sum=0;
        for (int j=0;j<MS;++j) sum+=d->line[i+j];
        if (sum>=1070*MS && sum<=1330*MS) {
            ++run;
        } else {
            if (run>=7 && run<=12) {
                int edge=robot_edge(d,i);
                if (edge) {
                    int start=robot_start(d,edge);
                    if (start<end-3*MS) return start;
                }
            }
            run=0;
        }
    }
    return 0;
}

static void compose(sstv_decoder_t *d, int rows)
{
    const format_t *f=d->fmt;
    const bool yuv=f->family==ROBOT36 || f->family==ROBOT72 || f->family==PD;
    for (int y=0; y<rows; ++y) {
        for (int x=0; x<f->width; ++x) {
            int a=d->plane[y?3:0][x], b=d->plane[1][x], z=d->plane[2][x];
            if (yuv) {
                int l=298*(a-16)+128, cr=b-128, cb=z-128;
                d->rgb[y*f->width+x]=pack((l+409*cr)>>8,(l-208*cr-100*cb)>>8,(l+516*cb)>>8);
            } else d->rgb[x]=pack(a,b,z);
        }
    }
}

// Adapted from Amberwave's line-clock fit and Android Robot36's separator
// check (source references and notices in third_party/sstv/NOTICE.txt).
// Fit offsets from nominal time, relative to the target row, to keep the
// sums small. A second pass rejects bad edges. Never fit across a gap.
static void robot_fit(const sstv_decoder_t *d, int target, int last,
                      float *start, float *period)
{
    const robot_sync_t *t=&d->sync[target%HISTORY];
    int first=target>LOOKBACK ? target-LOOKBACK : 0;
    float offset=0, drift=t->period-ROBOT_NOMINAL;
    for (int pass=0;pass<2;++pass) {
        float sx=0, sy=0, xx=0, xy=0;
        int n=0;
        for (int r=first;r<=last;++r) {
            const robot_sync_t *p=&d->sync[r%HISTORY];
            if (p->section!=t->section || !p->valid) continue;
            int x=r-target;
            float y=(p->observed-x*ROBOT_NOMINAL)-t->start;
            if (fabsf(y-offset-drift*x)>(pass?1.0f:3.0f)*MS) continue;
            sx+=x; sy+=y; xx+=x*x; xy+=x*y; ++n;
        }
        if (!n) break;
        if (n>=4) {
            float slope=(n*xy-sx*sy)/(n*xx-sx*sx);
            // A clock much further away is more likely a misplaced pulse.
            if (fabsf(slope)<=ROBOT_NOMINAL*0.006f) drift=slope;
        }
        offset=(sy-sx*drift)/n;
    }
    *start=t->start+offset;
    *period=ROBOT_NOMINAL+drift;
}

// Use the clearer falling edge after VIS. A merged VIS stop and first sync
// have only a trailing edge. A gap starts a fresh timing section.
static void robot_observe(sstv_decoder_t *d, int at, bool gap)
{
    int r=d->row;
    float prior=r ? d->sync[(r-1)%HISTORY].period : ROBOT_NOMINAL;
    float predicted=d->base+d->origin;
    // A short dropout can be too small for the early-pulse detector.
    // Confirm the timing step with the next pulse before breaking the fit.
    // The damaged row is still pending thanks to the two-line look-ahead.
    if (!gap && !d->missing && r>=2) {
        robot_sync_t *before=&d->sync[(r-2)%HISTORY];
        robot_sync_t *prev=&d->sync[(r-1)%HISTORY];
        float jump=prev->observed-(before->start+before->period);
        float residual=d->base+at-prev->observed-before->period;
        if (prev->valid && prev->section==before->section &&
            fabsf(jump)>1.5f*MS && fabsf(residual)<0.75f*MS) {
            if (r==2) {
                // The first sync can blend into the VIS stop bit.
                before->valid=false;
                before->start=prev->observed-before->period;
            } else {
                before->damaged=true;
                prev->section=++d->section;
            }
            prior=prev->period=before->period;
            prev->start=prev->observed;
            predicted=prev->start+prior;
        }
    }
    if (gap) ++d->section;
    if (gap || (!r && !d->missing)) predicted=d->base+at;
    robot_sync_t *s=&d->sync[r%HISTORY];
    // The first pulse can begin slightly before the VIS bin boundary.
    *s=(robot_sync_t){.observed=at+d->base,.valid=!d->missing,
                      .start=predicted,.period=prior,.section=d->section};
    robot_fit(d,r,r,&s->start,&s->period);
    d->origin=s->start-d->base;
}

// Vote inside the 4.5 ms separator. A weak or ambiguous tone must not
// reverse the two colour planes. 1500 Hz is Cr and 2300 Hz is Cb.
static int robot_separator(const sstv_decoder_t *d, float start, float scale)
{
    int lo=(int)lroundf(start+100.7f*scale);
    int hi=(int)lroundf(start+103.8f*scale);
    if (lo<0 || hi>d->used) return 0;
    int votes=0;
    for (int i=lo;i<hi;++i) {
        int f=d->line[i];
        if (f>=1300 && f<=1730) --votes;
        if (f>=2070 && f<=2500) ++votes;
    }
    int limit=(hi-lo)/2;
    return votes > limit ? 2 : votes < -limit ? 1 : 0;
}

// Keep dev.9 smoothing if the sync tones are badly distorted. Require
// at least 6 ms of each 9 ms pulse and 14 ms across the pair near 1200 Hz.
// This allows a weaker pulse on alternate lines. Timing recovery is separate.
static bool robot_detail_ready(const sstv_decoder_t *d, int first, const float start[2])
{
    int total=0;
    for (int i=0;i<2;++i) {
        int at=(int)start[i];
        if (d->sync[(first+i)%HISTORY].damaged || at<0 || at+9*MS>d->used)
            return false;
        int good=0;
        for (int j=0;j<9*MS;++j) {
            int f=d->line[at+j];
            if (f>=1100 && f<=1300) ++good;
        }
        if (good<6*MS) return false;
        total+=good;
    }
    return total>=14*MS;
}

// Cubic smoothstep in the original luma range. The result is monotone,
// fixes the two endpoints and cannot introduce an overshoot.
static int robot_contrast(int v, int lo, int hi)
{
    int span=hi-lo;
    return v+(v-lo)*(hi-v)*(2*v-lo-hi)/(span*span);
}

static void robot_edges(uint8_t *row, const uint8_t *other, int width)
{
    // Robot 36 uses video luma levels 16..235. Keep low contrast texture
    // and slow gradients intact. Both lines must show the same edge.
    enum { MIN_SPAN=80, MIN_STEP=10, MAX_CHANGE=24 };
    for (int i=0; i<width-1;) {
        if (row[i]==row[i+1]) { ++i; continue; }
        int begin=i, last=i, steep=0;
        int dir=row[i+1]>row[i]?1:-1;
        // Follow one rise or fall. Allow two equal samples for rounding.
        while (i+1<width) {
            int step=dir*(row[i+1]-row[i]);
            if (step<0 || (!step && i-last>=2)) break;
            ++i;
            if (step) last=i;
            if (step>steep) steep=step;
        }
        int span=dir*(row[last]-row[begin]);
        int support=dir*(other[last]-other[begin]);
        if (last-begin<2 || span<MIN_SPAN || steep<MIN_STEP ||
            (steep-1)*(last-begin)<=span || 3*support<2*span) continue;

        int lo=row[dir>0?begin:last], hi=lo+span;
        for (int j=begin+1; j<last; ++j) {
            int v=row[j];
            int y=robot_contrast(v,lo,hi);
            if (span>=2*MIN_SPAN) y=robot_contrast(y,lo,hi);
            if (y>v+MAX_CHANGE) y=v+MAX_CHANGE;
            if (y<v-MAX_CHANGE) y=v-MAX_CHANGE;
            row[j]=(uint8_t)y;
        }
    }
}

static void robot_restore(sstv_decoder_t *d)
{
    // Compare both rows with the original partner. The output buffer is
    // available as scratch until compose() fills it with the RGB565 pair.
    uint8_t *first=d->plane[0], *second=d->plane[3];
    uint8_t *copy=(uint8_t *)d->rgb;
    int width=d->fmt->width;
    memcpy(copy,first,width);
    robot_edges(first,second,width);
    robot_edges(second,copy,width);
}

// Reconstruct pairs with two lines of look-ahead in the existing scan
// buffer. Flush the tail at picture end. Published rows never need replacing.
static void robot_render(sstv_decoder_t *d, bool flush)
{
    float saved=d->origin;
    while ((int)d->info.rows+2<=d->row-(flush?0:2)) {
        int first=d->info.rows;
        float start[2], scale[2];
        int sep[2]={0};
        for (int i=0;i<2;++i) {
            int r=first+i;
            float length;
            robot_fit(d,r,d->row-1,&start[i],&length);
            start[i]-=d->base;
            scale[i]=length/ROBOT_NOMINAL;
            if (!d->sync[r%HISTORY].damaged)
                sep[i]=robot_separator(d,start[i],scale[i]*MS);
        }
        // A complementary pair confirms a phase change. A lone corrupt
        // separator cannot replace both channels with the same component.
        if (sep[0] && sep[1] && sep[0]!=sep[1]) d->swapped=sep[0]==2;
        for (int i=0;i<2;++i) {
            int y=i?3:0, chroma=1+(i^d->swapped);
            if (d->sync[(first+i)%HISTORY].damaged) {
                // Keep the preceding same-parity scan when audio was lost.
                if (!first) {
                    memset(d->plane[y],16,d->fmt->width);
                    memset(d->plane[chroma],128,d->fmt->width);
                }
                continue;
            }
            d->origin=start[i];
            component(d,y,12*scale[i],88*scale[i]);
            component(d,chroma,106*scale[i],44*scale[i]);
        }
        if (robot_detail_ready(d,first,start)) {
            robot_restore(d);
            ++d->clear_pairs;
        }
        compose(d,2);
        event(d,first+2==d->fmt->height?SSTV_COMPLETE:SSTV_RECEIVING,2);
    }
    d->origin=saved;
}

// If the first part of the 9 ms pulse is masked by echoes, check its
// last five milliseconds and porch near the established line clock.
static int robot_tail(const sstv_decoder_t *d, int expected)
{
    int best=10000, found=0;
    for (int edge=expected-2*MS;edge<=expected+2*MS;++edge) {
        if (edge<5*MS || edge+3*MS>d->used) continue;
        int cost=0, sync=0, porch=0;
        for (int j=-5;j<3;++j) {
            int sum=0;
            for (int n=0;n<MS;++n) sum+=d->line[edge+j*MS+n];
            int err=sum/MS-(j<0?1200:1500);
            if (err<0) err=-err;
            if (j<0 && err<135) ++sync;
            if (j>=0 && err<165) ++porch;
            cost+=err;
        }
        if (sync>=4 && porch>=2 && cost<best) {
            best=cost;
            found=edge;
        }
    }
    return found;
}

static void robot_mic_scan(sstv_decoder_t *d)
{
    if (!d->sync_checked) {
        int edge=(int)lroundf(d->origin)+9*MS;
        if (d->used<edge+8*MS) return;
        int found=robot_edge(d,edge);
        if (!found && d->row) found=robot_tail(d,edge);
        if (found) d->missing=0;
        else if (++d->missing>=5) {
#ifdef ESP_PLATFORM
            ESP_LOGW("sstv","Robot 36 mic sync lost at row %d",d->row);
#endif
            robot_render(d,true);
            d->fmt=NULL;
            event(d,SSTV_LOST,0);
            return;
        }
        int at=found ? (d->row ? robot_start(d,found) : found-9*MS) : 0;
        // A stronger reflection can delay the apparent onset. When the
        // two edges imply a pulse shorter than 8 ms, trust the porch.
        if (found && at>found-8*MS) at=found-9*MS;
        robot_observe(d,at,false);
        d->sync_checked=true;
    }
    robot_sync_t *s=&d->sync[d->row%HISTORY];
    float end=d->origin+s->period;
    bool done=d->row+1==d->fmt->height;
    // Wait for the next porch. A dropped block can split the next pulse
    // across the nominal boundary. The final line has no following porch.
    if (d->used<(int)lroundf(end)+(done?0:11*MS)) return;
    int early=done?0:early_robot_start(d,(int)lroundf(end));
    s->damaged=early!=0;
    ++d->row;
    if (!(d->row&1)) robot_render(d,done);
    if (done) {
#ifdef ESP_PLATFORM
        ESP_LOGI("sstv","Robot 36 mic complete, %d timing breaks, last period %.2f samples, %u pairs passed detail check",
                 d->section,(double)s->period,d->clear_pairs);
#endif
        d->fmt=NULL;
        return;
    }
    d->origin=end;
    d->sync_checked=false;
    if (early) {
        d->missing=0;
        robot_observe(d,early,true);
        d->sync_checked=true;
    }
    // Only drop samples already published. Keep a guard for the refit.
    if (!(d->row&1) && d->info.rows) {
        const robot_sync_t *oldest=&d->sync[d->info.rows%HISTORY];
        int drop=(int)oldest->start-d->base-8*MS;
        if (drop>0 && drop<=d->used) {
            d->base+=drop;
            d->origin-=drop;
            d->used-=drop;
            memmove(d->line,d->line+drop,d->used*sizeof(d->line[0]));
        }
    }
}

// Track the trailing edge, even when VIS stop and line sync run together.
// Reject peaks outside a narrow search window and coast over isolated fades.
static void scan(sstv_decoder_t *d, int hz)
{
    const format_t *f = d->fmt;
    if (d->used>=MAX_SCAN) {
        d->fmt=NULL;
        event(d,SSTV_LOST,0);
        return;
    }
    d->line[d->used++] = hz-d->shift;
    if (d->acoustic && f->family==ROBOT36) {
        robot_mic_scan(d);
        return;
    }
    int edge = (int)lroundf(d->origin+f->sync_end_ms*MS);
    const bool robot=f->family==ROBOT36 || f->family==ROBOT72;
    if (!d->sync_checked && d->used==edge+(robot?8:3)*MS) {
        d->sync_checked=true;
        const int half_ms=MS/2;
        int best=100000, found=robot?robot_edge(d,edge):0;
        // Some Scottie encoders omit the extra 9 ms pulse after VIS.
        // A first-line search also covers that earlier in-line sync.
        int early=(f->family==SCOTTIE && !d->row) ? 11 : 2;
        if (!robot) for (int i=edge-early*MS; i<=edge+2*MS; ++i) {
            if (i<2*MS || i+half_ms>d->used) continue;
            // Four half-ms averages distinguish sustained sync from a
            // noisy pixel. The first half-ms after sync is the porch.
            int cost=0;
            for (int start=i-2*MS; start<=i; start+=half_ms) {
                int sum=0;
                for (int j=0;j<half_ms;++j) sum+=d->line[start+j];
                if (start==i && sum<1350*half_ms) { cost=100000; break; }
                int error=sum/half_ms-(start==i?1500:1200);
                cost+=error<0?-error:error;
            }
            if (cost<best) { best=cost; found=i; }
        }
        if (robot?found!=0:best<400) {
            d->origin = found-f->sync_end_ms*MS;
            d->missing=0;
        } else if (++d->missing>=5) {
#ifdef ESP_PLATFORM
            ESP_LOGW("sstv","VIS %u lost at row %d, predicted sync end %d samples",
                     d->info.vis,d->row,edge);
            if (robot) {
                // Tone estimates near the expected edge only, never raw audio.
                int ms[17]={0};
                for (int j=0;j<17;++j) {
                    int start=edge+(j-9)*MS;
                    if (start<0 || start+MS>d->used) continue;
                    for (int k=0;k<MS;++k) ms[j]+=d->line[start+k];
                    ms[j]/=MS;
                }
                ESP_LOGW("sstv","Sync Hz %d %d %d %d %d %d %d %d %d | %d %d %d %d %d %d %d %d",
                         ms[0],ms[1],ms[2],ms[3],ms[4],ms[5],ms[6],ms[7],ms[8],
                         ms[9],ms[10],ms[11],ms[12],ms[13],ms[14],ms[15],ms[16]);
            }
#endif
            d->fmt=NULL;
            event(d,SSTV_LOST,0);
            return;
        }
    }
    float end = d->origin+f->line_ms*MS;
    if (d->used < (int)lroundf(end)) return;
    float c=f->colour_ms;
    int rows=1;
    if (f->family==ROBOT36) {
        int odd=d->row&1;
        component(d,odd?3:0,12,88);
        component(d,odd?2:1,106,c);
        rows=odd?2:0;
    } else if (f->family==ROBOT72) {
        // Each row carries both colour differences after 6 ms gaps.
        component(d,0,12,2*c);
        component(d,1,156,c);
        component(d,2,231,c);
    } else if (f->family==WRAASE) {
        // Contiguous red, green, blue after the half-ms porch.
        for (int i=0; i<3; ++i) component(d,i,f->sync_end_ms+0.5f+i*c,c);
    } else if (f->family==PD) {
        for (int i=0; i<4; ++i) component(d,i,22.08f+i*c,c);
        rows=2;
    } else {
        float gap = f->family==MARTIN ? 0.572f : 1.5f;
        float first = f->family==MARTIN ? 5.434f : 1.5f;
        component(d,1,first,c);
        component(d,2,first+c+gap,c);
        component(d,0,first+2*(c+gap)+(f->family==SCOTTIE?9:0),c);
    }
    compose(d,rows);
    d->row += f->family==PD ? 2 : 1;
    d->origin=end-d->used;
    d->used=0;
    d->sync_checked=false;
    bool done=d->row>=f->height;
    if (rows) event(d,done?SSTV_COMPLETE:SSTV_RECEIVING,rows);
    if (done) d->fmt=NULL;
}

void sstv_decoder_feed(sstv_decoder_t *d, const int16_t *iq, size_t pairs)
{
    for (size_t i=0; i<pairs; ++i) {
        float a=iq[2*i], b=iq[2*i+1];
        if (d->lsb) b=-b;
        unsigned k=d->pos;
        d->re[k]=d->re[k+TAPS]=a*d->co+b*d->si;
        d->im[k]=d->im[k+TAPS]=b*d->co-a*d->si;
        d->pos=(k+1)%TAPS;
        float next=d->co*d->dc-d->si*d->ds;
        d->si=d->co*d->ds+d->si*d->dc;
        d->co=next;
        if (++d->phase%D) continue;
        if (d->phase==1024) {
            float gain=1.5f-0.5f*(d->si*d->si+d->co*d->co);
            d->co*=gain; d->si*=gain; d->phase=0;
        }
        float re=0,im=0;
        for (int j=0; j<TAPS; ++j) {
            re+=d->re[d->pos+j]*d->coeff[j];
            im+=d->im[d->pos+j]*d->coeff[j];
        }
        float x=d->prev_i*re+d->prev_q*im;
        float y=d->prev_i*im-d->prev_q*re;
        d->prev_i=re; d->prev_q=im;
        float hz=(x==0 && y==0)?0:CENTER+atan2f(y,x)*(RATE/6.28318530718f);
        if (d->fmt && d->acoustic && d->fmt->family==ROBOT36)
            robot_level(d,re*re+im*im);
        if (d->fmt) scan(d,(int)lroundf(hz));
        else {
            d->bin_sum+=hz;
            if (++d->bin_n==MS) {
                header_bin(d,d->bin_sum/MS);
                d->bin_n=0;
                d->bin_sum=0;
            }
        }
    }
}
