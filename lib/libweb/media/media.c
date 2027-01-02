/* A player for the page: what is asked for, its clock and its state.
 * Interface: media.h. */
#include "inside.h"
#include <libavutil/display.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

#define SOUND_JUMP 80000 /* the clock is set, not only pulled, to the sound */
#define EARLY 3000 /* a picture due this soon is shown now */
#define STACK (1024*1024) /* the decoders want it */
#define PIECE_BYTES (160u<<20)
static int64_t now_us(void){struct timespec t;clock_gettime(CLOCK_MONOTONIC,&t);return (int64_t)t.tv_sec*1000000+t.tv_nsec/1000;}
void media_wait(web_media_t *m,int ms){
    if(ms<=0){WAIT(m);return;}
    struct timespec t;clock_gettime(CLOCK_MONOTONIC,&t);t.tv_nsec+=ms*1000000L;t.tv_sec+=t.tv_nsec/1000000000;t.tv_nsec%=1000000000;pthread_cond_timedwait(&m->cond,&m->lock,&t);
}
void media_fail(web_media_t *m,int error,const char *text){if(!m->error){m->error=error;snprintf(m->message,sizeof(m->message),"%s",text);}media_changed(m);}
/* ---- the clock ---- */
int64_t media_clock(web_media_t *m){
    if(!m->running)return m->clock;
    int64_t now=now_us(),time=m->clock+(int64_t)((double)(now-m->clock_at)*m->speed);
    if(m->stream&&m->sound_seek==m->seek&&!m->track[SOUND].done){ /* the device counts in blocks: between them the usual clock goes on and is pulled to the sound */
        int64_t left=(int64_t)audio_stream_written(m->stream)-(int64_t)audio_stream_played(m->stream);if(left<0)left=0;
        int64_t heard=m->written_time-(int64_t)((double)left*1e6*m->speed/SOUND_RATE),off=heard-time;
        time=llabs(off)>SOUND_JUMP?heard:time+off/16;m->clock=time;m->clock_at=now;
    }
    return time;
}
void media_clock_set(web_media_t *m){m->clock=media_clock(m);m->clock_at=now_us();}
static int64_t last_end(const web_media_t *m){int64_t e=0;for(int i=0;i<KINDS;i++){const track_t *t=&m->track[i];if(t->used&&t->count&&t->v[t->count-1].end>e)e=t->v[t->count-1].end;}return e;}
void media_update(web_media_t *m){
    int ready=m->opened?WEB_MEDIA_METADATA:WEB_MEDIA_NOTHING,any=0,have=1,done=1,starved=0;int64_t ahead=INT64_MAX;
    if(m->opened&&!m->error){
        int64_t now=media_clock(m);
        for(int i=0;i<KINDS;i++){
            const track_t *t=&m->track[i];if(!t->used||t->failed)continue;
            any=1;int old=t->seek!=m->seek;if(old||!(t->ready||t->done))have=0;
            if(old||!t->done)done=0;
            if(!old&&t->starved&&!m->finished&&(i==PICTURE?m->queued==0:!m->stream||audio_stream_played(m->stream)>=audio_stream_written(m->stream)))starved=1;
            int64_t to=old||!t->placed?now:track_ahead(t,now);if(!t->done&&to-now<ahead)ahead=to-now;
        }
        if(any&&have){
            ready=WEB_MEDIA_CURRENT;int all=m->finished;
            if(!starved&&(all||ahead>(m->ready<WEB_MEDIA_FUTURE?600000:0)))ready=all||ahead>3000000?WEB_MEDIA_ENOUGH:WEB_MEDIA_FUTURE;
            if(m->seeking)m->seeking=0;
        }
        if(any&&done&&have&&!m->ended&&m->finished&&!m->seeking){int64_t end=last_end(m);media_clock_set(m);m->ended=1;if(m->duration<0||m->duration==INT64_MAX||(!m->pieces&&llabs(m->duration-end)<1000000))m->duration=m->duration<0||m->duration==INT64_MAX?end:m->duration;m->clock=m->duration;}
    }
    m->ready=ready;int run=!m->paused&&!m->ended&&!m->seeking&&!m->error&&m->speed>0&&ready>=WEB_MEDIA_FUTURE;
    if(run!=m->running){media_clock_set(m);m->running=run;}
}
void media_changed(web_media_t *m){media_update(m);pthread_cond_broadcast(&m->cond);if(!m->quit)m->from.told(m->from.ctx);}
/* ---- what is asked for ---- */
static int start(pthread_t *t,void *(*fn)(void *),void *x){pthread_attr_t a;pthread_attr_init(&a);pthread_attr_setstacksize(&a,STACK);int bad=pthread_create(t,&a,fn,x);pthread_attr_destroy(&a);return !bad;}
static web_media_t *m_open(const web_media_source_t *from){
    web_media_t *m=calloc(1,sizeof(*m));if(!m)return NULL;
    av_log_set_level(AV_LOG_QUIET);pthread_mutex_init(&m->lock,NULL);pthread_condattr_t c;pthread_condattr_init(&c);pthread_condattr_setclock(&c,CLOCK_MONOTONIC);pthread_cond_init(&m->cond,&c);pthread_condattr_destroy(&c);
    m->from=*from;m->pieces=!from->read;m->paused=1;m->speed=m->volume=1;m->duration=-1;m->shown=-1;m->seek=1;
    if(!m->pieces){part_t *k=&m->part[0];k->m=m;k->used=start(&k->thread,demux_file,k);}
    for(int i=0;i<KINDS;i++)m->decoding[i]=start(&m->thread[i],i==PICTURE?decode_pictures:decode_sound,m);
    return m;
}
static void part_end(part_t *k){for(piece_t *p=k->in,*n;p;p=n){n=p->next;free(p);}free(k->init);memset(k,0,sizeof(*k));}
static void m_close(web_media_t *m){
    if(!m)return;
    LOCK(m);__atomic_store_n(&m->quit,1,__ATOMIC_RELAXED);pthread_cond_broadcast(&m->cond);UNLOCK(m);if(m->from.stop)m->from.stop(m->from.ctx);
    for(int i=0;i<PARTS;i++)if(m->part[i].used){pthread_join(m->part[i].thread,NULL);part_end(&m->part[i]);}
    for(int i=0;i<KINDS;i++)if(m->decoding[i])pthread_join(m->thread[i],NULL);
    for(int i=0;i<KINDS;i++)track_free(&m->track[i]);
    for(int i=0;i<SLOTS;i++)av_free(m->slot[i].px);
    pthread_mutex_destroy(&m->lock);pthread_cond_destroy(&m->cond);free(m);
}
static double seconds(int64_t t){return t<0?NAN:t==INT64_MAX?INFINITY:(double)t/1e6;}
static int64_t micros(double s){return isnan(s)?-1:s>9e12?INT64_MAX:s<-9e12?-INT64_MAX:(int64_t)llround(s*1e6);}
static void m_state(web_media_t *m,web_media_state_t *o){
    LOCK(m);media_update(m);int64_t t=m->seeking?m->target:media_clock(m);if(m->duration>=0&&t>m->duration)t=m->duration;
    *o=(web_media_state_t){.time=(double)t/1e6,.duration=seconds(m->duration),.width=m->width,.height=m->height,.error=m->error,.ready=(uint8_t)m->ready,.ended=(uint8_t)m->ended,.seeking=(uint8_t)m->seeking,.has_video=m->track[PICTURE].used!=0,.has_audio=m->track[SOUND].used!=0,.complete=(uint8_t)m->finished,.pictures=m->pictures,.dropped=m->dropped};
    memcpy(o->message,m->message,sizeof(o->message));UNLOCK(m);
}
static void m_play(web_media_t *m,int on){LOCK(m);if(m->paused==on){media_clock_set(m);m->paused=!on;media_changed(m);}UNLOCK(m);}
static void go(web_media_t *m,int64_t to){
    if(to<0)to=0;
    if(m->duration>=0&&to>m->duration)to=m->duration;
    m->target=m->clock=to;m->clock_at=now_us();m->seek++;m->running=m->ended=0;m->queued=0;
    if(!m->pieces&&m->opened)for(int i=0;i<KINDS;i++)if(m->track[i].used&&!track_covers(&m->track[i],to)&&!(m->finished&&m->track[i].count&&to>=m->track[i].v[0].pts)){m->file_seek=1;m->finished=0;}
    if(!m->opened&&!m->pieces)m->file_seek=1;
}
static void m_seek(web_media_t *m,double to){LOCK(m);go(m,micros(to));m->seeking=1;media_changed(m);UNLOCK(m);}
static void m_rate(web_media_t *m,double v){LOCK(m);media_clock_set(m);m->speed=v;media_changed(m);UNLOCK(m);}
static void m_volume(web_media_t *m,double v){LOCK(m);m->volume=v<0?0:v>1?1:v;pthread_cond_broadcast(&m->cond);UNLOCK(m);}
static void m_fit(web_media_t *m,int w,int h){
    LOCK(m);int more=w*10>m->fit_w*13;
    if(more||w*2<m->fit_w||!m->fit_w){ /* a picture that stands still is made again when it is too small now */
        int small=m->fit_w&&more&&m->shown>=0&&m->slot[m->shown].width<m->width;m->fit_w=w;m->fit_h=h;if(small&&m->paused&&!m->seeking){go(m,media_clock(m));media_changed(m);}
    }
    UNLOCK(m);
}
static void pick(web_media_t *m){
    int fresh=0,first=m->shown<0||m->shown_seek!=m->seek;int64_t now=media_clock(m);if(m->track[PICTURE].seek!=m->seek)return;
    while(m->queued&&(first||(m->running&&m->slot[m->queue[0]].time<=now+EARLY))){m->shown=m->queue[0];memmove(m->queue,m->queue+1,sizeof(*m->queue)*(size_t)--m->queued);m->shown_seek=m->seek;first=0;m->pictures++;fresh=1;}
    if(fresh){m->told_new=1;media_update(m);pthread_cond_broadcast(&m->cond);}
}
static int m_picture(web_media_t *m,web_media_picture_t *o){
    LOCK(m);pick(m);int k=m->shown<0?0:m->told_new?2:1;m->told_new=0;
    if(k)*o=(web_media_picture_t){m->slot[m->shown].px,m->slot[m->shown].width,m->slot[m->shown].height,(double)m->slot[m->shown].time/1e6};
    UNLOCK(m);return k;
}
static double m_next(web_media_t *m){
    LOCK(m);double d=INFINITY;
    if(m->queued&&m->track[PICTURE].seek==m->seek){if(m->shown<0||m->shown_seek!=m->seek)d=0;else if(m->running){d=(double)(m->slot[m->queue[0]].time-media_clock(m))/1000/m->speed;if(d<0)d=0;}}
    UNLOCK(m);return d;
}
static int m_buffered(web_media_t *m,int part,web_media_range_t *o,int most){
    LOCK(m);web_media_range_t a[64];int n=-1;
    for(int i=0;i<KINDS;i++){
        track_t *t=&m->track[i];if(!t->used)continue;
        web_media_range_t b[64],c[64];int k=track_ranges(t,part,b,64),z=0;if(!k&&part>=0){int mine=m->part[part].run[i]!=0;if(!mine)continue;}
        if(k&&m->finished&&part<0){double e=(double)last_end(m)/1e6;if(b[k-1].to<e)b[k-1].to=e;} /* one of them is shorter */
        if(n<0){memcpy(a,b,sizeof(*a)*(size_t)k);n=k;continue;}
        for(int x=0,y=0;x<n&&y<k&&z<64;){double f=fmax(a[x].from,b[y].from),e=fmin(a[x].to,b[y].to);if(e>f)c[z++]=(web_media_range_t){f,e};if(a[x].to<b[y].to)x++;else y++;}
        memcpy(a,c,sizeof(*a)*(size_t)z);n=z;
    }
    UNLOCK(m);if(n<0)n=0;
    if(n>most)n=most;
    for(int i=0;i<n;i++){o[i]=a[i];if(o[i].from<0)o[i].from=0;}
    return n;
}
/* ---- pieces ---- */
static const struct { const char *type,*format; } kinds[]={{"video/mp4","mov"},{"audio/mp4","mov"},{"video/webm","matroska"},{"audio/webm","matroska"},{"audio/mpeg","mp3"},{"audio/aac","aac"},{"video/x-m4v","mov"},{"audio/x-m4a","mov"},{"video/quicktime","mov"},{"video/x-matroska","matroska"},
    {"video/mp2t","mpegts"},{"audio/ogg","ogg"},{"video/ogg","ogg"},{"application/ogg","ogg"},{"audio/wav","wav"},{"audio/wave","wav"},{"audio/x-wav","wav"},{"audio/mp3","mp3"},{"audio/flac","flac"},{"audio/x-flac","flac"},{"audio/m4a","mov"}};
static int m_add(web_media_t *m,const char *type){
    size_t n=strcspn(type,"; ");const char *format=NULL;for(size_t i=0;i<7;i++)if(strlen(kinds[i].type)==n&&!strncasecmp(kinds[i].type,type,n))format=kinds[i].format;
    if(!format)return -1;
    LOCK(m);int i=0;while(i<PARTS&&m->part[i].used)i++;
    if(i<PARTS){part_t *k=&m->part[i];k->m=m;k->index=i;k->in_end=&k->in;k->to=INT64_MAX;k->last[0]=k->last[1]=NEVER;k->stream[0]=k->stream[1]=-1;k->waiting=1;snprintf(k->format,sizeof(k->format),"%s",format);k->used=start(&k->thread,demux_pieces,k);if(!k->used)i=-1;}else i=-1;
    UNLOCK(m);return i;
}
static void m_drop(web_media_t *m,int i){
    part_t *k=&m->part[i];LOCK(m);__atomic_store_n(&k->quit,1,__ATOMIC_RELAXED);pthread_cond_broadcast(&m->cond);UNLOCK(m);pthread_join(k->thread,NULL);
    LOCK(m);for(int q=0;q<KINDS;q++){track_remove(&m->track[q],i,INT64_MIN,INT64_MAX);if(k->run[q]&&!m->track[q].count)m->track[q].used=0;}
    part_end(k);media_changed(m);UNLOCK(m);
}
static int piece(part_t *k,const void *data,size_t n,int first){
    piece_t *p=malloc(sizeof(*p)+n);if(!p)return 1;
    p->next=NULL;p->n=n;p->at=0;p->first=(uint8_t)first;memcpy(p->data,data,n);*k->in_end=p;k->in_end=&p->next;return 0;
}
static void keep(part_t *k,const uint8_t *d,size_t n){ /* the beginning, for another start */
    if(k->init_size+n>1u<<20)return;
    if(k->init_size+n>k->init_capacity){size_t c=(k->init_size+n)*2;void *q=realloc(k->init,c);if(!q)return;k->init=q;k->init_capacity=c;}
    memcpy(k->init+k->init_size,d,n);k->init_size+=n;
}
/* Finds where files begin in what is appended and cuts there: each has a demuxer of its own. */
static void cut_mp4(part_t *k,const uint8_t *d,size_t n){
    size_t from=0,at=0;int first=0;
    while(at<n){
        if(k->box_left){size_t c=k->box_left<n-at?(size_t)k->box_left:n-at;if(k->in_init)keep(k,d+at,c);k->box_left-=c;at+=c;continue;}
        size_t start=at-0;int had=(int)k->head_size;while(k->head_size<8&&at<n)k->head[k->head_size++]=d[at++];
        if(k->head_size<8){if(had||!k->head_size)break;break;}
        uint64_t size=(uint64_t)k->head[0]<<24|(uint64_t)k->head[1]<<16|(uint64_t)k->head[2]<<8|k->head[3];
        if(size==1){while(k->head_size<16&&at<n)k->head[k->head_size++]=d[at++];if(k->head_size<16)break;size=0;for(int i=8;i<16;i++)size=size<<8|k->head[i];}
        const char *t=(const char *)k->head+4;
        if(!memcmp(t,"ftyp",4)||(!memcmp(t,"moov",4)&&!k->in_init)){if(!had&&start>from){piece(k,d+from,start-from,first);from=start;}first=1;k->in_init=1;k->init_size=0;}
        else if(k->in_init&&memcmp(t,"moov",4)&&memcmp(t,"free",4)&&memcmp(t,"skip",4)&&memcmp(t,"uuid",4)&&memcmp(t,"udta",4))k->in_init=0;
        if(k->in_init)keep(k,k->head,k->head_size);
        k->box_left=size>k->head_size?size-k->head_size:size?0:UINT64_MAX;k->head_size=0;
    }
    if(n>from)piece(k,d+from,n-from,first);
}
static void cut_webm(part_t *k,const uint8_t *d,size_t n){
    static const uint8_t head[]={0x1a,0x45,0xdf,0xa3},cluster[]={0x1f,0x43,0xb6,0x75};int first=n>=4&&!memcmp(d,head,4);
    if(first){k->in_init=1;k->init_size=0;}
    if(k->in_init){size_t old=k->init_size;keep(k,d,n);uint8_t *c=memmem(k->init+(old>3?old-3:0),k->init_size-(old>3?old-3:0),cluster,4);if(c){k->init_size=(size_t)(c-k->init);k->in_init=0;}}
    piece(k,d,n,first);
}
static int m_append(web_media_t *m,int i,const void *data,size_t n){
    part_t *k=&m->part[i];LOCK(m);size_t bytes=0;int64_t now=m->seeking?m->target:media_clock(m);
    for(int q=0;q<KINDS;q++){track_trim(&m->track[q],now-10000000,PIECE_BYTES/2);bytes+=m->track[q].bytes;}
    if(bytes+n>PIECE_BYTES){UNLOCK(m);return -1;}
    k->sequence_new=1;if(n){k->waiting=0;if(!strcmp(k->format,"mov"))cut_mp4(k,data,n);else if(!strcmp(k->format,"matroska"))cut_webm(k,data,n);else piece(k,data,n,0);}
    pthread_cond_broadcast(&m->cond);UNLOCK(m);return 0;
}
static int m_busy(web_media_t *m,int i){part_t *k=&m->part[i];LOCK(m);int b=k->broken?-1:k->in||!k->waiting;UNLOCK(m);return b;}
static void m_abort(web_media_t *m,int i){ /* half of a fragment is forgotten */
    part_t *k=&m->part[i];LOCK(m);int half=k->box_left||k->head_size||k->in||k->in_init||strcmp(k->format,"mov");
    if(half){for(piece_t *p=k->in,*n;p;p=n){n=p->next;free(p);}k->in=NULL;k->in_end=&k->in;k->box_left=0;k->head_size=0;k->in_init=0;if(k->init_size){k->waiting=0;piece(k,k->init,k->init_size,1);}}
    k->sequence_new=1;k->last[0]=k->last[1]=NEVER;pthread_cond_broadcast(&m->cond);UNLOCK(m);
}
static void m_remove(web_media_t *m,int i,double from,double to){LOCK(m);for(int q=0;q<KINDS;q++)track_remove(&m->track[q],i,micros(from),micros(to));media_changed(m);UNLOCK(m);}
static void m_window(web_media_t *m,int i,double from,double to,double offset,int sequence){part_t *k=&m->part[i];LOCK(m);k->from=micros(from)-(from>0?1000:INT64_MAX/2);k->to=micros(to);if(k->to<INT64_MAX-1000)k->to+=1000;k->offset=micros(offset);k->sequence=sequence;UNLOCK(m);}
static double m_offset(web_media_t *m,int i){LOCK(m);double v=(double)m->part[i].offset/1e6;UNLOCK(m);return v;}
static void m_duration(web_media_t *m,double d){LOCK(m);m->duration=micros(d);media_changed(m);UNLOCK(m);}
static void m_finish(web_media_t *m,int on){LOCK(m);m->finished=on;if(on){int64_t e=last_end(m);if(e>0)m->duration=e;}else m->ended=0;for(int i=0;i<KINDS;i++)if(!on)m->track[i].done=0;media_changed(m);UNLOCK(m);}
/* ---- what can be played ---- */
static int codec_known(const char *s,size_t n){
    static const struct { const char *name; enum AVCodecID id; } list[]={{"avc1",AV_CODEC_ID_H264},{"avc3",AV_CODEC_ID_H264},{"hev1",AV_CODEC_ID_HEVC},{"hvc1",AV_CODEC_ID_HEVC},{"vp8",AV_CODEC_ID_VP8},{"vp08",AV_CODEC_ID_VP8},{"vp9",AV_CODEC_ID_VP9},{"vp09",AV_CODEC_ID_VP9},{"av01",AV_CODEC_ID_AV1},{"theora",AV_CODEC_ID_THEORA},
        {"mp4a.6b",AV_CODEC_ID_MP3},{"mp4a.69",AV_CODEC_ID_MP3},{"mp4a.34",AV_CODEC_ID_MP3},{"mp4a",AV_CODEC_ID_AAC},{"mp3",AV_CODEC_ID_MP3},{"opus",AV_CODEC_ID_OPUS},{"vorbis",AV_CODEC_ID_VORBIS},{"flac",AV_CODEC_ID_FLAC},{"ac-3",AV_CODEC_ID_AC3},{"ec-3",AV_CODEC_ID_EAC3},{"alac",AV_CODEC_ID_ALAC},{"1",AV_CODEC_ID_PCM_S16LE}};
    for(size_t i=0;i<sizeof(list)/sizeof(*list);i++){size_t k=strlen(list[i].name);if(n>=k&&!strncasecmp(s,list[i].name,k)&&(n==k||s[k]=='.'))return avcodec_find_decoder(list[i].id)&&list[i].id!=AV_CODEC_ID_AV1;}
    return 0;
}
static int m_can_play(const char *type){
    while(*type==' ')type++;
    size_t n=strcspn(type,"; ");int known=0;for(size_t i=0;i<sizeof(kinds)/sizeof(*kinds);i++)if(strlen(kinds[i].type)==n&&!strncasecmp(kinds[i].type,type,n))known=av_find_input_format(kinds[i].format)!=NULL;
    if(!known)return 0;
    const char *c=strcasestr(type+n,"codecs");if(!c)return !strncasecmp(type,"audio/mp",8)||strcasestr(type,"flac")||strcasestr(type,"wav")?2:1;
    c+=6;while(*c==' '||*c=='='||*c=='"'||*c=='\'')c++;
    if(!*c)return 1;
    while(*c&&*c!='"'&&*c!='\''&&*c!=';'){size_t k=strcspn(c,",\"'; ");if(k&&!codec_known(c,k))return 0;c+=k;while(*c==','||*c==' ')c++;}
    return 2;
}
static const web_media_api_t api={m_can_play,m_open,m_close,m_state,m_play,m_seek,m_rate,m_volume,m_fit,m_picture,m_next,m_buffered,m_add,m_drop,m_append,m_busy,m_abort,m_remove,m_window,m_offset,m_duration,m_finish};
const web_media_api_t *web_media_api(void){return &api;}
