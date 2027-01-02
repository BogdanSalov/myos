/* The threads that take packets out of a file, or out of the pieces that a
 * script appends. Interface: inside.h. */
#include "inside.h"
#include <stdlib.h>
#include <string.h>

#define AHEAD 20000000 /* a file is read so far ahead */
#define FILE_BYTES (64u<<20)
#define BLOCK 65536
static int interrupted(void *x){part_t *k=x;return __atomic_load_n(&k->m->quit,__ATOMIC_RELAXED)||__atomic_load_n(&k->quit,__ATOMIC_RELAXED);}
static AVIOContext *io_make(part_t *k,int (*read)(void *,uint8_t *,int),int64_t (*seek)(void *,int64_t,int)){
    uint8_t *b=av_malloc(BLOCK);AVIOContext *io=b?avio_alloc_context(b,BLOCK,0,k,read,NULL,seek):NULL;if(!io)av_free(b);return io;
}
static void io_free(AVIOContext *io){if(io){av_freep(&io->buffer);avio_context_free(&io);}}
static AVFormatContext *format_make(part_t *k,AVIOContext *io){
    AVFormatContext *f=io?avformat_alloc_context():NULL;if(!f)return NULL;
    f->pb=io;f->flags|=AVFMT_FLAG_CUSTOM_IO|AVFMT_FLAG_GENPTS;f->interrupt_callback=(AVIOInterruptCB){interrupted,k};return f;
}
static int turned_by(const AVStream *s){ /* telephones keep a picture as the sensor sees it */
    const AVPacketSideData *d=av_packet_side_data_get(s->codecpar->coded_side_data,s->codecpar->nb_coded_side_data,AV_PKT_DATA_DISPLAYMATRIX);
    if(!d||d->size<36)return 0;
    const int32_t *v=(const int32_t *)(const void *)d->data;return v[0]==0&&v[1]>0?1:v[0]<0&&v[1]==0?2:v[0]==0&&v[1]<0?3:0;
}
/* With the lock: which streams are used. */
static void streams(part_t *k){
    web_media_t *m=k->m;k->stream[PICTURE]=k->stream[SOUND]=-1;
    for(unsigned i=0;i<k->f->nb_streams;i++){
        AVStream *s=k->f->streams[i];int type=s->codecpar->codec_type,kind=type==AVMEDIA_TYPE_VIDEO?PICTURE:type==AVMEDIA_TYPE_AUDIO?SOUND:-1;s->discard=AVDISCARD_ALL;
        if(kind<0||(s->disposition&AV_DISPOSITION_ATTACHED_PIC)||!avcodec_find_decoder(s->codecpar->codec_id))continue;
        int best=k->stream[kind];if(best>=0&&!(s->disposition&AV_DISPOSITION_DEFAULT&&!(k->f->streams[best]->disposition&AV_DISPOSITION_DEFAULT)))continue;
        k->stream[kind]=(int)i;
    }
    for(int q=0;q<KINDS;q++)if(k->stream[q]>=0){
        AVStream *s=k->f->streams[k->stream[q]];s->discard=AVDISCARD_DEFAULT;k->config[q]=(uint16_t)track_config(&m->track[q],s->codecpar);k->last[q]=NEVER;
        if(!m->track[q].used){m->track[q].used=1;m->track[q].at=m->track[q].at_end=NEVER;}
        if(q==PICTURE){
            m->turned=turned_by(s);int64_t w=s->codecpar->width,h=s->codecpar->height;AVRational r=s->sample_aspect_ratio.num>0?s->sample_aspect_ratio:s->codecpar->sample_aspect_ratio;
            if(r.num>0&&r.den>0){if(r.num>r.den)w=av_rescale(w,r.num,r.den);else h=av_rescale(h,r.den,r.num);}
            m->width=(int)(m->turned&1?h:w);m->height=(int)(m->turned&1?w:h);
        }
    }
}
static uint32_t runs; /* numbers for packets that belong together */
/* With the lock. 0: it wasn't for us */
static int put(part_t *k,AVPacket *p){
    web_media_t *m=k->m;int q=p->stream_index==k->stream[PICTURE]?PICTURE:p->stream_index==k->stream[SOUND]?SOUND:-1;if(q<0||!p->size){av_packet_unref(p);return 0;}
    AVRational base=k->f->streams[p->stream_index]->time_base;int64_t pts=p->pts,dts=p->dts;
    if(pts==AV_NOPTS_VALUE&&dts==AV_NOPTS_VALUE)dts=pts=k->last[q]==NEVER?m->start:k->last[q]+1+m->start;
    else{if(pts==AV_NOPTS_VALUE)pts=dts;if(dts==AV_NOPTS_VALUE)dts=pts;pts=av_rescale_q(pts,base,AV_TIME_BASE_Q);dts=av_rescale_q(dts,base,AV_TIME_BASE_Q);}
    int64_t length=p->duration>0?av_rescale_q(p->duration,base,AV_TIME_BASE_Q):q==PICTURE?40000:20000;
    if(m->pieces){
        if(k->sequence&&k->sequence_new){k->offset=k->group_end-pts;k->sequence_new=0;}
        pts+=k->offset;dts+=k->offset;
        if(pts<k->from||pts+length>k->to){av_packet_unref(p);k->last[q]=NEVER;return 0;}
        if(pts+length>k->group_end)k->group_end=pts+length;
    }else{pts-=m->start;dts-=m->start;}
    if(k->last[q]!=NEVER&&dts<=k->last[q]&&dts>k->last[q]-100000)dts=k->last[q]+1;
    if(k->last[q]==NEVER||dts<=k->last[q]||dts>k->last[q]+1000000)k->run[q]=__atomic_add_fetch(&runs,1,__ATOMIC_RELAXED);
    k->last[q]=dts;track_put(&m->track[q],p,(packet_t){.pts=pts,.dts=dts,.end=pts+length,.run=k->run[q],.config=k->config[q],.key=(p->flags&AV_PKT_FLAG_KEY)!=0,.part=(uint8_t)k->index},m->pieces);
    if(m->pieces&&pts+length>m->duration)m->duration=pts+length;
    return 1;
}
/* ---- a file ---- */
static int file_read(void *x,uint8_t *to,int n){
    part_t *k=x;long r=k->m->from.read(k->m->from.ctx,k->at,to,(size_t)n);if(r<0)return AVERROR(EIO);
    k->at+=(uint64_t)r;return r?(int)r:AVERROR_EOF;
}
static int64_t file_seek(void *x,int64_t at,int how){
    part_t *k=x;if(how&AVSEEK_SIZE)return k->size>=0?k->size:AVERROR(ENOSYS);
    how&=~AVSEEK_FORCE;if(how==SEEK_CUR)at+=(int64_t)k->at;else if(how==SEEK_END){if(k->size<0)return AVERROR(ENOSYS);at+=k->size;}
    if(at<0)return AVERROR(EINVAL);
    k->at=(uint64_t)at;return at;
}
static int enough(web_media_t *m){
    int64_t now=m->seeking?m->target:media_clock(m);size_t bytes=0;int all=1;
    for(int i=0;i<KINDS;i++){track_t *t=&m->track[i];if(!t->used)continue;track_trim(t,now-5000000,FILE_BYTES/4);bytes+=t->bytes;if(!t->count||t->v[t->count-1].end<now+AHEAD)all=0;}
    return all||bytes>FILE_BYTES;
}
void *demux_file(void *x){
    part_t *k=x;web_media_t *m=k->m;k->size=m->from.size(m->from.ctx);AVIOContext *io=io_make(k,file_read,file_seek);AVFormatContext *f=format_make(k,io);AVPacket *p=av_packet_alloc();
    if(io&&k->size<0)io->seekable=0;
    int bad=!f||!p?AVERROR(ENOMEM):0;
    if(!bad){f->max_analyze_duration=3000000;bad=avformat_open_input(&f,"",NULL,NULL);} /* frees f when it fails */
    else if(f){avformat_free_context(f);f=NULL;}
    if(!bad)bad=avformat_find_stream_info(f,NULL);
    LOCK(m);
    if(!bad){
        k->f=f;streams(k);if(!m->track[PICTURE].used&&!m->track[SOUND].used)bad=AVERROR_DECODER_NOT_FOUND;
        else{m->start=f->start_time!=AV_NOPTS_VALUE?f->start_time:0;m->duration=f->duration!=AV_NOPTS_VALUE&&f->duration>0?f->duration:k->size<0?INT64_MAX:-1;m->opened=1;media_changed(m);}
    }
    if(bad)media_fail(m,WEB_MEDIA_FORMAT,k->at?"The format of the file isn't supported":"The file can't be loaded");
    while(!m->quit&&!bad){
        if(m->file_seek){
            int64_t to=m->target+m->start;m->file_seek=m->finished=0;for(int i=0;i<KINDS;i++){track_clear(&m->track[i]);k->last[i]=NEVER;}
            UNLOCK(m);if(av_seek_frame(f,-1,to,AVSEEK_FLAG_BACKWARD)<0)av_seek_frame(f,-1,to,0);LOCK(m);continue;
        }
        if(m->finished||enough(m)){media_wait(m,m->finished?0:500);continue;}
        UNLOCK(m);int r=av_read_frame(f,p);LOCK(m);
        if(m->file_seek||m->quit){if(r>=0)av_packet_unref(p);continue;}
        if(r==AVERROR(EAGAIN))continue;
        if(r<0){
            m->finished=1;int64_t end=0;for(int i=0;i<KINDS;i++)if(m->track[i].count&&m->track[i].v[m->track[i].count-1].end>end)end=m->track[i].v[m->track[i].count-1].end;
            if(m->duration<0||m->duration==INT64_MAX)m->duration=end;
            if(r!=AVERROR_EOF&&io->error)media_fail(m,WEB_MEDIA_NETWORK,"The connection was lost");
            media_changed(m);
        }else if(put(k,p))media_changed(m);
    }
    k->f=NULL;UNLOCK(m);av_packet_free(&p);if(f)avformat_close_input(&f);io_free(io);return NULL;
}
/* ---- pieces ---- */
static int piece_read(void *x,uint8_t *to,int n){ /* ends where the next file begins */
    part_t *k=x;web_media_t *m=k->m;LOCK(m);int r=AVERROR_EOF;
    while(!m->quit&&!k->quit){
        piece_t *p=k->in;
        if(!p){if(!k->waiting){k->waiting=1;media_changed(m);}WAIT(m);continue;}
        if(p->first&&k->started)break;
        k->started=1;p->first=0;
        if(p->at==p->n){k->in=p->next;if(!k->in)k->in_end=&k->in;free(p);continue;}
        size_t c=p->n-p->at;if(c>(size_t)n)c=(size_t)n;
        memcpy(to,p->data+p->at,c);p->at+=c;r=(int)c;break;
    }
    UNLOCK(m);return r;
}
void *demux_pieces(void *x){
    part_t *k=x;web_media_t *m=k->m;AVPacket *p=av_packet_alloc();LOCK(m);
    while(!m->quit&&!k->quit&&p){
        if(!k->in){k->waiting=1;media_changed(m);WAIT(m);continue;}
        k->started=0;UNLOCK(m);
        AVIOContext *io=io_make(k,piece_read,NULL);AVFormatContext *f=format_make(k,io);if(io)io->seekable=0;
        int bad=f?avformat_open_input(&f,"",av_find_input_format(k->format),NULL):AVERROR(ENOMEM);
        LOCK(m);
        if(!bad){k->f=f;streams(k);if(m->duration<0)m->duration=f->duration!=AV_NOPTS_VALUE&&f->duration>0?f->duration:INT64_MAX;m->opened=1;media_changed(m);}
        else if(k->in&&k->in->first&&k->started)bad=0; /* only the next file came too early */
        else if(!m->quit&&!k->quit){k->broken=1;media_changed(m);}
        while(f&&!bad&&!m->quit&&!k->quit){
            UNLOCK(m);int r=av_read_frame(f,p);LOCK(m);
            if(r>=0){if(put(k,p))media_changed(m);}
            else if(r!=AVERROR(EAGAIN)){if(!(k->in&&k->in->first)&&!m->quit&&!k->quit){k->broken=1;media_changed(m);}break;}
        }
        k->f=NULL;UNLOCK(m);if(f)avformat_close_input(&f);io_free(io);LOCK(m);
        while(k->broken&&!m->quit&&!k->quit&&!(k->in&&k->in->first))WAIT(m);
        k->broken=0;
    }
    UNLOCK(m);av_packet_free(&p);return NULL;
}
