#include "pictures.h"
#include "preview.h"
#include "storage/sd_io_buf.h"
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <strings.h>
#include <sys/stat.h>
#include <unistd.h>

// BMP readers use bfOffBits to skip the gap after the channel masks. Store a
// thumbnail there so a gallery row needs one small read and no sidecar file.
// Both header and native top-down RGB565 rows start on sector boundaries.
enum { PREFIX=128, HEADER=PREFIX+2*SSTV_THUMB_PIXELS, ROWS=8, PATH_BYTES=128,
       MAX_ID=99999999 };
_Static_assert(HEADER%512==0,"BMP payload must be sector aligned");

static void put32(uint8_t *p,uint32_t x)
{
    for (unsigned i=0;i<4;i++) p[i]=(uint8_t)(x>>(8*i));
}

static void header(uint8_t *p,unsigned w,unsigned h)
{
    memset(p,0,PREFIX);
    p[0]='B'; p[1]='M';
    put32(p+2,HEADER+2*w*h);
    put32(p+10,HEADER);
    put32(p+14,40);             // BITMAPINFOHEADER
    put32(p+18,w);
    put32(p+22,0u-h);           // negative height means top down
    p[26]=1; p[28]=16;
    put32(p+30,3);              // BI_BITFIELDS
    put32(p+34,2*w*h);
    put32(p+54,0xf800);
    put32(p+58,0x07e0);
    put32(p+62,0x001f);
    memcpy(p+66,"SSTV1",5);
}

// Average each source rectangle once. Preserve aspect ratio and leave a
// small black border on the short dimension for formats such as Robot 36.
static void make_thumbnail(uint16_t *dst,const uint16_t *src,unsigned w,unsigned h)
{
    unsigned dw=SSTV_THUMB_W,dh=SSTV_THUMB_H;
    if (w*dh>h*dw) dh=(h*dw+w/2)/w;
    else dw=(w*dh+h/2)/h;
    memset(dst,0,SSTV_THUMB_PIXELS*2);
    dst+=((SSTV_THUMB_H-dh)/2)*SSTV_THUMB_W+(SSTV_THUMB_W-dw)/2;
    for (unsigned y=0;y<dh;y++) {
        unsigned y0=y*h/dh,y1=(y+1)*h/dh;
        for (unsigned x=0;x<dw;x++) {
            unsigned x0=x*w/dw,x1=(x+1)*w/dw;
            unsigned n=(x1-x0)*(y1-y0),r=n/2,g=n/2,b=n/2;
            for (unsigned j=y0;j<y1;j++) for (unsigned i=x0;i<x1;i++) {
                unsigned c=src[j*w+i];
                r+=c>>11; g+=(c>>5)&63; b+=c&31;
            }
            dst[y*SSTV_THUMB_W+x]=(r/n<<11)|(g/n<<5)|(b/n);
        }
    }
}

static bool path_for(char *path,const char *dir,const sstv_photo_t *photo)
{
    int len=snprintf(path,PATH_BYTES,"%s/S%08u-%s-%08u-%03u.bmp",
                     dir,photo->id,photo->utc,photo->hz,photo->vis);
    return len>0 && len<PATH_BYTES;
}

// Only accept our own filenames. Never use a name from the card as a path.
static bool parse(const char *name,sstv_photo_t *p)
{
    if (strlen(name)!=42 || name[0]!='S' || strcasecmp(name+38,".bmp")) return false;
    for (int i=1;i<38;i++) {
        if (i==9 || i==18 || i==25 || i==34) {
            if (name[i]!='-') return false;
        } else if (name[i]<'0' || name[i]>'9') return false;
    }
    p->id=strtoul(name+1,NULL,10);
    p->hz=strtoul(name+26,NULL,10);
    p->vis=strtoul(name+35,NULL,10);
    memcpy(p->utc,name+10,15);
    p->utc[15]=0;
    return p->id && sstv_format(p->vis).name;
}

// Keep just the nearest page on the requested side of the cursor. Neither
// memory use nor recency depends on FAT directory order or a synced clock.
bool sstv_picture_list(const char *dir,sstv_query_t q,sstv_gallery_t *page)
{
    *page=(sstv_gallery_t){0};
    DIR *d=opendir(dir);
    if (!d) return errno==ENOENT;
    unsigned skipped=0;
    for (;;) {
        errno=0;
        struct dirent *entry=readdir(d);
        if (!entry) break;
        sstv_photo_t p;
        if (entry->d_type==DT_DIR || !parse(entry->d_name,&p)) continue;
        page->total++;
        if (q.edge && (q.newer?p.id<=q.edge:p.id>=q.edge)) {
            skipped++;
            continue;
        }
        unsigned i=0;
        while (i<page->count && page->photos[i].id>p.id) i++;
        if (page->count==SSTV_PER_PAGE) {
            if (q.newer) {
                if (!i) continue;
                memmove(page->photos,page->photos+1,(--i)*sizeof(p));
                page->photos[i]=p;
                continue;
            }
            if (i==SSTV_PER_PAGE) continue;
        } else page->count++;
        memmove(page->photos+i+1,page->photos+i,(page->count-i-1)*sizeof(p));
        page->photos[i]=p;
    }
    bool ok=errno==0;
    if (closedir(d) || !ok) return false;
    page->first=q.newer?page->total-skipped-page->count:skipped;
    for (unsigned i=0;i<page->count;i++)
        if (page->photos[i].id==q.select) page->selected=i;
    return true;
}

bool sstv_picture_write(const char *dir,unsigned vis,unsigned hz,time_t utc,
                        const uint16_t *pixels)
{
    sstv_info_t f=sstv_format(vis);
    if (!pixels || !f.name || hz>99999999) return false;
    if (mkdir(dir,0777) && errno!=EEXIST) return false;
    sstv_gallery_t latest;
    if (!sstv_picture_list(dir,(sstv_query_t){0},&latest)) return false;
    sstv_photo_t photo={.vis=vis,.hz=hz,.id=latest.photos[0].id};
    struct tm t;
    if (!gmtime_r(&utc,&t) || t.tm_year<120 || t.tm_year>199 ||
        strftime(photo.utc,sizeof(photo.utc),"%Y%m%d-%H%M%S",&t)!=15)
        strcpy(photo.utc,"00000000-000000");

    char final[PATH_BYTES],tmp[PATH_BYTES];
    int fd;
    do {
        if (++photo.id>MAX_ID || !path_for(final,dir,&photo)) return false;
        struct stat st;
        if (!stat(final,&st)) { fd=-1; errno=EEXIST; continue; }
        if (errno!=ENOENT) return false;
        strcpy(tmp,final);
        strcpy(tmp+strlen(tmp)-3,"tmp");
        fd=open(tmp,O_CREAT|O_EXCL|O_WRONLY,0666);
    } while (fd<0 && errno==EEXIST);
    if (fd<0) return false;

    uint8_t *buf=sd_io_buf_alloc(HEADER);
    bool ok=buf!=NULL;
    if (ok) {
        header(buf,f.width,f.height);
        make_thumbnail((uint16_t *)(buf+PREFIX),pixels,f.width,f.height);
        ok=write(fd,buf,HEADER)==HEADER;
        sd_io_buf_free(buf);
    }
    size_t bytes=2*f.width*f.height;
    for (size_t pos=0;ok && pos<bytes;) {
        size_t n=bytes-pos>32768 ? 32768 : bytes-pos;
        ok=write(fd,(const uint8_t *)pixels+pos,n)==(ssize_t)n;
        pos+=n;
    }
    if (ok) ok=fsync(fd)==0;
    if (close(fd)) ok=false;
    if (ok && !rename(tmp,final)) return true;
    unlink(tmp);
    return false;
}

bool sstv_picture_read(const char *dir,const sstv_photo_t *photo,
                       uint16_t *preview,uint16_t *thumbnail)
{
    sstv_info_t f=sstv_format(photo->vis);
    char path[PATH_BYTES];
    struct stat st;
    if ((!preview && !thumbnail) || !f.name || !path_for(path,dir,photo) || stat(path,&st) ||
        !S_ISREG(st.st_mode) || st.st_size!=(off_t)(HEADER+2*f.width*f.height)) return false;
    int fd=open(path,O_RDONLY);
    if (fd<0) return false;
    size_t block=preview?ROWS*f.width*2:0;
    uint8_t *buf=sd_io_buf_alloc(block>HEADER?block:HEADER);
    uint8_t expected[PREFIX];
    header(expected,f.width,f.height);
    bool ok=buf && read(fd,buf,HEADER)==HEADER && !memcmp(buf,expected,PREFIX);
    if (ok && thumbnail) memcpy(thumbnail,buf+PREFIX,HEADER-PREFIX);
    if (ok && preview) memset(preview,0,2*SSTV_PREVIEW_WIDTH*SSTV_PREVIEW_HEIGHT);
    for (unsigned y=0;ok && preview && y<f.height;y+=ROWS) {
        unsigned top;
        unsigned n=f.height-y<ROWS?f.height-y:ROWS;
        size_t size=n*f.width*2;
        ok=read(fd,buf,size)==(ssize_t)size &&
           sstv_preview_rows(preview,(const uint16_t *)buf,f.width,f.height,y,n,&top)>0;
    }
    sd_io_buf_free(buf);
    return close(fd)==0 && ok;
}
