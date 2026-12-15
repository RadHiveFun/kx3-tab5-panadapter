#include "kx3_port.h"
#if KX3_PORT_RECEIVE_ONLY
#include "sstv_view.h"
#include "sstv/receiver.h"
#include "sstv/album.h"
#include "sstv/preview.h"
#include "sstv/plot.h"
#include "util/format_freq.h"
#include "sstv/microphone.h"
#include "cat/cat.h"
#include <stdio.h>
#include "ui.h"
#include "esp_heap_caps.h"
#include <string.h>

enum { W=SSTV_PREVIEW_WIDTH, H=SSTV_PREVIEW_HEIGHT, BATCH=8, X=54, COL=430, IMAGE_X=558, IMAGE_Y=104,
       MINT=0x54dfc8, WHITE=0xe8f1fb, GRAY=0xa7bcd0, LINE=0x284051 };
_Static_assert(IMAGE_Y-6>=92 && IMAGE_Y+H+6<=624,"SSTV preview bounds");
_Static_assert(SSTV_MAX_WIDTH*BATCH*sizeof(uint16_t)>=SSTV_FFT*sizeof(float),"FFT scratch");
_Static_assert(SSTV_MAX_WIDTH*BATCH*sizeof(uint16_t)>=2*SSTV_PLOT_W,"Plot scratch");
static lv_obj_t *trace, *axis[8], *waiting;
static uint16_t *plot;
static uint32_t trace_dial, trace_at;
static unsigned trace_mode;
static freq_style_t trace_style;
static uint8_t smoothed[SSTV_POINTS];
static lv_obj_t *page, *canvas, *placeholder, *mode, *status, *detail, *progress, *count;
static lv_obj_t *banner, *meter, *level, *source_label;
static uint32_t confirm_time;
static unsigned confirm_pending;
static int last_db;
static lv_timer_t *timer;
static uint16_t *display, *scratch;
static uint32_t frame;
static unsigned shown;

static lv_obj_t *panel(lv_obj_t *parent,int x,int y,int w,int h,int color,int radius)
{
    lv_obj_t *obj=lv_obj_create(parent);
    lv_obj_remove_style_all(obj);
    lv_obj_remove_flag(obj,LV_OBJ_FLAG_SCROLLABLE|LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_pos(obj,x,y);
    lv_obj_set_size(obj,w,h);
    lv_obj_set_style_bg_color(obj,lv_color_hex(color),0);
    lv_obj_set_style_bg_opa(obj,LV_OPA_COVER,0);
    lv_obj_set_style_radius(obj,radius,0);
    return obj;
}

static lv_obj_t *label(int x, int y, const lv_font_t *font, int color, const char *text)
{
    lv_obj_t *obj=lv_label_create(page);
    lv_obj_set_style_text_font(obj,font,0);
    lv_obj_set_style_text_color(obj,lv_color_hex(color),0);
    lv_obj_set_pos(obj,x,y);
    lv_label_set_text(obj,text);
    return obj;
}

// Display a snapshot of the choices. A favourite edited in another browser
// while this menu is open must not change what the operator's tap means.
static lv_obj_t *overlay;
static int deferred_menu=-1;
static lv_obj_t *save_note,*gallery_box,*gallery_content,*gallery_status;
static sstv_gallery_t gallery;
static bool loading;
static sstv_channel_t choices[SSTV_LIST_MAX], selected, current;
static unsigned choice_count;
static uint32_t selected_frame;
enum { CLOSE_MENU=SSTV_LISTS, SAVE_CHANNEL, CONFIRM_TUNE, PICK_CHANNEL,
       LATEST=PICK_CHANNEL+SSTV_LIST_MAX, NEWER, OLDER, PICK_PHOTO };

static void close_menu(void)
{
    deferred_menu=-1;
    if (overlay) lv_obj_delete(overlay);
    overlay=NULL;
    if (gallery_box) {
        sstv_gallery_cancel();
        sstv_gallery_release(&gallery);
        gallery_box=gallery_content=gallery_status=NULL;
        loading=false;
    }
}

static void menu_action(lv_event_t *e);

static lv_obj_t *dialog(int w,int h,const char *title)
{
    close_menu();
    overlay=panel(lv_layer_top(),0,0,1280,720,0x02070c,0);
    lv_obj_set_style_bg_opa(overlay,LV_OPA_70,0);
    lv_obj_add_flag(overlay,LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_event_cb(overlay,menu_action,LV_EVENT_CLICKED,(void *)CLOSE_MENU);
    lv_obj_t *box=panel(overlay,(1280-w)/2,(720-h)/2,w,h,0x102131,18);
    lv_obj_add_flag(box,LV_OBJ_FLAG_CLICKABLE);
    lv_obj_t *text=lv_label_create(box);
    lv_obj_set_pos(text,24,20);
    lv_obj_set_style_text_color(text,lv_color_hex(WHITE),0);
    lv_obj_set_style_text_font(text,&lv_font_montserrat_26,0);
    lv_label_set_text(text,title);
    return box;
}

static lv_obj_t *menu_button(lv_obj_t *box,int x,int y,int w,const char *name,
                        uintptr_t action,bool active)
{
    lv_obj_t *btn=lv_button_create(box);
    lv_obj_set_pos(btn,x,y);
    lv_obj_set_size(btn,w,48);
    lv_obj_set_style_bg_color(btn,lv_color_hex(active?0x165853:0x23394c),0);
    lv_obj_set_style_shadow_width(btn,0,0);
    lv_obj_set_style_radius(btn,9,0);
    lv_obj_add_event_cb(btn,menu_action,LV_EVENT_CLICKED,(void *)action);
    lv_obj_t *text=lv_label_create(btn);
    lv_obj_set_style_text_font(text,&lv_font_montserrat_20,0);
    lv_obj_set_style_text_color(text,lv_color_hex(active?MINT:WHITE),0);
    lv_label_set_text(text,name);
    lv_obj_center(text);
    return btn;
}

static lv_obj_t *album_text(lv_obj_t *parent,int x,int y,const lv_font_t *font,int color,
                            const char *text)
{
    lv_obj_t *o=lv_label_create(parent);
    lv_obj_set_style_text_font(o,font,0);
    lv_obj_set_style_text_color(o,lv_color_hex(color),0);
    lv_obj_set_pos(o,x,y);
    lv_label_set_text(o,text);
    return o;
}

static void gallery_action(uintptr_t action)
{
    if (!gallery_box || loading) return;
    sstv_query_t q={0};
    if (action==NEWER && gallery.count) {
        q.edge=gallery.photos[0].id;
        q.newer=true;
    } else if (action==OLDER && gallery.count) {
        q.edge=gallery.photos[gallery.count-1].id;
    } else if (action>=PICK_PHOTO) {
        unsigned i=action-PICK_PHOTO;
        if (i>=gallery.count) return;
        // Pin this page even if another picture has arrived since it opened.
        q.edge=gallery.photos[0].id+1;
        q.select=gallery.photos[i].id;
    }
    loading=sstv_gallery_request(q);
    lv_label_set_text(gallery_status,loading?"Loading...":"TF storage unavailable");
}

static void show_gallery(void)
{
    gallery_box=dialog(1144,672,"SSTV gallery");
    gallery_status=album_text(gallery_box,240,26,&lv_font_montserrat_18,GRAY,"");
    menu_button(gallery_box,824,12,156,"Refresh",LATEST,false);
    menu_button(gallery_box,994,12,126,"Close",CLOSE_MENU,false);
    gallery_action(LATEST);
}

static void gallery_refresh(void)
{
    sstv_gallery_t next;
    if (!gallery_box || !loading || !sstv_gallery_take(&next)) return;
    loading=false;
    if (next.error && !next.preview && gallery.preview) {
        // A failed refresh should leave the last good picture visible.
        lv_label_set_text(gallery_status,"TF read failed. Tap Refresh.");
        sstv_gallery_release(&next);
        return;
    }
    // The old canvas must be gone before its buffer can be released.
    if (gallery_content) lv_obj_delete(gallery_content);
    sstv_gallery_release(&gallery);
    gallery=next;
    lv_obj_t *body=gallery_content=panel(gallery_box,24,76,1096,576,0x102131,0);
    if (!gallery.count) {
        lv_label_set_text(gallery_status,"");
        lv_obj_t *title=album_text(body,0,0,&lv_font_montserrat_28,WHITE,
            gallery.error?gallery.error:"No pictures saved yet");
        lv_obj_align(title,LV_ALIGN_CENTER,0,-30);
        lv_obj_t *hint=album_text(body,0,0,&lv_font_montserrat_20,GRAY,
            gallery.error?"Check the TF card and tap Refresh.":gallery.total?
            "Tap Refresh to see the latest pictures.":"Completed pictures are saved here automatically.");
        lv_obj_align(hint,LV_ALIGN_CENTER,0,18);
        return;
    }
    lv_label_set_text_fmt(gallery_status,"%u of %u    /    TF card",
                          gallery.first+gallery.selected+1,gallery.total);
    for (unsigned i=0;i<gallery.count;i++) {
        const sstv_photo_t *p=&gallery.photos[i];
        bool active=i==gallery.selected;
        lv_obj_t *item=panel(body,0,i*86,424,76,active?0x164844:0x1b3246,10);
        lv_obj_add_flag(item,LV_OBJ_FLAG_CLICKABLE);
        lv_obj_add_event_cb(item,menu_action,LV_EVENT_CLICKED,(void *)(uintptr_t)(PICK_PHOTO+i));
        if (active) panel(item,0,12,4,52,MINT,2);
        if (gallery.thumb_mask&(1u<<i)) {
            lv_obj_t *thumb=lv_canvas_create(item);
            lv_canvas_set_buffer(thumb,gallery.thumbs+i*SSTV_THUMB_PIXELS,
                                 SSTV_THUMB_W,SSTV_THUMB_H,LV_COLOR_FORMAT_RGB565);
            lv_obj_remove_flag(thumb,LV_OBJ_FLAG_CLICKABLE);
            lv_obj_set_pos(thumb,12,10);
        }
        int inset=gallery.thumbs?98:18;
        album_text(item,inset,10,&lv_font_montserrat_20,active?MINT:WHITE,sstv_format(p->vis).name);
        char line[64];
        if (p->hz && !(p->hz%1000))
            snprintf(line,sizeof(line),"%u.%03u MHz",p->hz/1000000,p->hz%1000000/1000);
        else if (p->hz) snprintf(line,sizeof(line),"%u.%06u MHz",p->hz/1000000,p->hz%1000000);
        else strcpy(line,"Mic test");
        lv_obj_t *source=album_text(item,0,0,&lv_font_montserrat_18,active?MINT:WHITE,line);
        lv_obj_align(source,LV_ALIGN_TOP_RIGHT,-18,11);
        const char *u=p->utc;
        if (u[0]=='0') snprintf(line,sizeof(line),"#%u    /    No UTC",p->id);
        else snprintf(line,sizeof(line),"%.4s-%.2s-%.2s     %.2s:%.2s:%.2s UTC",
                      u,u+4,u+6,u+9,u+11,u+13);
        album_text(item,inset,42,&lv_font_montserrat_18,GRAY,line);
    }
    lv_obj_t *prev=menu_button(body,0,526,206,"Newer",NEWER,false);
    lv_obj_t *older=menu_button(body,218,526,206,"Older",OLDER,false);
    if (!gallery.first) lv_obj_add_state(prev,LV_STATE_DISABLED);
    if (gallery.first+gallery.count==gallery.total) lv_obj_add_state(older,LV_STATE_DISABLED);
    lv_obj_set_style_opa(prev,LV_OPA_40,LV_STATE_DISABLED);
    lv_obj_set_style_opa(older,LV_OPA_40,LV_STATE_DISABLED);

    lv_obj_t *area=panel(body,456,0,W,H,0x061019,6);
    if (gallery.preview) {
        lv_obj_t *picture=lv_canvas_create(area);
        lv_canvas_set_buffer(picture,gallery.preview,W,H,LV_COLOR_FORMAT_RGB565);
    } else {
        lv_obj_t *msg=album_text(area,0,0,&lv_font_montserrat_22,WHITE,gallery.error);
        lv_obj_center(msg);
    }
    const sstv_photo_t *p=&gallery.photos[gallery.selected];
    sstv_info_t f=sstv_format(p->vis);
    album_text(body,456,538,&lv_font_montserrat_22,MINT,f.name);
    lv_obj_t *size=album_text(body,0,0,&lv_font_montserrat_18,GRAY,"");
    lv_label_set_text_fmt(size,"%u x %u px     /     VIS %u     /     #%u",f.width,f.height,p->vis,p->id);
    lv_obj_align(size,LV_ALIGN_TOP_RIGHT,0,541);
}

static void show_group(unsigned group)
{
    static const char *tabs[]={"Presets","Favourites","Normal bands"};
    lv_obj_t *box=dialog(824,656,"SSTV frequencies");
    menu_button(box,676,12,124,"Close",CLOSE_MENU,false);
    for (unsigned i=0;i<SSTV_LISTS;i++)
        menu_button(box,24+i*262,74,252,tabs[i],i,i==group);
    choice_count=sstv_channels(group,choices);
    current=(sstv_channel_t){cat_get_frequency(),sstv_radio_mode(),0};
    char text[80];
    for (unsigned i=0;i<choice_count;i++) {
        sstv_channel_t c=choices[i];
        snprintf(text,sizeof(text),"%u m     %u.%06u MHz     %s",c.band,
                 (unsigned)(c.hz/1000000),(unsigned)(c.hz%1000000),sstv_mode_name(c.mode));
        menu_button(box,24+i%2*394,140+i/2*55,382,text,PICK_CHANNEL+i,
                    c.hz==current.hz && c.mode==current.mode);
    }
    if (!choice_count) {
        lv_obj_t *info=lv_label_create(box);
        lv_obj_set_style_text_font(info,&lv_font_montserrat_20,0);
        lv_obj_set_style_text_color(info,lv_color_hex(GRAY),0);
        lv_label_set_text(info,group==SSTV_FAVOURITES?
            "Save the current dial and mode to add a favourite.":"Waiting for KX3 bands");
        lv_obj_center(info);
    }
    if (current.mode && current.hz) {
        snprintf(text,sizeof(text),"Save %u.%06u MHz %s as favourite for this band",
                 (unsigned)(current.hz/1000000),(unsigned)(current.hz%1000000),
                 sstv_mode_name(current.mode));
        menu_button(box,24,588,776,text,SAVE_CHANNEL,false);
    }
}

void sstv_view_frequencies(void)
{
    if (page && !sstv_mic_active()) show_group(SSTV_PRESETS);
}

void sstv_view_tune(uint32_t hz,unsigned target_mode)
{
    if (!page || sstv_mic_active() || overlay) return;
    if (!target_mode) target_mode=sstv_manual_mode(hz);
    sstv_status_t s;
    sstv_rx_read(&s,0,0,NULL,0);
    selected=(sstv_channel_t){hz,target_mode,0};
    selected_frame=s.frame;
    const char *error=sstv_rx_tune(selected,s.frame,false);
    if (!error) return;
    if (!s.receiving || strcmp(error,SSTV_CONFIRM_STOP)) { ui_toast(error); return; }
    char title[96];
    snprintf(title,sizeof(title),"Stop this picture at %u of %u rows?",
             (unsigned)s.picture.rows,(unsigned)s.picture.height);
    lv_obj_t *box=dialog(688,160,title);
    menu_button(box,24,86,264,"Keep receiving",CLOSE_MENU,false);
    snprintf(title,sizeof(title),"Tune to %u.%06u MHz %s",(unsigned)(hz/1000000),
             (unsigned)(hz%1000000),sstv_mode_name(target_mode));
    menu_button(box,300,86,364,title,CONFIRM_TUNE,true);
}

static void menu_action(lv_event_t *e)
{
    uintptr_t action=(uintptr_t)lv_event_get_user_data(e);
    if (deferred_menu>=0) return;
    if (action>=LATEST) { gallery_action(action); return; }
    // LVGL still inspects the clicked object after its event handler returns.
    // Close or replace the dialog only once that dispatch has finished.
    deferred_menu=(int)action;
    if (timer) lv_timer_ready(timer);
}

static void finish_menu_action(unsigned action)
{
    close_menu();
    if (!page || sstv_mic_active()) return;
    if (action<SSTV_LISTS) show_group(action);
    else if (action==SAVE_CHANNEL) {
        const char *error=sstv_save_channel(current.hz,current.mode);
        ui_toast(error?error:"SSTV favourite saved");
    } else if (action==CONFIRM_TUNE) {
        const char *error=sstv_rx_tune(selected,selected_frame,true);
        if (error) ui_toast(error);
    } else if (action>=PICK_CHANNEL && action-PICK_CHANNEL<choice_count) {
        sstv_channel_t c=choices[action-PICK_CHANNEL];
        sstv_view_tune(c.hz,c.mode);
    }
}

enum { CLEAR_IMAGE, PANADAPTER, SWITCH_SOURCE, FREQUENCIES, GALLERY };

static const char *source_text(void)
{
    return sstv_mic_active()?"Return to KX3":"Mic test";
}

static void click(lv_event_t *e)
{
    uintptr_t action=(uintptr_t)lv_event_get_user_data(e);
    if (action==SWITCH_SOURCE) {
        if (sstv_album_saving()) { ui_toast("Wait for the picture to finish saving."); return; }
        unsigned pending=sstv_album_pending();
        if (!confirm_time || lv_tick_elaps(confirm_time)>6000 || pending>confirm_pending) {
            confirm_pending=pending;
            confirm_time=lv_tick_get();
            lv_label_set_text(source_label,"Restart?");
            ui_toast(pending?"Restart discards queued pictures. Tap again to confirm.":
                             "Tap again to restart. Save any picture first.");
        } else {
            confirm_time=0;
            lv_label_set_text(source_label,source_text());
            if (!sstv_mic_restart()) ui_toast("Unable to restart. Check RX and try again.");
        }
        return;
    }
    confirm_time=0;
    lv_label_set_text(source_label,source_text());
    if (action==CLEAR_IMAGE) sstv_rx_clear();
    else if (action==GALLERY) show_gallery();
    else if (action==FREQUENCIES) sstv_view_frequencies();
    else ui_request_base_mode_m(UI_MODE_PANADAPTER);
}

static void button(int x, int w, const char *title, uintptr_t action)
{
    lv_obj_t *btn=lv_button_create(page);
    bool first=action==FREQUENCIES || action==GALLERY;
    lv_obj_set_pos(btn,x,first?464:528);
    lv_obj_set_size(btn,w,54);
    lv_obj_set_style_bg_color(btn,lv_color_hex(action==SWITCH_SOURCE?0x165853:0x23394c),0);
    lv_obj_set_style_radius(btn,10,0);
    lv_obj_set_style_shadow_width(btn,0,0);
    lv_obj_add_event_cb(btn,click,LV_EVENT_CLICKED,(void *)action);
    lv_obj_t *t=lv_label_create(btn);
    if (action==SWITCH_SOURCE) source_label=t;
    lv_label_set_text(t,title);
    lv_obj_set_style_text_font(t,&lv_font_montserrat_20,0);
    lv_obj_set_style_text_color(t,lv_color_hex(WHITE),0);
    lv_obj_center(t);
}

static void make_spectrum(void)
{
    bool mic=sstv_mic_active();
    trace=lv_canvas_create(page);
    lv_canvas_set_buffer(trace,plot,SSTV_PLOT_W,SSTV_PLOT_H,LV_COLOR_FORMAT_RGB565);
    lv_obj_set_pos(trace,0,0);
    panel(page,0,91,SSTV_PLOT_W,1,LINE,0);
    for (int i=0;i<(mic?8:5);i++) {
        int x=(i+1)*SSTV_PLOT_W/(mic?9:6);
        axis[i]=label(x-70,67,&lv_font_montserrat_18,(!mic && i==2)?0xffb947:GRAY,"");
        lv_obj_set_width(axis[i],140);
        lv_obj_set_style_text_align(axis[i],LV_TEXT_ALIGN_CENTER,0);
        if (mic) lv_label_set_text_fmt(axis[i],"%d Hz",(i+1)*500);
    }
    waiting=label(0,21,&lv_font_montserrat_18,GRAY,mic?"Waiting for mic audio":"Waiting for KX3 I/Q");
    lv_obj_set_width(waiting,SSTV_PLOT_W);
    lv_obj_set_style_text_align(waiting,LV_TEXT_ALIGN_CENTER,0);
    trace_dial=trace_mode=trace_at=0;
}

// The row scratch is idle until sstv_rx_read below. No additional radio FFT,
// waterfall, or full-screen redraw. The plot is deliberately display-only.
static void refresh_spectrum(void)
{
    if (overlay || ui_any_overlay_active() || ui_get_server_mode()) return;
    bool mic=sstv_mic_active();
    uint8_t levels[SSTV_POINTS];
    unsigned side=0;
    uint32_t dial=0;
    bool ready=mic ? sstv_mic_spectrum(levels,(float *)scratch)
                   : sstv_radio_spectrum((float *)scratch,levels,&dial,&side);
    if (!ready) {
        if (trace_at && ((!mic && trace_dial!=cat_get_frequency()) || lv_tick_elaps(trace_at)>500)) {
            trace_at=trace_dial=0;
            memset(plot,0,SSTV_PLOT_W*SSTV_PLOT_H*sizeof(*plot));
            lv_obj_invalidate(trace);
            lv_obj_clear_flag(waiting,LV_OBJ_FLAG_HIDDEN);
            if (!mic) for (int i=0;i<5;i++) lv_label_set_text(axis[i],"");
        }
        return;
    }
    bool reset=!trace_at || trace_mode!=side || dial!=trace_dial || lv_tick_elaps(trace_at)>500;
    if (!trace_at) lv_obj_add_flag(waiting,LV_OBJ_FLAG_HIDDEN);
    if (!mic && (dial!=trace_dial || trace_style!=g_freq_style)) {
        trace_style=g_freq_style;
        for (int i=0;i<5;i++) {
            char hz[16];
            format_freq_hz(dial+(i-2)*2000,trace_style,hz,sizeof(hz));
            lv_label_set_text(axis[i],hz);
        }
    }
    trace_at=lv_tick_get();
    trace_dial=dial;
    trace_mode=side;
    for (int i=0;i<(mic?SSTV_MIC_POINTS:SSTV_POINTS);i++)
        smoothed[i]=reset ? levels[i] : (3*levels[i]+2*smoothed[i]+2)/5;
    sstv_plot(plot,smoothed,side,mic,(uint8_t *)scratch);
    lv_obj_invalidate(trace);
}

static void refresh(lv_timer_t *unused)
{
    (void)unused;
    if (deferred_menu>=0) finish_menu_action((unsigned)deferred_menu);
    gallery_refresh();
    refresh_spectrum();
    if (confirm_time && lv_tick_elaps(confirm_time)>6000) {
        lv_label_set_text(source_label,source_text());
        confirm_time=0;
    }
    if (banner) {
        int db=sstv_mic_peak_dbfs();
        if (db!=last_db) {
            last_db=db;
            lv_bar_set_value(meter,db,LV_ANIM_OFF);
            lv_obj_set_style_bg_color(meter,lv_color_hex(db>=-1?0xff725d:MINT),LV_PART_INDICATOR);
            if (db<=-84) lv_label_set_text(level,"No mic signal");
            else if (db>=-1) lv_label_set_text(level,"Too loud");
            else lv_label_set_text_fmt(level,"%d dBFS",db);
        }
    }
    sstv_status_t s;
    unsigned n=sstv_rx_read(&s,frame,shown,scratch,BATCH);
    const sstv_info_t *p=&s.picture;
    const char *save=sstv_album_status(p->state==SSTV_COMPLETE);
    if (strcmp(lv_label_get_text(save_note),save)) lv_label_set_text(save_note,save);
    if (strcmp(lv_label_get_text(status),s.message)) {
        lv_label_set_text(status,s.message);
    }
    if (frame!=s.frame) {
        frame=s.frame;
        shown=0;
        memset(display,0,W*H*2);
        lv_obj_invalidate(canvas);
        lv_bar_set_value(progress,0,LV_ANIM_OFF);
        if (p->height) {
            lv_label_set_text(mode,p->name);
            lv_label_set_text_fmt(detail,"%u x %u     VIS %u     %+d Hz",p->width,p->height,p->vis,p->offset_hz);
            lv_label_set_text_fmt(count,"0 / %u rows",p->height);
            lv_obj_add_flag(placeholder,LV_OBJ_FLAG_HIDDEN);
        } else {
            lv_label_set_text(mode,"Automatic detection");
            lv_label_set_text(detail,"Robot 36 / 72     Martin M1 / M2\n"
                                     "Scottie S1 / S2 / DX     Wraase SC2-180\n"
                                     "PD 50 / 90 / 120 / 160 / 180 / 240 / 290");
            lv_label_set_text(count,"");
            lv_obj_clear_flag(placeholder,LV_OBJ_FLAG_HIDDEN);
        }
    }
    if (!n) return;
    unsigned top=0;
    unsigned painted=sstv_preview_rows(display,scratch,p->width,p->height,shown,n,&top);
    shown+=n;
    lv_bar_set_value(progress,shown*1000/p->height,LV_ANIM_OFF);
    lv_label_set_text_fmt(count,"%u / %u rows",shown,p->height);
    if (!painted) return;
    lv_area_t area;
    lv_obj_get_coords(canvas,&area);
    area.y1+=top;
    area.y2=area.y1+painted-1;
    lv_obj_invalidate_area(canvas,&area);
}

bool sstv_view_visible(void) { return page!=NULL; }

void sstv_view_hide(void)
{
    close_menu();
    if (timer) lv_timer_delete(timer);
    timer=NULL;
    if (page) lv_obj_delete(page);
    if (banner) lv_obj_delete(banner);
    banner=NULL;
    page=NULL;
    heap_caps_free(display);
    heap_caps_free(scratch);
    heap_caps_free(plot);
    display=scratch=plot=NULL;
    sstv_rx_close();
}

bool sstv_view_show(void)
{
    if (page) return true;
    const unsigned caps=MALLOC_CAP_SPIRAM|MALLOC_CAP_8BIT;
    display=heap_caps_calloc(W*H,sizeof(*display),caps);
    scratch=heap_caps_malloc(SSTV_MAX_WIDTH*BATCH*sizeof(*scratch),caps);
    plot=heap_caps_calloc(SSTV_PLOT_W*SSTV_PLOT_H,sizeof(*plot),caps);
    if (!display || !scratch || !plot || !sstv_rx_open()) {
        sstv_view_hide();
        return false;
    }
    page=panel(lv_screen_active(),0,60,1280,624,0x0b151f,0);
    lv_obj_add_flag(page,LV_OBJ_FLAG_CLICKABLE);
    make_spectrum();
    label(X,107,&lv_font_montserrat_48,WHITE,"SSTV");
    lv_obj_t *badge=panel(page,X+COL-116,119,116,35,0x123c3f,9);
    lv_obj_t *rx=label(0,0,&lv_font_montserrat_18,MINT,"RX ONLY");
    lv_obj_align_to(rx,badge,LV_ALIGN_CENTER,0,0);
    panel(page,X,175,COL,2,LINE,0);
    label(X,194,&lv_font_montserrat_18,GRAY,"RECEIVER");
    status=label(X,222,&lv_font_montserrat_28,MINT,"");
    progress=lv_bar_create(page);
    lv_obj_set_pos(progress,X,270);
    lv_obj_set_size(progress,COL,8);
    lv_obj_set_style_bg_color(progress,lv_color_hex(LINE),0);
    lv_obj_set_style_bg_opa(progress,LV_OPA_COVER,0);
    lv_obj_set_style_bg_color(progress,lv_color_hex(MINT),LV_PART_INDICATOR);
    lv_bar_set_range(progress,0,1000);
    count=label(X,194,&lv_font_montserrat_18,WHITE,"");
    lv_obj_set_width(count,COL);
    lv_obj_set_style_text_align(count,LV_TEXT_ALIGN_RIGHT,0);
    label(X,299,&lv_font_montserrat_18,GRAY,"IMAGE FORMAT");
    mode=label(X,326,&lv_font_montserrat_26,WHITE,"");
    detail=label(X,362,&lv_font_montserrat_18,GRAY,"");
    lv_obj_set_style_text_line_space(detail,3,0);
    panel(page,X,450,COL,2,LINE,0);
    confirm_time=0;
    save_note=label(X,593,&lv_font_montserrat_18,GRAY,"");
    button(X+254,COL-254,"Gallery",GALLERY);
    if (sstv_mic_active()) {
        label(X,480,&lv_font_montserrat_18,GRAY,"Play audio near the mic");
        button(X,150,"Clear",CLEAR_IMAGE);
        button(X+164,COL-164,source_text(),SWITCH_SOURCE);
        banner=panel(lv_screen_active(),0,0,1280,60,0x122b36,0);
        lv_obj_add_flag(banner,LV_OBJ_FLAG_CLICKABLE);
        lv_obj_t *name=label(0,0,&lv_font_montserrat_24,MINT,"Internal mic");
        lv_obj_set_parent(name,banner);
        lv_obj_align(name,LV_ALIGN_LEFT_MID,X,0);
        meter=lv_bar_create(banner);
        lv_obj_set_size(meter,360,14);
        lv_obj_align(meter,LV_ALIGN_LEFT_MID,264,0);
        lv_bar_set_range(meter,-60,0);
        level=label(0,0,&lv_font_montserrat_22,WHITE,"");
        lv_obj_set_parent(level,banner);
        lv_obj_align(level,LV_ALIGN_LEFT_MID,649,0);
        last_db=1;
        lv_obj_t *note=label(0,0,&lv_font_montserrat_20,GRAY,"KX3 input paused");
        lv_obj_set_parent(note,banner);
        lv_obj_align(note,LV_ALIGN_RIGHT_MID,-X,0);
    } else {
        button(X,243,"SSTV frequencies",FREQUENCIES);
        button(X,99,"Clear",CLEAR_IMAGE);
        button(X+110,133,source_text(),SWITCH_SOURCE);
        button(X+254,COL-254,"Panadapter",PANADAPTER);
    }

    // Fit each format inside the preview without cropping its edges.
    panel(page,IMAGE_X-6,IMAGE_Y-6,W+12,H+12,LINE,11);
    panel(page,IMAGE_X-4,IMAGE_Y-4,W+8,H+8,0x061019,9);
    canvas=lv_canvas_create(page);
    lv_canvas_set_buffer(canvas,display,W,H,LV_COLOR_FORMAT_RGB565);
    lv_obj_set_pos(canvas,IMAGE_X,IMAGE_Y);
    placeholder=panel(page,IMAGE_X,IMAGE_Y,W,H,0x0d1c29,5);
    // A small scan-line symbol is visible only until a picture starts.
    panel(placeholder,W/2-42,157,84,60,0x447084,7);
    panel(placeholder,W/2-39,160,78,54,0x0d1c29,5);
    panel(placeholder,W/2-28,172,56,3,0x447084,1);
    panel(placeholder,W/2-28,181,56,3,0x447084,1);
    panel(placeholder,W/2-51,191,102,4,MINT,2);
    lv_obj_t *title=label(0,0,&lv_font_montserrat_28,WHITE,"Waiting for a picture");
    lv_obj_set_parent(title,placeholder);
    lv_obj_align(title,LV_ALIGN_TOP_MID,0,244);
    lv_obj_t *hint=label(0,0,&lv_font_montserrat_20,GRAY,"Reception starts at the next VIS header.");
    lv_obj_set_parent(hint,placeholder);
    lv_obj_align(hint,LV_ALIGN_TOP_MID,0,294);
    frame=shown=0;
    timer=lv_timer_create(refresh,150,NULL);
    if (!timer) { sstv_view_hide(); return false; }
    refresh(NULL);
    return true;
}
#endif
