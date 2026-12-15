#include <font_ot.h>
#include <string.h>

#define TAG(a,b,c,d) ((uint32_t)(a)<<24|(uint32_t)(b)<<16|(uint32_t)(c)<<8|(uint32_t)(d))
#define HEAD TAG('h','e','a','d')
#define MAXP TAG('m','a','x','p')
#define HHEA TAG('h','h','e','a')
#define HMTX TAG('h','m','t','x')
#define CMAP TAG('c','m','a','p')
#define LOCA TAG('l','o','c','a')
#define GLYF TAG('g','l','y','f')

static uint16_t u16(const uint8_t*p){return (uint16_t)((p[0]<<8)|p[1]);}
static int16_t s16(const uint8_t*p){return (int16_t)u16(p);}
static uint32_t u32(const uint8_t*p){return (uint32_t)p[0]<<24|(uint32_t)p[1]<<16|(uint32_t)p[2]<<8|p[3];}
static int inside(size_t n,uint32_t o,uint32_t l){return (uint64_t)o+l<=n;}
static int table(const uint8_t*d,size_t n,uint32_t tag,uint32_t*o,uint32_t*l){
    if(n<12) return 0;
    uint16_t count=u16(d+4);
    if((uint64_t)12+(uint64_t)count*16>n)return 0;
    for(uint16_t i=0;i<count;i++){const uint8_t*r=d+12+(size_t)i*16;
        if(u32(r)==tag){*o=u32(r+8);*l=u32(r+12);return inside(n,*o,*l);}
    } return 0;
}

int font_ot_open(font_ot_face_t*f,const void*data,size_t size){
    if(!f||!data)return FONT_OT_E_ARGUMENT;
    memset(f,0,sizeof(*f)); if(size<12)return FONT_OT_E_TRUNCATED;
    const uint8_t*d=data;
    if(u32(d)!=0x00010000u)return u32(d)==TAG('O','T','T','O')?FONT_OT_E_UNSUPPORTED:FONT_OT_E_FORMAT;
    f->data=d;f->size=size;
    uint32_t head_len, maxp_len, hhea_len;
    if(!table(d,size,HEAD,&f->head,&head_len)||!table(d,size,MAXP,&f->maxp,&maxp_len)||
       !table(d,size,HHEA,&f->hhea,&hhea_len)||table(d,size,HMTX,&f->hmtx,&f->hmtx_len)==0||
       !table(d,size,CMAP,&f->cmap,&f->cmap_len)||!table(d,size,LOCA,&f->loca,&f->loca_len)||
       !table(d,size,GLYF,&f->glyf,&f->glyf_len))return FONT_OT_E_FORMAT;
    if(head_len<54||maxp_len<6||hhea_len<36)return FONT_OT_E_TRUNCATED;
    if(u32(d+f->head+12)!=0x5f0f3cf5u)return FONT_OT_E_FORMAT;
    f->units_per_em=u16(d+f->head+18);f->loca_format=s16(d+f->head+50);
    f->num_glyphs=u16(d+f->maxp+4);f->num_hmetrics=u16(d+f->hhea+34);
    if(f->units_per_em<16||f->units_per_em>16384||!f->num_glyphs||
       !f->num_hmetrics||f->num_hmetrics>f->num_glyphs||
       (f->loca_format!=0&&f->loca_format!=1))return FONT_OT_E_FORMAT;
    if(s16(d+f->head+52)<0) return FONT_OT_E_FORMAT;
    uint64_t ln=((uint64_t)f->num_glyphs+1u)*(f->loca_format?4u:2u);
    uint64_t hn=(uint64_t)f->num_hmetrics*4u+
                ((uint64_t)f->num_glyphs-f->num_hmetrics)*2u;
    if(f->loca_len<ln||f->hmtx_len<hn)return FONT_OT_E_TRUNCATED;
    /* loca must be monotonic and every glyph range must stay inside glyf. */
    uint32_t previous=0;
    for(uint32_t i=0;i<=(uint32_t)f->num_glyphs;i++){
        const uint8_t *lp=d+f->loca+(size_t)i*(f->loca_format?4u:2u);
        uint32_t current=f->loca_format?u32(lp):(uint32_t)u16(lp)*2u;
        if(current<previous||current>f->glyf_len)return FONT_OT_E_FORMAT;
        previous=current;
    }
    const uint8_t*c=d+f->cmap;
    if(f->cmap_len<4)return FONT_OT_E_TRUNCATED;
    uint16_t count=u16(c+2);
    if((uint64_t)4+(uint64_t)count*8u>f->cmap_len)return FONT_OT_E_TRUNCATED;
    int supported=0;
    for(uint16_t i=0;i<count;i++){
        const uint8_t*e=c+4+(size_t)i*8;uint16_t platform=u16(e),encoding=u16(e+2);
        uint32_t r=u32(e+4);
        if(r>f->cmap_len||f->cmap_len-r<2)continue;
        uint16_t fmt=u16(c+r);
        if(!(platform==0||(platform==3&&(encoding==1||encoding==10))))continue;
        if(fmt==4){
            if(f->cmap_len-r<16)continue;
            uint16_t len=u16(c+r+2),segx2=u16(c+r+6);
            if(len<16||len>f->cmap_len-r||!segx2||(segx2&1))continue;
            uint32_t segs=segx2/2u;
            uint64_t arrays=16u+(uint64_t)segs*8u;
            if(arrays>len)continue;
            const uint8_t *ends=c+r+14;
            const uint8_t *starts=ends+2u*segs+2u;
            uint16_t prev=0;int valid=1;
            for(uint32_t j=0;j<segs;j++){
                uint16_t end=u16(ends+2u*j),start=u16(starts+2u*j);
                if(start>end||(j&&end<prev)){valid=0;break;}
                prev=end;
            }
            if(valid&&u16(ends+2u*(segs-1u))==0xffff)supported=1;
        }else if(fmt==12){
            if(f->cmap_len-r<16)continue;
            uint32_t len=u32(c+r+4),groups=u32(c+r+12);
            if(len<16||len>f->cmap_len-r||
               (uint64_t)16+(uint64_t)groups*12u>len)continue;
            uint32_t prev=0;int valid=1;
            for(uint32_t j=0;j<groups;j++){
                const uint8_t *g=c+r+16u+(size_t)j*12u;
                uint32_t first=u32(g),last=u32(g+4),gid=u32(g+8);
                if(first>last||last>0x10ffffu||(j&&first<=prev)||
                   (uint64_t)gid+(last-first)>=f->num_glyphs){valid=0;break;}
                prev=last;
            }
            if(valid)supported=1;
        }
    }
    return supported?FONT_OT_OK:FONT_OT_E_UNSUPPORTED;
}

static int cmap_pick(const font_ot_face_t*f,uint32_t*off,uint16_t*fmt){
    const uint8_t*c=f->data+f->cmap;uint16_t n=u16(c+2);int best=0;
    for(uint16_t i=0;i<n;i++){const uint8_t*e=c+4+(size_t)i*8;
        uint16_t p=u16(e),enc=u16(e+2);uint32_t r=u32(e+4);
        if(r>f->cmap_len||f->cmap_len-r<2)continue;
        uint16_t x=u16(c+r);int score=(p==0||(p==3&&(enc==1||enc==10)))?(x==12?3:x==4?2:0):0;
        if(score>best){best=score;*off=f->cmap+r;*fmt=x;}
    }return best!=0;
}

uint16_t font_ot_glyph_index(const font_ot_face_t*f,uint32_t cp){
    if(!f||!f->data||cp>0x10ffff||(cp>=0xd800&&cp<=0xdfff))return 0;
    uint32_t off;uint16_t fmt;if(!cmap_pick(f,&off,&fmt))return 0;
    const uint8_t*p=f->data+off;
    if(fmt==12){
        uint32_t len=u32(p+4),n=u32(p+12);if(len>f->size-off||len<16||(uint64_t)16+(uint64_t)n*12>len)return 0;
        uint32_t lo=0,hi=n;while(lo<hi){uint32_t m=lo+(hi-lo)/2;const uint8_t*g=p+16+(size_t)m*12;
            uint32_t a=u32(g),b=u32(g+4);if(cp<a)hi=m;else if(cp>b)lo=m+1;
            else{uint64_t id=(uint64_t)u32(g+8)+(cp-a);return id<f->num_glyphs?(uint16_t)id:0;}}
        return 0;
    }
    if(fmt==4&&cp<=0xffff){
        uint16_t len=u16(p+2),segs=u16(p+6)/2;if(len>f->size-off||len<16||!segs)return 0;
        const uint8_t*end=p+14,*start=end+2u*segs+2,*delta=start+2u*segs,*ro=delta+2u*segs;
        if((size_t)(ro-p)+2u*segs>len)return 0;
        for(uint16_t i=0;i<segs;i++){uint16_t e=u16(end+2u*i),s=u16(start+2u*i);if(cp>=s&&cp<=e){
            int16_t d=s16(delta+2u*i);uint16_t r=u16(ro+2u*i),gid;
            if(!r)gid=(uint16_t)(cp+d);else{const uint8_t*q=ro+2u*i+r+2u*(cp-s);
                if(q<ro||q+2>p+len) return 0;
                gid=u16(q);
                if(gid) gid=(uint16_t)(gid+d);
            }
            return gid<f->num_glyphs?gid:0;}}
    }return 0;
}

int font_ot_get_metrics(const font_ot_face_t*f,uint16_t gid,font_ot_metrics_t*m){
    if(!f||!f->data||!m||gid>=f->num_glyphs)return FONT_OT_E_ARGUMENT;
    uint32_t o=gid<f->num_hmetrics?f->hmtx+(uint32_t)gid*4:
        f->hmtx+(uint32_t)(f->num_hmetrics-1)*4+2u+(uint32_t)(gid-f->num_hmetrics)*2;
    if(!inside(f->size,o,gid<f->num_hmetrics?4:2))return FONT_OT_E_TRUNCATED;
    const uint8_t*h=f->data+f->hhea;m->ascender=s16(h+4);m->descender=s16(h+6);m->line_gap=s16(h+8);
    if(gid<f->num_hmetrics){m->advance_width=u16(f->data+o);m->left_side_bearing=s16(f->data+o+2);}
    else{m->advance_width=u16(f->data+f->hmtx+(uint32_t)(f->num_hmetrics-1)*4);m->left_side_bearing=s16(f->data+o);}
    return FONT_OT_OK;
}

static uint32_t loca_at(const font_ot_face_t*f,uint16_t gid){
    const uint8_t*p=f->data+f->loca;return f->loca_format?u32(p+(uint32_t)gid*4):(uint32_t)u16(p+(uint32_t)gid*2)*2;
}
int font_ot_get_glyph(const font_ot_face_t*f,uint16_t gid,font_ot_glyph_t*info,
                      font_ot_point_t*pts,size_t pcap,uint16_t*ends,size_t ecap){
    if(!f||!f->data||!info||gid>=f->num_glyphs)return FONT_OT_E_ARGUMENT;
    uint32_t a=loca_at(f,gid),b=loca_at(f,(uint16_t)(gid+1));
    if(a>b||b>f->glyf_len) return FONT_OT_E_FORMAT;
    memset(info,0,sizeof(*info));
    if(a==b) return FONT_OT_OK;
    if(b-a<10||!inside(f->size,f->glyf+a,b-a)) return FONT_OT_E_TRUNCATED;
    const uint8_t*p=f->data+f->glyf+a;int16_t nc=s16(p);
    info->x_min=s16(p+2);info->y_min=s16(p+4);info->x_max=s16(p+6);info->y_max=s16(p+8);
    if(nc<0) return FONT_OT_E_UNSUPPORTED;
    if(!nc) return FONT_OT_OK;
    if((uint32_t)nc>(b-a-10)/2)return FONT_OT_E_FORMAT;
    const uint8_t*q=p+10;uint16_t np=u16(q+2u*(uint16_t)nc-2);
    info->contour_count=(uint16_t)nc;info->point_count=np;
    if(np>pcap||(nc>0&&(size_t)nc>ecap)||(!pts&&np)||(!ends&&nc))return FONT_OT_E_CAPACITY;
    for(uint16_t i=0;i<(uint16_t)nc;i++){ends[i]=u16(q+2u*i);if(i&&ends[i]<=ends[i-1])return FONT_OT_E_FORMAT;}
    if((uint32_t)ends[nc-1]+1u!=np)return FONT_OT_E_FORMAT;
    q+=2u*(uint16_t)nc;if(q+2>p+(b-a))return FONT_OT_E_TRUNCATED;
    uint16_t ins=u16(q);q+=2;if(q+ins>p+(b-a))return FONT_OT_E_TRUNCATED;q+=ins;
    for(uint16_t i=0;i<np;){if(q>=p+(b-a))return FONT_OT_E_TRUNCATED;uint8_t fl=*q++;uint16_t run=1;
        if(fl&8){if(q>=p+(b-a))return FONT_OT_E_TRUNCATED;run=(uint16_t)(*q++)+1u;}
        if(run>np-i) return FONT_OT_E_FORMAT;
        for(uint16_t k=0;k<run;k++) pts[i+k].flags=fl;
        i+=run;
    }
    int32_t v=0;
    for(uint16_t i=0;i<np;i++){uint8_t fl=pts[i].flags;int32_t d;
        if(fl&2){if(q>=p+(b-a))return FONT_OT_E_TRUNCATED;d=*q++;if(!(fl&16))d=-d;}
        else if(fl&16)d=0;else{if(q+2>p+(b-a))return FONT_OT_E_TRUNCATED;d=s16(q);q+=2;}
        v+=d;if(v<-32768||v>32767)return FONT_OT_E_FORMAT;pts[i].x=(int16_t)v;}
    v=0;
    for(uint16_t i=0;i<np;i++){uint8_t fl=pts[i].flags;int32_t d;
        if(fl&4){if(q>=p+(b-a))return FONT_OT_E_TRUNCATED;d=*q++;if(!(fl&32))d=-d;}
        else if(fl&32)d=0;else{if(q+2>p+(b-a))return FONT_OT_E_TRUNCATED;d=s16(q);q+=2;}
        v+=d;if(v<-32768||v>32767)return FONT_OT_E_FORMAT;pts[i].y=(int16_t)v;
        pts[i].flags=(fl&1)?FONT_OT_POINT_ON_CURVE:0;pts[i].reserved=0;}
    return FONT_OT_OK;
}
