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
#define KERN TAG('k','e','r','n')
#define GPOS TAG('G','P','O','S')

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
    /* GPOS is optional; unsupported positioning subtables are ignored. */
    if(!table(d,size,GPOS,&f->gpos,&f->gpos_len)) {
        f->gpos=0; f->gpos_len=0;
    }
    /* The optional Microsoft/Apple legacy kern v0 table. Unknown formats
     * are ignored; malformed format-0 subtables invalidate the font. */
    if(!table(d,size,KERN,&f->kern,&f->kern_len)) {
        f->kern=0; f->kern_len=0;
    } else {
        const uint8_t *kt=d+f->kern;
        if(f->kern_len>=4 && u16(kt)==0) {
            uint16_t nk=u16(kt+2);
            uint32_t pos=4;
            for(uint16_t i=0;i<nk;i++) {
                uint16_t slen,coverage,format;
                if(pos>f->kern_len || f->kern_len-pos<6) return FONT_OT_E_TRUNCATED;
                slen=u16(kt+pos+2); coverage=u16(kt+pos+4); format=coverage>>8;
                if(slen<6 || slen>f->kern_len-pos) return FONT_OT_E_FORMAT;
                if(format==0 && (coverage&1u) && !(coverage&4u)) {
                    uint16_t pairs;
                    uint32_t need;
                    if(slen<14) return FONT_OT_E_TRUNCATED;
                    pairs=u16(kt+pos+6);
                    need=14u+(uint32_t)pairs*6u;
                    if(need>slen) return FONT_OT_E_TRUNCATED;
                    uint32_t prev=0;
                    for(uint16_t j=0;j<pairs;j++) {
                        const uint8_t *pair=kt+pos+14u+(uint32_t)j*6u;
                        uint32_t key=(uint32_t)u16(pair)<<16|u16(pair+2);
                        if((j && key<=prev) || u16(pair)>=f->num_glyphs ||
                           u16(pair+2)>=f->num_glyphs) return FONT_OT_E_FORMAT;
                        prev=key;
                    }
                }
                pos+=slen;
            }
        } else {
            /* Unsupported kern table version: keep the face usable without it. */
            f->kern=0; f->kern_len=0;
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
    uint32_t off=0;uint16_t fmt=0;if(!cmap_pick(f,&off,&fmt))return 0;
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


static int32_t font_ot_get_legacy_kerning(const font_ot_face_t *f, uint16_t left,
                            uint16_t right) {
    const uint8_t *kt;
    int64_t total=0;
    if(!f || !f->data || !f->kern || f->kern_len<4 ||
       !inside(f->size,f->kern,f->kern_len) ||
       left>=f->num_glyphs || right>=f->num_glyphs)
        return 0;
    kt=f->data+f->kern;
    if(u16(kt)!=0) return 0;
    uint16_t count=u16(kt+2);
    uint32_t pos=4;
    for(uint16_t i=0;i<count;i++) {
        if(pos>f->kern_len || f->kern_len-pos<6) break;
        uint16_t len=u16(kt+pos+2), coverage=u16(kt+pos+4);
        uint32_t format=coverage>>8;
        if(len<6 || len>f->kern_len-pos) break;
        if(format==0 && (coverage&1u) && !(coverage&4u) && len>=14) {
            uint16_t pairs=u16(kt+pos+6);
            uint32_t lo=0, hi=pairs, key=(uint32_t)left<<16|right;
            while(lo<hi) {
                uint32_t mid=lo+(hi-lo)/2;
                const uint8_t *p=kt+pos+14u+(size_t)mid*6u;
                uint32_t candidate=(uint32_t)u16(p)<<16|u16(p+2);
                if(key<candidate) hi=mid;
                else if(key>candidate) lo=mid+1;
                else {
                    int16_t value=s16(p+4);
                    if(coverage&8u) total=value;
                    else total+=value;
                    break;
                }
            }
        }
        pos+=len;
    }
    if(total>INT32_MAX) return INT32_MAX;
    if(total<INT32_MIN) return INT32_MIN;
    return (int32_t)total;
}


static int gpos_range(uint32_t length, uint32_t offset, uint32_t bytes) {
    return (uint64_t)offset + bytes <= length;
}

static int gpos_coverage_index(const uint8_t *gpos, uint32_t length,
                               uint32_t offset, uint16_t glyph) {
    const uint8_t *p;
    uint16_t format;
    if(!gpos_range(length, offset, 4)) return -1;
    p=gpos+offset; format=u16(p);
    if(format==1) {
        uint16_t count=u16(p+2);
        if(!gpos_range(length,offset,4u+(uint32_t)count*2u)) return -1;
        uint32_t lo=0,hi=count;
        while(lo<hi) {
            uint32_t mid=lo+(hi-lo)/2;
            uint16_t value=u16(p+4+mid*2u);
            if(glyph<value) hi=mid;
            else if(glyph>value) lo=mid+1;
            else return (int)mid;
        }
        return -1;
    }
    if(format==2) {
        uint16_t count=u16(p+2);
        if(!gpos_range(length,offset,4u+(uint32_t)count*6u)) return -1;
        uint32_t lo=0,hi=count;
        while(lo<hi) {
            uint32_t mid=lo+(hi-lo)/2;
            const uint8_t *r=p+4+mid*6u;
            uint16_t first=u16(r),last=u16(r+2),index=u16(r+4);
            if(glyph<first) hi=mid;
            else if(glyph>last) lo=mid+1;
            else return (int)index+(int)(glyph-first);
        }
    }
    return -1;
}

/* ValueRecord fields are ordered by bit number. Device tables are skipped. */

static int gpos_class_index(const uint8_t *gpos, uint32_t length,
                            uint32_t offset, uint16_t glyph) {
    if(!gpos_range(length,offset,4)) return -1;
    const uint8_t *p=gpos+offset;
    uint16_t format=u16(p), count=u16(p+2);
    if(format==1) {
        if(!gpos_range(length,offset,6u+(uint32_t)count*2u)) return -1;
        uint16_t start=u16(p+4);
        if(glyph<start || (uint32_t)glyph-start>=count) return 0;
        return u16(p+6+((uint32_t)glyph-start)*2u);
    }
    if(format==2) {
        if(!gpos_range(length,offset,4u+(uint32_t)count*6u)) return -1;
        uint32_t lo=0,hi=count;
        while(lo<hi) {
            uint32_t mid=lo+(hi-lo)/2;
            const uint8_t *r=p+4+mid*6u;
            uint16_t first=u16(r),last=u16(r+2);
            if(glyph<first) hi=mid;
            else if(glyph>last) lo=mid+1;
            else return u16(r+4);
        }
        return 0;
    }
    return -1;
}

static unsigned gpos_value_size(uint16_t format) {
    unsigned count=0;
    for(unsigned bit=0;bit<8;bit++) if(format&(1u<<bit)) count+=2;
    return count;
}

static int gpos_value(const uint8_t *p, const uint8_t *end, uint16_t format,
                      font_ot_value_adjustment_t *value) {
    memset(value,0,sizeof(*value));
    if(format&0xff00u) return 0;
    for(unsigned bit=0;bit<8;bit++) if(format&(1u<<bit)) {
        if((size_t)(end-p)<2) return 0;
        if(bit<4) {
            int16_t v=s16(p);
            switch(bit) {
                case 0: value->x_placement=v; break;
                case 1: value->y_placement=v; break;
                case 2: value->x_advance=v; break;
                case 3: value->y_advance=v; break;
            }
        }
        /* Bits 4..7 are offsets to Device tables. They are bounded by the
         * enclosing PairPos range but not evaluated at the selected ppem yet. */
        p+=2;
    }
    return 1;
}

static int gpos_pair_lookup(const uint8_t *gpos, uint32_t length,
                            uint32_t suboff, uint16_t left, uint16_t right,
                            font_ot_pair_adjustment_t *adjustment) {
    const uint8_t *p;
    uint16_t format, coverage, vf1, vf2;
    int ci;
    memset(adjustment,0,sizeof(*adjustment));
    if(!gpos_range(length,suboff,10)) return 0;
    p=gpos+suboff; format=u16(p);
    coverage=u16(p+2); vf1=u16(p+4); vf2=u16(p+6);
    if(!coverage || (vf1&0xff00u) || (vf2&0xff00u)) return 0;
    unsigned size1=gpos_value_size(vf1),size2=gpos_value_size(vf2);
    if(format==1) {
        uint16_t set_count=u16(p+8);
        if(!gpos_range(length,suboff,10u+(uint32_t)set_count*2u)) return 0;
        ci=gpos_coverage_index(gpos,length,suboff+coverage,left);
        if(ci<0 || ci>=set_count) return 0;
        uint16_t setoff=u16(p+10+(uint32_t)ci*2u);
        if(!setoff) return 0;
        uint32_t setbase=suboff+setoff;
        if(!gpos_range(length,setbase,2)) return 0;
        uint16_t count=u16(gpos+setbase);
        uint32_t record_size=2u+size1+size2;
        if(!gpos_range(length,setbase+2,(uint32_t)count*record_size)) return 0;
        uint32_t lo=0,hi=count;
        while(lo<hi) {
            uint32_t mid=lo+(hi-lo)/2;
            uint16_t second=u16(gpos+setbase+2+mid*record_size);
            if(right<second) hi=mid;
            else if(right>second) lo=mid+1;
            else {
                const uint8_t *v=gpos+setbase+2+mid*record_size+2;
                const uint8_t *end=v+size1+size2;
                if(!gpos_value(v,end,vf1,&adjustment->first) ||
                   !gpos_value(v+size1,end,vf2,&adjustment->second)) return 0;
                return 1;
            }
        }
        return 0;
    }
    if(format==2) {
        uint16_t class1off,class2off,class1count,class2count;
        uint32_t matrix,record_size,index;
        int class1,class2;
        if(!gpos_range(length,suboff,16)) return 0;
        class1off=u16(p+8); class2off=u16(p+10);
        class1count=u16(p+12); class2count=u16(p+14);
        if(!class1off || !class2off || !class1count || !class2count)
            return 0;
        ci=gpos_coverage_index(gpos,length,suboff+coverage,left);
        if(ci<0) return 0;
        class1=gpos_class_index(gpos,length,suboff+class1off,left);
        class2=gpos_class_index(gpos,length,suboff+class2off,right);
        if(class1<0 || class2<0 || class1>=class1count || class2>=class2count)
            return 0;
        record_size=size1+size2;
        index=(uint32_t)class1*class2count+(uint32_t)class2;
        matrix=suboff+16;
        if(record_size && index>UINT32_MAX/record_size) return 0;
        if(!gpos_range(length,matrix,index*record_size+record_size)) return 0;
        const uint8_t *v=gpos+matrix+index*record_size;
        const uint8_t *end=v+record_size;
        if(!gpos_value(v,end,vf1,&adjustment->first) ||
           !gpos_value(v+size1,end,vf2,&adjustment->second)) return 0;
        return 1;
    }
    return 0;
}

static int font_ot_get_gpos_pair(const font_ot_face_t *f,
                                 uint16_t left, uint16_t right,
                                 font_ot_pair_adjustment_t *adjustment) {
    const uint8_t *g;
    uint16_t feature_count, lookup_count;
    uint32_t feature_list, lookup_list;
    int64_t totals[8]={0};
    int found=0;
    if(!adjustment) return 0;
    memset(adjustment,0,sizeof(*adjustment));
    if(!f || !f->data || !adjustment || !f->gpos || f->gpos_len<10 ||
       !inside(f->size,f->gpos,f->gpos_len) ||
       left>=f->num_glyphs || right>=f->num_glyphs) return 0;
    g=f->data+f->gpos;
    if(u16(g)!=1 || (u16(g+2)!=0 && u16(g+2)!=1)) return 0;
    feature_list=u16(g+6); lookup_list=u16(g+8);
    if(!gpos_range(f->gpos_len,feature_list,2) ||
       !gpos_range(f->gpos_len,lookup_list,2)) return 0;
    feature_count=u16(g+feature_list);
    lookup_count=u16(g+lookup_list);
    if(!gpos_range(f->gpos_len,feature_list+2,(uint32_t)feature_count*6u) ||
       !gpos_range(f->gpos_len,lookup_list+2,(uint32_t)lookup_count*2u))
        return 0;

    /* Only the standard 'kern' feature is selected. Script/langsys selection
     * and FeatureVariations are intentionally deferred; this covers the
     * default kerning feature in common Latin fonts. */
    for(uint16_t fi=0;fi<feature_count;fi++) {
        const uint8_t *fr=g+feature_list+2+(uint32_t)fi*6u;
        if(u32((const uint8_t[]){fr[0],fr[1],fr[2],fr[3]})!=TAG('k','e','r','n'))
            continue;
        uint16_t fo=u16(fr+4);
        uint32_t fb=feature_list+fo;
        if(!gpos_range(f->gpos_len,fb,4)) continue;
        uint16_t n=u16(g+fb+2);
        if(!gpos_range(f->gpos_len,fb+4,(uint32_t)n*2u)) continue;
        for(uint16_t j=0;j<n;j++) {
            uint16_t li=u16(g+fb+4+(uint32_t)j*2u);
            if(li>=lookup_count) continue;
            uint32_t loff=lookup_list+u16(g+lookup_list+2+(uint32_t)li*2u);
            if(!gpos_range(f->gpos_len,loff,6)) continue;
            uint16_t type=u16(g+loff), flags=u16(g+loff+2), ns=u16(g+loff+4);
            if(type!=2 || flags!=0 ||
               !gpos_range(f->gpos_len,loff+6,(uint32_t)ns*2u)) continue;
            for(uint16_t si=0;si<ns;si++) {
                uint32_t sub=loff+u16(g+loff+6+(uint32_t)si*2u);
                font_ot_pair_adjustment_t current;
                if(gpos_pair_lookup(g,f->gpos_len,sub,left,right,&current)) {
                    totals[0]+=current.first.x_placement;
                    totals[1]+=current.first.y_placement;
                    totals[2]+=current.first.x_advance;
                    totals[3]+=current.first.y_advance;
                    totals[4]+=current.second.x_placement;
                    totals[5]+=current.second.y_placement;
                    totals[6]+=current.second.x_advance;
                    totals[7]+=current.second.y_advance;
                    found=1;
                    break;
                }
            }
        }
    }
    if(!found) return 0;
    adjustment->first.x_placement=totals[0]>INT32_MAX?INT32_MAX:
        totals[0]<INT32_MIN?INT32_MIN:(int32_t)totals[0];
    adjustment->first.y_placement=totals[1]>INT32_MAX?INT32_MAX:
        totals[1]<INT32_MIN?INT32_MIN:(int32_t)totals[1];
    adjustment->first.x_advance=totals[2]>INT32_MAX?INT32_MAX:
        totals[2]<INT32_MIN?INT32_MIN:(int32_t)totals[2];
    adjustment->first.y_advance=totals[3]>INT32_MAX?INT32_MAX:
        totals[3]<INT32_MIN?INT32_MIN:(int32_t)totals[3];
    adjustment->second.x_placement=totals[4]>INT32_MAX?INT32_MAX:
        totals[4]<INT32_MIN?INT32_MIN:(int32_t)totals[4];
    adjustment->second.y_placement=totals[5]>INT32_MAX?INT32_MAX:
        totals[5]<INT32_MIN?INT32_MIN:(int32_t)totals[5];
    adjustment->second.x_advance=totals[6]>INT32_MAX?INT32_MAX:
        totals[6]<INT32_MIN?INT32_MIN:(int32_t)totals[6];
    adjustment->second.y_advance=totals[7]>INT32_MAX?INT32_MAX:
        totals[7]<INT32_MIN?INT32_MIN:(int32_t)totals[7];
    return 1;
}

int font_ot_get_pair_adjustment(const font_ot_face_t *f, uint16_t left,
                                uint16_t right,
                                font_ot_pair_adjustment_t *out) {
    if(!out) return FONT_OT_E_ARGUMENT;
    memset(out,0,sizeof(*out));
    if(!f || !f->data || left>=f->num_glyphs || right>=f->num_glyphs)
        return FONT_OT_E_ARGUMENT;
    if(font_ot_get_gpos_pair(f,left,right,out)) return FONT_OT_OK;
    out->first.x_advance=font_ot_get_legacy_kerning(f,left,right);
    return FONT_OT_OK;
}

int32_t font_ot_get_kerning(const font_ot_face_t *f, uint16_t left,
                            uint16_t right) {
    font_ot_pair_adjustment_t adjustment;
    int64_t value;
    if(font_ot_get_pair_adjustment(f,left,right,&adjustment)!=FONT_OT_OK)
        return 0;
    value=(int64_t)adjustment.first.x_advance+adjustment.second.x_advance;
    if(value>INT32_MAX) return INT32_MAX;
    if(value<INT32_MIN) return INT32_MIN;
    return (int32_t)value;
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
typedef struct glyph_build {
    font_ot_point_t *points;
    size_t point_capacity;
    uint16_t *ends;
    size_t contour_capacity;
    size_t point_count;
    size_t contour_count;
    uint16_t stack[32];
} glyph_build_t;

static int glyph_expand(const font_ot_face_t *f, uint16_t gid,
                        glyph_build_t *out, unsigned depth) {
    uint32_t a=loca_at(f,gid), b=loca_at(f,(uint16_t)(gid+1));
    const uint8_t *p,*q,*limit;
    int16_t nc;
    if(depth>=32) return FONT_OT_E_FORMAT;
    for(unsigned si=0;si<depth;si++) if(out->stack[si]==gid) return FONT_OT_E_FORMAT;
    out->stack[depth]=gid;
    if(a>b || b>f->glyf_len) return FONT_OT_E_FORMAT;
    if(a==b) return FONT_OT_OK;
    if(b-a<10 || !inside(f->size,f->glyf+a,b-a)) return FONT_OT_E_TRUNCATED;
    p=f->data+f->glyf+a; q=p+10; limit=p+(b-a); nc=s16(p);
    if(nc>=0) {
        uint16_t ncont=(uint16_t)nc, npoints;
        size_t base=out->point_count, cbase=out->contour_count;
        if(!ncont) { return FONT_OT_OK; }
        if((size_t)ncont>(size_t)(limit-q)/2u) { return FONT_OT_E_FORMAT; }
        npoints=u16(q+2u*(ncont-1u));
        if(base>out->point_capacity || cbase>out->contour_capacity ||
           (size_t)npoints+1u>out->point_capacity-base ||
           (size_t)ncont>out->contour_capacity-cbase) {
            return FONT_OT_E_CAPACITY;
        }
        { uint16_t previous=0;
        for(uint16_t i=0;i<ncont;i++) {
            uint16_t e=u16(q+2u*i);
            if((i&&e<=previous) || e>=((uint32_t)npoints+1u) || (uint64_t)base+e>UINT16_MAX) {
                return FONT_OT_E_FORMAT;
            }
            out->ends[cbase+i]=(uint16_t)(base+e); previous=e;
        }}
        if((uint32_t)u16(q+2u*(ncont-1u))+1u>65535u) {
            return FONT_OT_E_FORMAT;
        }
        npoints=(uint16_t)(u16(q+2u*(ncont-1u))+1u);
        q+=2u*ncont;
        if(q+2>limit) { return FONT_OT_E_TRUNCATED; }
        { uint16_t il=u16(q); q+=2; if((size_t)(limit-q)<il) { return FONT_OT_E_TRUNCATED; } q+=il; }
        for(uint16_t i=0;i<npoints;) {
            uint8_t fl; uint16_t run=1;
            if(q>=limit) { return FONT_OT_E_TRUNCATED; }
            fl=*q++;
            if(fl&8) { if(q>=limit) { return FONT_OT_E_TRUNCATED; } run=(uint16_t)(*q++)+1u; }
            if(run>npoints-i) { return FONT_OT_E_FORMAT; }
            for(uint16_t k=0;k<run;k++) out->points[base+i+k].flags=fl;
            i+=run;
        }
        { int32_t v=0;
          for(uint16_t i=0;i<npoints;i++) {
            uint8_t fl=out->points[base+i].flags; int32_t d;
            if(fl&2) { if(q>=limit) { return FONT_OT_E_TRUNCATED; } d=*q++; if(!(fl&16))d=-d; }
            else if(fl&16)d=0;
            else { if(q+2>limit) { return FONT_OT_E_TRUNCATED; } d=s16(q);q+=2; }
            v+=d; if(v<-32768||v>32767) { return FONT_OT_E_FORMAT; }
            out->points[base+i].x=(int16_t)v;
          }
          v=0;
          for(uint16_t i=0;i<npoints;i++) {
            uint8_t fl=out->points[base+i].flags; int32_t d;
            if(fl&4) { if(q>=limit) { return FONT_OT_E_TRUNCATED; } d=*q++; if(!(fl&32))d=-d; }
            else if(fl&32)d=0;
            else { if(q+2>limit) { return FONT_OT_E_TRUNCATED; } d=s16(q);q+=2; }
            v+=d; if(v<-32768||v>32767) { return FONT_OT_E_FORMAT; }
            out->points[base+i].y=(int16_t)v;
            out->points[base+i].flags=(fl&1)?FONT_OT_POINT_ON_CURVE:0;
            out->points[base+i].reserved=0;
          }
        }
        out->point_count+=npoints; out->contour_count+=ncont;
    } else {
        uint32_t components=0; uint16_t flags=0;
        do {
            uint16_t child; int32_t arg1,arg2; int xy;
            int32_t xx=16384,xyv=0,yx=0,yy=16384,dx=0,dy=0;
            size_t pbase; int rc;
            if(++components>256 || q+4>limit) { return FONT_OT_E_FORMAT; }
            flags=u16(q); child=u16(q+2); q+=4;
            if(child>=f->num_glyphs) { return FONT_OT_E_FORMAT; }
            xy=(flags&2)!=0;
            if(flags&1) { if(q+4>limit) { return FONT_OT_E_TRUNCATED; }
                if(xy){arg1=s16(q);arg2=s16(q+2);}else{arg1=u16(q);arg2=u16(q+2);} q+=4;
            } else { if(q+2>limit) { return FONT_OT_E_TRUNCATED; }
                if(xy){arg1=(int8_t)q[0];arg2=(int8_t)q[1];}else{arg1=q[0];arg2=q[1];} q+=2;
            }
            if(((flags&8)&&(flags&0x40)) || ((flags&8)&&(flags&0x80)) || ((flags&0x40)&&(flags&0x80)) || ((flags&0x0800)&&(flags&0x1000))) {
                return FONT_OT_E_FORMAT;
            }
            if(flags&8) { if(q+2>limit) { return FONT_OT_E_TRUNCATED; } xx=yy=s16(q);q+=2; }
            else if(flags&0x40) { if(q+4>limit) { return FONT_OT_E_TRUNCATED; } xx=s16(q);yy=s16(q+2);q+=4; }
            else if(flags&0x80) { if(q+8>limit) { return FONT_OT_E_TRUNCATED; } xx=s16(q);xyv=s16(q+2);yx=s16(q+4);yy=s16(q+6);q+=8; }
            pbase=out->point_count;
            rc=glyph_expand(f,child,out,depth+1);
            if(rc!=FONT_OT_OK) { return rc; }
            for(size_t i=pbase;i<out->point_count;i++) {
                int64_t x=(int64_t)xx*out->points[i].x+(int64_t)xyv*out->points[i].y;
                int64_t y=(int64_t)yx*out->points[i].x+(int64_t)yy*out->points[i].y;
                x=(x+(x>=0?8192:-8192))/16384; y=(y+(y>=0?8192:-8192))/16384;
                if(x<-32768||x>32767||y<-32768||y>32767) { return FONT_OT_E_FORMAT; }
                out->points[i].x=(int16_t)x;out->points[i].y=(int16_t)y;
            }
            if(xy) {
                dx=arg1;dy=arg2;
                if(flags&0x0800) {
                    int64_t tx=(int64_t)xx*dx+(int64_t)xyv*dy;
                    int64_t ty=(int64_t)yx*dx+(int64_t)yy*dy;
                    dx=(int32_t)((tx+(tx>=0?8192:-8192))/16384);
                    dy=(int32_t)((ty+(ty>=0?8192:-8192))/16384);
                }
            } else {
                if((size_t)arg1>=pbase || (size_t)arg2>=out->point_count-pbase) { return FONT_OT_E_FORMAT; }
                dx=(int32_t)out->points[arg1].x-out->points[pbase+(size_t)arg2].x;
                dy=(int32_t)out->points[arg1].y-out->points[pbase+(size_t)arg2].y;
            }
            if(flags&4) { dx=dx>=0?(dx+0x8000)&~0xffff:-(((-dx)+0x8000)&~0xffff); dy=dy>=0?(dy+0x8000)&~0xffff:-(((-dy)+0x8000)&~0xffff); }
            for(size_t i=pbase;i<out->point_count;i++) {
                int32_t x=(int32_t)out->points[i].x+dx,y=(int32_t)out->points[i].y+dy;
                if(x<-32768||x>32767||y<-32768||y>32767) { return FONT_OT_E_FORMAT; }
                out->points[i].x=(int16_t)x;out->points[i].y=(int16_t)y;
            }
        } while(flags&0x20);
        if(flags&0x100) { if(q+2>limit) { return FONT_OT_E_TRUNCATED; }
            { uint16_t il=u16(q);q+=2;if((size_t)(limit-q)<il) { return FONT_OT_E_TRUNCATED; } }
        }
    }
    
    return FONT_OT_OK;
}

int font_ot_get_glyph(const font_ot_face_t*f,uint16_t gid,font_ot_glyph_t*info,
                      font_ot_point_t*pts,size_t pcap,uint16_t*ends,size_t ecap){
    glyph_build_t build; uint32_t a,b; int rc;
    if(!f||!f->data||!info||gid>=f->num_glyphs)return FONT_OT_E_ARGUMENT;
    memset(info,0,sizeof(*info)); memset(&build,0,sizeof(build));
    a=loca_at(f,gid);b=loca_at(f,(uint16_t)(gid+1));
    if(a>b||b>f->glyf_len)return FONT_OT_E_FORMAT;
    if(a==b)return FONT_OT_OK;
    if(b-a<10||!inside(f->size,f->glyf+a,b-a))return FONT_OT_E_TRUNCATED;
    info->x_min=s16(f->data+f->glyf+a+2);info->y_min=s16(f->data+f->glyf+a+4);
    info->x_max=s16(f->data+f->glyf+a+6);info->y_max=s16(f->data+f->glyf+a+8);
    if(!pts&&!ends&&pcap==0&&ecap==0) return FONT_OT_E_CAPACITY;
    if(!pts||!ends)return FONT_OT_E_ARGUMENT;
    build.points=pts;build.point_capacity=pcap;build.ends=ends;build.contour_capacity=ecap;
    rc=glyph_expand(f,gid,&build,0);
    if(rc!=FONT_OT_OK)return rc;
    if(build.point_count>UINT16_MAX||build.contour_count>UINT16_MAX)return FONT_OT_E_CAPACITY;
    info->point_count=(uint16_t)build.point_count;
    info->contour_count=(uint16_t)build.contour_count;
    return FONT_OT_OK;
}
