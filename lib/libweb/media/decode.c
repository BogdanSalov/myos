/* The threads that make pictures and samples. Interface: inside.h. */
#include "inside.h"
#include <math.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <libavutil/time.h>

#define LATE 20000 /* a picture so much too late isn't worth drawing */
#define VERY_LATE 300000 /* then even decoding is cut short */
static AVCodecContext *codec_open(const AVCodecParameters *q,int kind){
    const AVCodec *d=avcodec_find_decoder(q->codec_id);AVCodecContext *c=d?avcodec_alloc_context3(d):NULL;if(!c)return NULL;
    long n=sysconf(_SC_NPROCESSORS_ONLN);c->thread_count=kind==PICTURE?(n<1?1:n>4?4:(int)n):1;c->pkt_timebase=AV_TIME_BASE_Q;
    if(avcodec_parameters_to_context(c,q)<0||avcodec_open2(c,d,NULL)<0)avcodec_free_context(&c);
    return c;
}
/* With the lock: the next packet of a track, a copy. NULL: see *state */
enum { NEXT_PACKET, NEXT_WAIT, NEXT_END, NEXT_SEEK };
static AVPacket *next(web_media_t *m,track_t *t,int *state,int *config){
    if(t->seek!=m->seek){*state=NEXT_SEEK;return NULL;}
    if(!t->placed){
        if(m->file_seek||!track_place(t,m->target,!m->pieces)){*state=m->finished&&!m->file_seek?NEXT_END:NEXT_WAIT;t->starved=*state==NEXT_WAIT;return NULL;}
    }
    packet_t *k=track_next(t);
    if(!k){*state=m->finished?NEXT_END:NEXT_WAIT;if(*state==NEXT_WAIT&&!t->starved){t->starved=1;media_changed(m);}return NULL;}
    if(t->starved){t->starved=0;media_changed(m);}
    *state=NEXT_PACKET;*config=k->config;return av_packet_clone(k->p);
}
static void begin(web_media_t *m,track_t *t){t->seek=m->seek;t->ready=t->done=t->placed=t->starved=0;t->at=t->at_end=NEVER;}
/* ---- pictures ---- */
typedef struct { web_media_t *m; AVCodecContext *codec; int config,late; struct SwsContext *scaler; AVFrame *flat,*before; int64_t before_end; } pictures_t;
static void turn(uint32_t *to,const uint32_t *from,int stride,int w,int h,int quarters){ /* clockwise */
    for(int y=0;y<h;y++)for(int x=0;x<w;x++){size_t i=quarters==1?(size_t)x*(size_t)h+(size_t)(h-1-y):quarters==2?(size_t)(h-1-y)*(size_t)w+(size_t)(w-1-x):(size_t)(w-1-x)*(size_t)h+(size_t)y;to[i]=from[(size_t)y*(size_t)stride+(size_t)x];}
}
static int convert(pictures_t *w,picture_t *o,const AVFrame *f,int turned,int width,int height){
    size_t size=(size_t)width*(size_t)height*4;
    if(size>o->capacity){av_free(o->px);o->px=av_malloc(size);o->capacity=o->px?size:0;if(!o->px)return 1;}
    AVFrame *to=w->flat,*from=av_frame_clone(f);int tw=turned&1?height:width,th=turned&1?width:height;if(!from)return 1;
    av_frame_unref(to);to->format=AV_PIX_FMT_BGRA;to->width=tw;to->height=th;to->color_range=AVCOL_RANGE_JPEG;to->colorspace=AVCOL_SPC_RGB;
    if(turned){if(av_frame_get_buffer(to,64)<0){av_frame_free(&from);return 1;}}else{to->data[0]=(uint8_t *)o->px;to->linesize[0]=width*4;}
    /* Only the matrix of the colors is undone; files that don't say which one: by size */
    if(from->colorspace==AVCOL_SPC_UNSPECIFIED||!sws_test_colorspace(from->colorspace,0))from->colorspace=f->height>=720||f->width>=1280?AVCOL_SPC_BT709:AVCOL_SPC_SMPTE170M;
    from->flags&=~AV_FRAME_FLAG_INTERLACED;int hdr=from->color_trc==AVCOL_TRC_SMPTE2084||from->color_trc==AVCOL_TRC_ARIB_STD_B67;
    to->color_primaries=hdr?AVCOL_PRI_BT709:from->color_primaries;to->color_trc=hdr?AVCOL_TRC_BT709:from->color_trc;
    int bad=sws_scale_frame(w->scaler,to,from)<0;av_frame_free(&from);if(bad)return 1;
    if(turned)turn(o->px,(const uint32_t *)(const void *)to->data[0],to->linesize[0]/4,tw,th,turned);
    o->width=width;o->height=height;return 0;
}
static int slot_free(const web_media_t *m){
    for(int i=0;i<SLOTS;i++){int used=i==m->shown;for(int k=0;k<m->queued;k++)used|=m->queue[k]==i;if(!used)return i;}
    return -1;
}
static void show(pictures_t *w,const AVFrame *f,int64_t time,int64_t end){
    web_media_t *m=w->m;track_t *t=&m->track[PICTURE];LOCK(m);
    while(!m->quit&&t->seek==m->seek&&(m->queued>=SLOTS-2))WAIT(m);
    int64_t late=m->running?media_clock(m)-end:0;w->codec->skip_frame=late>VERY_LATE?AVDISCARD_NONREF:AVDISCARD_DEFAULT;
    if(m->quit||t->seek!=m->seek||(late>LATE&&w->late<8)){if(late>LATE){w->late++;m->dropped++;}UNLOCK(m);return;}
    w->late=0;int i=slot_free(m);if(i<0){UNLOCK(m);return;}
    int width=m->width,height=m->height;if(width<1||height<1){width=f->width;height=f->height;}
    if(f->width!=w->codec->width&&f->width>0){width=m->turned&1?f->height:f->width;height=m->turned&1?f->width:f->height;}
    if(m->fit_w>0&&m->fit_h>0&&(int64_t)width*height>640*480){ /* no more pixels than the page shows */
        double k=fmax((double)m->fit_w/width,(double)m->fit_h/height);if(k<0.9){width=(int)lrint(width*k);height=(int)lrint(height*k);if(width<1)width=1;if(height<1)height=1;}
    }
    int turned=m->turned;UNLOCK(m);int bad=convert(w,&m->slot[i],f,turned,width,height);LOCK(m);
    if(!bad&&!m->quit&&t->seek==m->seek){m->slot[i].time=time;m->slot[i].end=end;m->queue[m->queued++]=i;t->ready=1;media_changed(m);}
    UNLOCK(m);
}
static void pictures_out(pictures_t *w,AVFrame *f,int64_t target){
    while(avcodec_receive_frame(w->codec,f)>=0){
        int64_t time=f->best_effort_timestamp,end;if(time==AV_NOPTS_VALUE)time=w->before_end>NEVER?w->before_end:0;
        end=time+(f->duration>0?f->duration:40000);w->before_end=end;
        if(end<=target){av_frame_unref(w->before);av_frame_move_ref(w->before,f);w->before->pts=time;continue;} /* on the way to the target */
        av_frame_unref(w->before);show(w,f,time,end);av_frame_unref(f);
    }
}
void *decode_pictures(void *x){
    web_media_t *m=x;track_t *t=&m->track[PICTURE];pictures_t w={.m=m,.config=-1,.scaler=sws_alloc_context(),.flat=av_frame_alloc(),.before=av_frame_alloc(),.before_end=NEVER};AVFrame *f=av_frame_alloc();
    if(w.scaler){w.scaler->flags=SWS_BILINEAR;w.scaler->intent=SWS_INTENT_RELATIVE_COLORIMETRIC;w.scaler->threads=0;}
    LOCK(m);if(!w.scaler||!f||!w.flat||!w.before)m->quit=1;
    t->seek=m->seek-1;
    while(!m->quit){
        int state,config=0;if(t->done&&t->seek==m->seek){WAIT(m);continue;}
        AVPacket *p=next(m,t,&state,&config);int64_t target=m->target;
        if(state==NEXT_SEEK){begin(m,t);m->queued=0;if(w.codec){avcodec_flush_buffers(w.codec);w.codec->skip_frame=AVDISCARD_DEFAULT;}av_frame_unref(w.before);w.before_end=NEVER;continue;}
        if(state==NEXT_WAIT){WAIT(m);continue;}
        if(state==NEXT_END||(w.codec&&config!=w.config)){ /* what the decoder still holds */
            UNLOCK(m);if(w.codec){avcodec_send_packet(w.codec,NULL);pictures_out(&w,f,target);}
            LOCK(m);int alone=state==NEXT_END&&!t->ready&&t->seek==m->seek&&w.before->data[0]!=NULL;UNLOCK(m);
            if(alone)show(&w,w.before,w.before->pts,target+1); /* the target is after the last picture */
            LOCK(m);if(state==NEXT_END){if(t->seek==m->seek){t->done=1;if(w.codec)avcodec_flush_buffers(w.codec);media_changed(m);}continue;}
            avcodec_free_context(&w.codec);
        }
        if(!p)continue;
        if(!w.codec){
            AVCodecParameters *q=avcodec_parameters_alloc();if(q)avcodec_parameters_copy(q,t->configs[config]);
            UNLOCK(m);w.codec=q?codec_open(q,PICTURE):NULL;avcodec_parameters_free(&q);LOCK(m);w.config=config;
            if(!w.codec){av_packet_free(&p);t->failed=t->done=1;media_fail(m,WEB_MEDIA_DECODE,"There is no decoder for the pictures");continue;}
        }
        UNLOCK(m);
        if(target>p->pts+200000)w.codec->skip_frame=AVDISCARD_NONREF;else if(target!=NEVER&&w.codec->skip_frame==AVDISCARD_NONREF&&!t->ready)w.codec->skip_frame=AVDISCARD_DEFAULT;
        while(avcodec_send_packet(w.codec,p)==AVERROR(EAGAIN))pictures_out(&w,f,target);
        av_packet_free(&p);pictures_out(&w,f,target);LOCK(m);
    }
    UNLOCK(m);avcodec_free_context(&w.codec);sws_free_context(&w.scaler);av_frame_free(&w.flat);av_frame_free(&w.before);av_frame_free(&f);return NULL;
}
/* ---- sound ---- */
#define WINDOW 960 /* of the stretching: 20 ms, half of it over the one before */
#define HALF (WINDOW/2)
#define SEARCH 240
typedef struct { web_media_t *m; AVCodecContext *codec; int config; SwrContext *swr; float *v; size_t count,capacity; double at; float tail[HALF*2]; int has_tail; int64_t time; audio_stream_t *stream; int started; double volume; } sound_t; /* v: samples to stretch, `at` the place in them; time: of the next sample that comes from the decoder */
static int grow(float **v,size_t *cap,size_t frames){if(frames<=*cap)return 0;size_t c=frames*2;void *n=realloc(*v,c*2*sizeof(float));if(!n)return 1;*v=n;*cap=c;return 0;}
/* Pieces of the sound laid over each other where they fit best: faster or slower, but no other tone. */
static size_t stretch(sound_t *w,double speed,float *out,size_t room){
    size_t n=0;
    while(n+HALF<=room&&(size_t)w->at+SEARCH+WINDOW<w->count){
        long base=(long)w->at,best=0;
        if(w->has_tail){
            double top=-1e30;for(long d=base<SEARCH?-base:-SEARCH;d<=SEARCH;d+=6){const float *a=w->v+(base+d)*2;double s=0,e=1e-6;for(int i=0;i<HALF;i+=4){double k=a[i*2]+a[i*2+1];s+=k*(w->tail[i*2]+w->tail[i*2+1]);e+=k*k;}s/=sqrt(e);if(s>top){top=s;best=d;}}
        }
        const float *a=w->v+(base+best)*2;
        for(int i=0;i<HALF;i++){float k=w->has_tail?(float)i/HALF:1;for(int c=0;c<2;c++)out[(n+(size_t)i)*2+(size_t)c]=w->tail[i*2+c]*(1-k)+a[i*2+c]*k;}
        memcpy(w->tail,a+HALF*2,sizeof(w->tail));w->has_tail=1;w->at+=HALF*speed;n+=HALF;
    }
    size_t used=w->at>SEARCH?(size_t)w->at-SEARCH:0;if(used>w->count)used=w->count;
    if(used){memmove(w->v,w->v+used*2,(w->count-used)*2*sizeof(float));w->count-=used;w->at-=(double)used;}
    return n;
}
/* With the lock: what the device does follows the player. */
static void follow(sound_t *w){
    web_media_t *m=w->m;if(!w->stream)return;
    if(w->volume!=m->volume){w->volume=m->volume;audio_stream_set_volume(w->stream,(unsigned)(m->volume*AUDIO_STREAM_VOLUME_MAX+0.5));}
    if(w->started!=m->running){w->started=m->running;if(w->started)audio_stream_start(w->stream);else audio_stream_pause(w->stream);}
}
static void feed(sound_t *w,const float *v,size_t n,double speed){ /* with the lock; waits for room */
    web_media_t *m=w->m;track_t *t=&m->track[SOUND];
    while(n&&!m->quit&&t->seek==m->seek){
        follow(w);
        if(w->stream){
            uint32_t k=audio_stream_write(w->stream,v,(uint32_t)n);
            if(k){if(m->sound_seek!=m->seek){m->sound_seek=m->seek;if(m->running)media_clock_set(m);}v+=k*2;n-=k;m->written_time+=(int64_t)((double)k*1e6*speed/SOUND_RATE);if(!n)break;}
            if(!t->ready){t->ready=1;media_changed(m);}
            media_wait(m,m->running?40:0);
        }else{ /* no device: as if there were one */
            m->written_time+=(int64_t)((double)n*1e6*speed/SOUND_RATE);n=0;
            while(!m->quit&&t->seek==m->seek&&media_clock(m)<m->written_time-200000){if(!t->ready){t->ready=1;media_changed(m);}media_wait(m,m->running?40:0);}
        }
    }
}
static void sound_out(sound_t *w,AVFrame *f){
    web_media_t *m=w->m;track_t *t=&m->track[SOUND];float *out=NULL;size_t room=0;
    while(avcodec_receive_frame(w->codec,f)>=0){
        int64_t time=f->best_effort_timestamp!=AV_NOPTS_VALUE?f->best_effort_timestamp:w->time==NEVER?0:w->time;
        AVChannelLayout two=AV_CHANNEL_LAYOUT_STEREO;
        if(f->ch_layout.order==AV_CHANNEL_ORDER_UNSPEC)av_channel_layout_default(&f->ch_layout,f->ch_layout.nb_channels);
        /* set up again when the sound of a stream changes */
        if(!w->swr){if(swr_alloc_set_opts2(&w->swr,&two,AV_SAMPLE_FMT_FLT,SOUND_RATE,&f->ch_layout,f->format,f->sample_rate,0,NULL)<0||swr_init(w->swr)<0){swr_free(&w->swr);av_frame_unref(f);break;}}
        int most=swr_get_out_samples(w->swr,f->nb_samples);if(most<0||grow(&w->v,&w->capacity,w->count+(size_t)most+1)){av_frame_unref(f);break;}
        uint8_t *to=(uint8_t *)(w->v+w->count*2);int k=swr_convert(w->swr,&to,most,(const uint8_t *const *)f->extended_data,f->nb_samples);av_frame_unref(f);if(k<=0)continue;
        LOCK(m);if(t->seek!=m->seek){UNLOCK(m);continue;}
        int64_t end=time+av_rescale(k,1000000,SOUND_RATE);size_t skip=0;
        if(time<m->target&&w->time==NEVER){if(end<=m->target){UNLOCK(m);continue;}skip=(size_t)av_rescale(m->target-time,SOUND_RATE,1000000);time=m->target;}
        if(skip){memmove(w->v+w->count*2,w->v+(w->count+skip)*2,((size_t)k-skip)*2*sizeof(float));k-=(int)skip;}
        if(w->time==NEVER)m->written_time=time;
        else if(time>w->time+60000&&time<w->time+10000000){ /* a hole is silence */
            size_t gap=(size_t)av_rescale(time-w->time,SOUND_RATE,1000000);static const float none[2048];
            for(size_t q=(size_t)((double)gap/m->speed);q;){size_t z=q>1024?1024:q;feed(w,none,z,m->speed);q-=z;}
        }
        w->time=end;w->count+=(size_t)k;double speed=m->speed;
        if(speed==1&&!w->has_tail){size_t from=(size_t)w->at;if(from<w->count)feed(w,w->v+from*2,w->count-from,1);w->count=0;w->at=0;}
        else{
            size_t want=(size_t)((double)w->count/speed)+WINDOW;if(speed==1)w->has_tail=0;else if(!grow(&out,&room,want)){size_t z=stretch(w,speed,out,want);feed(w,out,z,speed);}
        }
        UNLOCK(m);
    }
    free(out);
}
void *decode_sound(void *x){
    web_media_t *m=x;track_t *t=&m->track[SOUND];sound_t w={.m=m,.config=-1,.time=NEVER,.volume=-1};AVFrame *f=av_frame_alloc();
    audio_format_t format={SOUND_RATE,2,AUDIO_SAMPLE_F32,0};if(audio_stream_open(&format,"browser",&w.stream)!=MX_OK)w.stream=NULL;
    LOCK(m);m->stream=w.stream;if(!f)m->quit=1;
    t->seek=m->seek-1;
    while(!m->quit){
        follow(&w);int state,config=0;if(t->done&&t->seek==m->seek){WAIT(m);continue;}
        AVPacket *p=next(m,t,&state,&config);
        if(state==NEXT_SEEK){begin(m,t);if(w.codec)avcodec_flush_buffers(w.codec);if(w.swr)swr_free(&w.swr);w.time=NEVER;w.count=0;w.at=0;w.has_tail=0;if(w.stream){audio_stream_flush(w.stream);}continue;}
        if(state==NEXT_WAIT){if(w.stream&&m->running&&audio_stream_played(w.stream)<audio_stream_written(w.stream))media_wait(m,40);else WAIT(m);media_update(m);continue;}
        if(state==NEXT_END||(w.codec&&config!=w.config)){
            UNLOCK(m);if(w.codec){avcodec_send_packet(w.codec,NULL);sound_out(&w,f);}
            LOCK(m);
            if(state==NEXT_END){
                t->ready=1;media_changed(m); /* now what was written has to be heard */
                int64_t until=0;while(!m->quit&&t->seek==m->seek){
                    follow(&w);if(!m->running){WAIT(m);continue;}
                    if(w.stream?audio_stream_played(w.stream)>=audio_stream_written(w.stream):media_clock(m)>=m->written_time)break;
                    if(w.stream){int64_t now=av_gettime_relative();if(!until)until=now+700000;if(now>until)break;}
                    media_wait(m,15);
                }
                if(t->seek==m->seek){t->done=1;if(w.codec)avcodec_flush_buffers(w.codec);media_clock_set(m);media_changed(m);}
                continue;
            }
            avcodec_free_context(&w.codec);if(w.swr)swr_free(&w.swr);
        }
        if(!p)continue;
        if(!w.codec){w.codec=codec_open(t->configs[config],SOUND);w.config=config;if(!w.codec){av_packet_free(&p);t->failed=t->done=1;media_fail(m,WEB_MEDIA_DECODE,"There is no decoder for the sound");continue;}}
        UNLOCK(m);
        while(avcodec_send_packet(w.codec,p)==AVERROR(EAGAIN))sound_out(&w,f);
        av_packet_free(&p);sound_out(&w,f);LOCK(m);
    }
    m->stream=NULL;UNLOCK(m);if(w.stream)audio_stream_close(w.stream);avcodec_free_context(&w.codec);swr_free(&w.swr);free(w.v);av_frame_free(&f);return NULL;
}
