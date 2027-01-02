/* Packets in memory, in the order of decoding. Interface: inside.h. */
#include "inside.h"
#include <stdlib.h>
#include <string.h>

#define HOLE 500000 /* a player goes on over a hole as short as this one */
#define JOIN 100000 /* and doesn't even show this one in `buffered` */
static void drop(track_t *t,size_t from,size_t n){
    if(!n)return;
    for(size_t i=from;i<from+n;i++){t->bytes-=(size_t)t->v[i].p->size;av_packet_free(&t->v[i].p);}
    memmove(t->v+from,t->v+from+n,(t->count-from-n)*sizeof(*t->v));t->count-=n;
}
void track_clear(track_t *t){drop(t,0,t->count);t->at=t->at_end=NEVER;t->placed=0;}
void track_free(track_t *t){track_clear(t);free(t->v);for(size_t i=0;i<t->config_count;i++)avcodec_parameters_free(&t->configs[i]);free(t->configs);}
int track_config(track_t *t,const AVCodecParameters *p){
    for(size_t i=0;i<t->config_count;i++){const AVCodecParameters *q=t->configs[i];if(q->codec_id==p->codec_id&&q->width==p->width&&q->height==p->height&&q->sample_rate==p->sample_rate&&q->extradata_size==p->extradata_size&&(!p->extradata_size||!memcmp(q->extradata,p->extradata,(size_t)p->extradata_size)))return (int)i;}
    if(t->config_count==t->config_capacity){size_t c=t->config_capacity?t->config_capacity*2:4;void *n=realloc(t->configs,c*sizeof(*t->configs));if(!n)return 0;t->configs=n;t->config_capacity=c;}
    AVCodecParameters *q=avcodec_parameters_alloc();if(!q||avcodec_parameters_copy(q,p)<0){avcodec_parameters_free(&q);return 0;}
    t->configs[t->config_count]=q;return (int)t->config_count++;
}
static size_t place(const track_t *t,int64_t dts){ /* of the first one at or after it */
    size_t a=0,b=t->count;while(a<b){size_t k=(a+b)/2;if(t->v[k].dts<dts)a=k+1;else b=k;}return a;
}
void track_put(track_t *t,AVPacket *p,packet_t k,int replace){
    size_t i=place(t,k.dts);
    if(replace){ /* since the packet before of the same run, older ones are overwritten */
        int64_t since=i&&t->v[i-1].run==k.run?t->v[i-1].dts:k.dts-1;size_t a=i,b=i;
        while(a&&t->v[a-1].run!=k.run&&t->v[a-1].dts>since&&t->v[a-1].end>k.pts&&t->v[a-1].pts<k.end)a--;
        while(b<t->count&&t->v[b].run!=k.run&&t->v[b].dts<k.dts+(k.end-k.pts))b++;
        drop(t,a,b-a);i=a;
    }
    if(t->count==t->capacity){size_t c=t->capacity?t->capacity*2:256;void *n=realloc(t->v,c*sizeof(*t->v));if(!n)return;t->v=n;t->capacity=c;}
    if(!(k.p=av_packet_alloc()))return;
    av_packet_move_ref(k.p,p);k.p->pts=k.pts;k.p->dts=k.dts;k.p->duration=k.end-k.pts;k.p->stream_index=0;
    memmove(t->v+i+1,t->v+i,(t->count-i)*sizeof(*t->v));t->v[i]=k;t->count++;t->bytes+=(size_t)k.p->size;
}
void track_remove(track_t *t,int part,int64_t from,int64_t to){
    int rest=0;size_t n=0;
    for(size_t i=0;i<t->count;i++){ /* what was made from the removed ones goes too */
        packet_t *k=&t->v[i];int gone=k->part==part&&k->pts>=from&&k->pts<to;
        if(k->part==part&&!gone&&rest&&!k->key)gone=1;
        rest=gone;if(gone){t->bytes-=(size_t)k->p->size;av_packet_free(&k->p);}else t->v[n++]=*k;
    }
    t->count=n;
}
void track_trim(track_t *t,int64_t before,size_t most){
    while(t->bytes>most){
        size_t i=1;while(i<t->count&&!t->v[i].key)i++;
        if(i>=t->count||t->v[i].pts>before||t->v[i].dts>t->at)return;
        drop(t,0,i);
    }
}
int track_place(track_t *t,int64_t target,int anywhere){
    size_t best=t->count;
    for(size_t i=0;i<t->count;i++)if(t->v[i].key){if(best==t->count||t->v[i].pts<=target)best=i;if(t->v[i].pts>target&&i!=best)break;}
    if(best==t->count)return 0;
    if(!anywhere){ /* the target has to be there, or nearly */
        if(t->v[best].pts>target+HOLE)return 0;
        int64_t end=t->v[best].end;for(size_t i=best;i<t->count&&end<=target;i++){if(t->v[i].dts>end+HOLE)break;if(t->v[i].end>end)end=t->v[i].end;}
        if(end+JOIN<=target)return 0;
    }
    t->at=t->v[best].dts-1;t->at_end=NEVER;t->run=t->v[best].run;t->placed=1;return 1;
}
packet_t *track_next(track_t *t){
    size_t i=place(t,t->at+1);
    while(i<t->count&&t->v[i].run!=t->run&&!t->v[i].key)i++; /* its key packet was overwritten */
    if(i>=t->count||(t->at_end!=NEVER&&t->v[i].dts>t->at_end+HOLE))return NULL;
    t->at=t->v[i].dts;t->run=t->v[i].run;if(t->at_end==NEVER||t->v[i].end>t->at_end)t->at_end=t->v[i].end;
    return &t->v[i];
}
int track_ranges(const track_t *t,int part,web_media_range_t *o,int most){
    int n=0;int64_t from=0,to=0,last=0;int open=0;
    for(size_t i=0;i<=t->count;i++){
        const packet_t *k=i<t->count?&t->v[i]:NULL;if(k&&part>=0&&k->part!=part)continue;
        if(open&&(!k||k->dts>last+JOIN)){if(n<most)o[n++]=(web_media_range_t){(double)from/1e6,(double)to/1e6};open=0;}
        if(!k)break;
        if(!open){from=k->pts;to=k->end;open=1;}
        if(k->pts<from)from=k->pts;
        if(k->end>to)to=k->end;
        last=k->dts+(k->end-k->pts);if(to>last)last=to;
    }
    return n;
}
int64_t track_ahead(const track_t *t,int64_t time){
    size_t i=place(t,t->at==NEVER?NEVER:t->at);int64_t end=t->at_end==NEVER?time:t->at_end;
    for(;i<t->count;i++){if(t->v[i].dts>end+HOLE)break;if(t->v[i].end>end)end=t->v[i].end;}
    return end;
}
int track_covers(const track_t *t,int64_t time){web_media_range_t r[64];int n=track_ranges(t,-1,r,64);for(int i=0;i<n;i++)if((double)time/1e6>=r[i].from-0.05&&(double)time/1e6<r[i].to)return 1;return 0;}
