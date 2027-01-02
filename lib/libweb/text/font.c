/* Choosing, measuring and drawing fonts with FreeType (and HarfBuzz when the
 * system is built with it). Interface: font.h. */
#include "font.h"
#include <ft2build.h>
#include FT_FREETYPE_H
#include FT_TRUETYPE_TABLES_H
#include FT_OUTLINE_H
#include FT_ADVANCES_H
#include FT_MULTIPLE_MASTERS_H
#ifdef MYOS_HAVE_HARFBUZZ
#include <hb.h>
#include <hb-ft.h>
#endif
#include <math.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

typedef struct { uint32_t cp; uint16_t glyph; uint8_t known; } cmap_t;
typedef struct instance { /* an opened font at one weight */
    struct instance *next; FT_Face ft; int weight; uint32_t id; float upem;
    cmap_t *map; int *advance; /* by glyph, font units; -1: not asked yet */
#ifdef MYOS_HAVE_HARFBUZZ
    hb_font_t *hb;
#endif
} instance_t;
typedef struct { uint32_t from,to; } range_t;
typedef struct face {
    char *family,*full; const void *data; size_t size; void *owned,*tag;
    int weight_min,weight_max; uint8_t italic,mono,serif,web,ready,failed,wanted,given,variable;
    range_t *ranges; unsigned range_count; instance_t *instances;
} face_t;
typedef struct { int face; instance_t *in; uint8_t bold,italic,fallback; } entry_t;
typedef struct set { /* what a font-family, weight and style mean */
    struct set *next; const char *family; char *name; int weight; uint8_t style; unsigned generation;
    entry_t *list; unsigned count; uint8_t low[0x500]; /* entry+1 by character */
    struct { uint32_t cp; uint8_t entry; } high[256];
} set_t;
typedef struct { uint64_t key; int16_t left,top; uint16_t w,h; uint8_t *px; } bitmap_t;
#define BITMAPS 8192
#define MAP_SIZE 1024
typedef struct { const entry_t *e; uint32_t glyph,cluster; float advance,dx,dy,scale; uint8_t space; } glyph_t;
struct web_fonts {
    FT_Library ft; face_t *faces; unsigned count,capacity,generation; uint32_t next_id; set_t *sets; unsigned set_count;
    bitmap_t *bitmaps; size_t bitmap_bytes; unsigned bitmap_count; glyph_t *glyphs; size_t glyph_capacity; int kerning;
    set_t *last; const char *last_family;
};

/* ---- faces ---- */
web_fonts_t *web_fonts_create(void){
    web_fonts_t *f=calloc(1,sizeof(*f));if(!f)return NULL;
    if(FT_Init_FreeType(&f->ft)){free(f);return NULL;}
    f->bitmaps=calloc(BITMAPS,sizeof(*f->bitmaps));f->kerning=1;f->generation=1;
    if(!f->bitmaps){web_fonts_free(f);return NULL;}
    return f;
}
static void drop_bitmaps(web_fonts_t *f){for(unsigned i=0;i<BITMAPS;i++){free(f->bitmaps[i].px);f->bitmaps[i]=(bitmap_t){0};}f->bitmap_bytes=f->bitmap_count=0;}
static void drop_sets(web_fonts_t *f){while(f->sets){set_t *s=f->sets;f->sets=s->next;free(s->name);free(s->list);free(s);}f->last=NULL;f->set_count=0;}
void web_fonts_free(web_fonts_t *f){
    if(!f)return;
    if(f->bitmaps)drop_bitmaps(f);
    drop_sets(f);free(f->bitmaps);free(f->glyphs);
    for(unsigned i=0;i<f->count;i++){
        face_t *a=&f->faces[i];
        while(a->instances){instance_t *n=a->instances;a->instances=n->next;
#ifdef MYOS_HAVE_HARFBUZZ
            if(n->hb)hb_font_destroy(n->hb);
#endif
            FT_Done_Face(n->ft);free(n->map);free(n->advance);free(n);}
        free(a->family);free(a->full);free(a->owned);free(a->ranges);
    }
    free(f->faces);FT_Done_FreeType(f->ft);free(f);
}
unsigned web_fonts_generation(const web_fonts_t *f){return f->generation;}
void web_fonts_kerning(web_fonts_t *f,int on){f->kerning=on;f->generation++;}
static face_t *new_face(web_fonts_t *f){
    if(f->count==f->capacity){unsigned c=f->capacity?f->capacity*2:16;face_t *n=realloc(f->faces,c*sizeof(*n));if(!n)return NULL;f->faces=n;f->capacity=c;}
    face_t *a=&f->faces[f->count++];*a=(face_t){.weight_min=400,.weight_max=400};return a;
}
static instance_t *open_at(web_fonts_t *f,face_t *a,int weight){
    if(a->variable){if(weight<a->weight_min)weight=a->weight_min;if(weight>a->weight_max)weight=a->weight_max;}else weight=a->weight_min;
    for(instance_t *i=a->instances;i;i=i->next)if(i->weight==weight)return i;
    instance_t *n=calloc(1,sizeof(*n));if(!n)return NULL;
    if(FT_New_Memory_Face(f->ft,a->data,(FT_Long)a->size,0,&n->ft)){free(n);return NULL;}
    FT_Select_Charmap(n->ft,FT_ENCODING_UNICODE);
    n->weight=weight;n->id=f->next_id++;n->upem=n->ft->units_per_EM?(float)n->ft->units_per_EM:1000;
    n->map=calloc(MAP_SIZE,sizeof(*n->map));n->advance=malloc(((size_t)n->ft->num_glyphs+1)*sizeof(int));
    if(!n->map||!n->advance){FT_Done_Face(n->ft);free(n->map);free(n->advance);free(n);return NULL;}
    for(FT_Long i=0;i<=n->ft->num_glyphs;i++)n->advance[i]=-1;
    if(a->variable){
        FT_MM_Var *mm;if(!FT_Get_MM_Var(n->ft,&mm)){
            FT_Fixed v[16];FT_UInt k=mm->num_axis;if(k>16)k=16;
            for(FT_UInt i=0;i<k;i++)v[i]=mm->axis[i].tag==FT_MAKE_TAG('w','g','h','t')?(FT_Fixed)weight*65536:mm->axis[i].def;
            FT_Set_Var_Design_Coordinates(n->ft,k,v);FT_Done_MM_Var(f->ft,mm);
        }
    }
    n->next=a->instances;a->instances=n;return n;
}
/* Reads names and the weight; `a` has data and size. */
static int describe(web_fonts_t *f,face_t *a){
    FT_Face ft;if(FT_New_Memory_Face(f->ft,a->data,(FT_Long)a->size,0,&ft))return 0;
    if(!FT_IS_SCALABLE(ft)){FT_Done_Face(ft);return 0;}
    TT_OS2 *o=FT_Get_Sfnt_Table(ft,FT_SFNT_OS2);int w=o&&o->version!=0xffff&&o->usWeightClass>=1&&o->usWeightClass<=1000?o->usWeightClass:ft->style_flags&FT_STYLE_FLAG_BOLD?700:400;
    int lo=w,hi=w;FT_MM_Var *mm;
    if(FT_HAS_MULTIPLE_MASTERS(ft)&&!FT_Get_MM_Var(ft,&mm)){
        for(FT_UInt i=0;i<mm->num_axis;i++)if(mm->axis[i].tag==FT_MAKE_TAG('w','g','h','t')){lo=(int)(mm->axis[i].minimum>>16);hi=(int)(mm->axis[i].maximum>>16);a->variable=1;}
        FT_Done_MM_Var(f->ft,mm);
    }
    if(!a->web){
        a->weight_min=lo;a->weight_max=hi;a->italic=(ft->style_flags&FT_STYLE_FLAG_ITALIC)!=0;a->mono=FT_IS_FIXED_WIDTH(ft)!=0;
        a->family=strdup(ft->family_name?ft->family_name:"");
        size_t n=strlen(a->family)+(ft->style_name?strlen(ft->style_name):0)+2;a->full=malloc(n);if(a->full){strcpy(a->full,a->family);if(ft->style_name&&strcasecmp(ft->style_name,"Book")&&strcasecmp(ft->style_name,"Regular")){strcat(a->full," ");strcat(a->full,ft->style_name);}}
        a->serif=(o&&o->panose[0]==2&&o->panose[1]>=2&&o->panose[1]<=10)||(a->family&&strcasestr(a->family,"serif")&&!strcasestr(a->family,"sans"));
    }else if(a->variable){if(a->weight_min<lo)a->weight_min=lo;if(a->weight_max>hi)a->weight_max=hi;if(a->weight_min>a->weight_max){a->weight_min=lo;a->weight_max=hi;}}
    FT_Done_Face(ft);return 1;
}
int web_fonts_install(web_fonts_t *f,const void *data,size_t size){
    face_t *a=new_face(f);if(!a)return 0;
    a->data=data;a->size=size;if(!describe(f,a)){f->count--;return 0;}
    a->ready=1;f->generation++;return 1;
}
static unsigned hex(const char **p,int *wild){unsigned v=0;*wild=0;for(;;(*p)++){char c=**p;int d=c>='0'&&c<='9'?c-'0':c>='a'&&c<='f'?c-'a'+10:c>='A'&&c<='F'?c-'A'+10:c=='?'?0:-1;if(d<0)break;if(c=='?')(*wild)++;v=v*16+(unsigned)d;}return v;}
int web_fonts_declare(web_fonts_t *f,const char *family,int lo,int hi,int italic,const char *range,void *tag){
    face_t *a=new_face(f);if(!a)return -1;
    a->web=1;a->tag=tag;a->family=strdup(family);a->weight_min=lo;a->weight_max=hi<lo?lo:hi;a->italic=(uint8_t)(italic!=0);
    for(const char *p=range;p&&*p;){
        while(*p&&*p!='u'&&*p!='U')p++;
        if(p[0]&&p[1]=='+'){
            p+=2;int wild;range_t r;r.from=hex(&p,&wild);r.to=r.from+(wild?(1u<<(4*(wild>7?7:wild)))-1:0);if(*p=='-'){p++;r.to=hex(&p,&wild);}
            range_t *n=realloc(a->ranges,(a->range_count+1)*sizeof(*n));if(!n)break;a->ranges=n;n[a->range_count++]=r;
        }else if(*p)p++;
    }
    f->generation++;return (int)f->count-1;
}
int web_fonts_load(web_fonts_t *f,int i,const void *data,size_t size){
    if(i<0||(unsigned)i>=f->count)return 0;
    face_t *a=&f->faces[i];if(a->ready||!a->web)return 0;
    a->owned=data&&size?malloc(size):NULL;if(!a->owned){a->failed=1;return 0;}
    memcpy(a->owned,data,size);a->data=a->owned;a->size=size;
    if(!describe(f,a)){free(a->owned);a->owned=NULL;a->failed=1;return 0;}
    a->ready=1;a->failed=0;f->generation++;return 1;
}
int web_fonts_try(web_fonts_t *f,const char *name,const void *data,size_t size){
    if(!name){FT_Face ft;if(!size||FT_New_Memory_Face(f->ft,data,(FT_Long)size,0,&ft))return 0;int ok=FT_IS_SCALABLE(ft)!=0;FT_Done_Face(ft);return ok;}
    for(unsigned k=0;k<f->count;k++){const face_t *b=&f->faces[k];if(!b->web&&(!strcasecmp(b->family,name)||(b->full&&!strcasecmp(b->full,name))))return 1;}
    return 0;
}
int web_fonts_load_local(web_fonts_t *f,int i,const char *name){
    if(i<0||(unsigned)i>=f->count||f->faces[i].ready)return 0;
    for(unsigned pass=0;pass<2;pass++)for(unsigned k=0;k<f->count;k++){
        const face_t *b=&f->faces[k];if(b->web||strcasecmp(pass?b->family:b->full?b->full:"",name))continue;
        face_t *a=&f->faces[i];a->data=b->data;a->size=b->size;if(!describe(f,a))return 0;
        a->ready=1;f->generation++;return 1;
    }
    return 0;
}
void *web_fonts_wanted(web_fonts_t *f,int *face){
    for(unsigned i=0;i<f->count;i++){face_t *a=&f->faces[i];if(a->wanted&&!a->given&&!a->ready&&!a->failed){a->given=1;*face=(int)i;return a->tag;}}
    return NULL;
}
/* ---- matching ---- */
static int in_range(const face_t *a,uint32_t cp){if(!a->range_count)return 1;for(unsigned i=0;i<a->range_count;i++)if(cp>=a->ranges[i].from&&cp<=a->ranges[i].to)return 1;return 0;}
/* How far a face is from the wanted weight and style: the order of CSS Fonts, smaller is better. */
static int distance(const face_t *a,int want,int italic){
    int lo=a->weight_min,hi=a->weight_max,d=0;
    if(want<lo||want>hi){
        int w=want<lo?lo:hi;
        if(want>=400&&want<=500)d=w>want&&w<=500?w-want:w<want?1000+want-w:2000+w-want;
        else if(want<400)d=w<want?want-w:1000+w-want;
        else d=w>want?w-want:1000+want-w;
        d++;
    }
    return d+(a->italic!=italic?10000:0);
}
static int generic(const char *n){
    static const char *const names[]={"serif","sans-serif","monospace","cursive","fantasy","system-ui","ui-sans-serif","ui-serif","ui-monospace","ui-rounded","-apple-system","blinkmacsystemfont","emoji","math"};
    static const char kind[]={1,2,3,2,2,2,2,1,3,2,0,2,0,1};
    for(unsigned i=0;i<sizeof(names)/sizeof(*names);i++)if(!strcasecmp(n,names[i]))return kind[i];
    return 0;
}
/* What sites and the style of form fields name on other systems: when it is not installed the kind is clear. */
static const char *instead(const char *n){
    static const char *const names[][2]={{"arial","sans-serif"},{"helvetica","sans-serif"},{"helvetica neue","sans-serif"},{"verdana","sans-serif"},{"tahoma","sans-serif"},{"segoe ui","sans-serif"},
        {"times new roman","serif"},{"times","serif"},{"georgia","serif"},{"courier new","monospace"},{"courier","monospace"},{"consolas","monospace"},{"menlo","monospace"},{"monaco","monospace"}};
    for(unsigned i=0;i<sizeof(names)/sizeof(*names);i++)if(!strcasecmp(n,names[i][0]))return names[i][1];
    return NULL;
}
static int fits(const face_t *a,const char *name,int kind){
    if(!kind)return !strcasecmp(a->family,name);
    if(a->web)return 0;
    return kind==3?a->mono:kind==1?a->serif&&!a->mono:!a->serif&&!a->mono;
}
static void entry(web_fonts_t *f,set_t *s,int face,int fallback){
    face_t *a=&f->faces[face];for(unsigned i=0;i<s->count;i++)if(s->list[i].face==face)return;
    if(s->count>=250)return;
    entry_t *n=realloc(s->list,(s->count+1)*sizeof(*n));if(!n)return;
    s->list=n;n[s->count]=(entry_t){.face=face,.fallback=(uint8_t)fallback,.bold=s->weight>=600&&a->weight_max<600,.italic=s->style&&!a->italic};
    s->count++;
}
static int add_family(web_fonts_t *f,set_t *s,const char *name){
    int kind=generic(name),best=1<<30;const char *family=NULL;
    for(unsigned i=0;i<f->count;i++){const face_t *a=&f->faces[i];if(a->failed||!fits(a,name,kind))continue;int d=distance(a,s->weight,s->style);if(d<best){best=d;family=a->family;}}
    if(!family)return 0;
    for(unsigned i=f->count;i--;){const face_t *a=&f->faces[i];if(!a->failed&&fits(a,name,kind)&&!strcasecmp(a->family,family)&&distance(a,s->weight,s->style)==best)entry(f,s,(int)i,0);}
    return 1;
}
static set_t *find_set(web_fonts_t *f,const css_style_t *st){
    const char *family=st->font_family?st->font_family:"serif";uint8_t style=st->font_style!=0;int weight=st->font_weight;
    set_t *l=f->last;if(l&&f->last_family==family&&l->weight==weight&&l->style==style&&l->generation==f->generation&&!strcmp(l->name,family))return l;
    if(f->sets&&(f->sets->generation!=f->generation||f->set_count>200))drop_sets(f);
    for(l=f->sets;l;l=l->next)if(l->weight==weight&&l->style==style&&!strcmp(l->name,family))break;
    if(!l){
        l=calloc(1,sizeof(*l));if(!l)return NULL;
        l->name=strdup(family);l->weight=weight;l->style=style;l->generation=f->generation;l->next=f->sets;f->sets=l;f->set_count++;
        css_cur_t c={family,family+strlen(family)};char name[160];size_t n=0;
        for(;;){
            css_tok_t t=css_next(&c);int end=t.t==CSS_T_END;
            if(end||(t.t==CSS_T_DELIM&&t.c==',')){while(n&&name[n-1]==' ')n--;name[n]=0;if(n&&!add_family(f,l,name)&&!l->count&&instead(name))add_family(f,l,instead(name));n=0;if(end)break;continue;}
            if(t.t==CSS_T_STRING||t.t==CSS_T_IDENT){size_t k=css_unescape(t.s,t.n,name+n,sizeof(name)-n);n+=k<sizeof(name)-n?k:0;}
            else if(t.t==CSS_T_WS&&n&&n<sizeof(name)-1)name[n++]=' ';
        }
        add_family(f,l,"serif");add_family(f,l,"sans-serif");
        for(unsigned i=0;!l->count&&i<f->count;i++)if(f->faces[i].ready&&!f->faces[i].web)entry(f,l,(int)i,0);
    }
    f->last=l;f->last_family=family;return l;
}
static uint32_t glyph_of(instance_t *i,uint32_t cp){
    cmap_t *m=&i->map[(cp^cp>>10)&(MAP_SIZE-1)];if(m->known&&m->cp==cp)return m->glyph;
    uint32_t g=FT_Get_Char_Index(i->ft,cp);*m=(cmap_t){cp,(uint16_t)g,1};return g;
}
static instance_t *instance_of(web_fonts_t *f,const set_t *s,entry_t *e){if(!e->in)e->in=open_at(f,&f->faces[e->face],s->weight);return e->in;}
/* The font for a character: the first of the list that has it, then any installed one, then a box of the first. */
static const entry_t *choose(web_fonts_t *f,set_t *s,uint32_t cp){
    unsigned k=0;
    if(cp<sizeof(s->low)){if(s->low[cp])k=s->low[cp];}else if(s->high[cp&255].cp==cp&&s->high[cp&255].entry)k=s->high[cp&255].entry;
    if(!k){
        for(unsigned i=0;i<s->count&&!k;i++){
            face_t *a=&f->faces[s->list[i].face];if(a->failed||!in_range(a,cp))continue;
            if(!a->ready){a->wanted=1;continue;}
            instance_t *n=instance_of(f,s,&s->list[i]);if(n&&glyph_of(n,cp))k=i+1;
        }
        if(!k){
            int best=1<<30,at=-1;
            for(unsigned i=0;i<f->count;i++){face_t *a=&f->faces[i];if(a->web||!a->ready)continue;instance_t *n=open_at(f,a,s->weight);if(!n||!glyph_of(n,cp))continue;int d=distance(a,s->weight,s->style);if(d<best){best=d;at=(int)i;}}
            if(at>=0){entry(f,s,at,1);for(unsigned i=0;i<s->count;i++)if(s->list[i].face==at)k=i+1;}
        }
        if(!k)for(unsigned i=0;i<s->count&&!k;i++)if(f->faces[s->list[i].face].ready)k=i+1;
        if(!k)return NULL;
        if(cp<sizeof(s->low))s->low[cp]=(uint8_t)k;else{s->high[cp&255].cp=cp;s->high[cp&255].entry=(uint8_t)k;}
    }
    return instance_of(f,s,&s->list[k-1])?&s->list[k-1]:NULL;
}
int web_font_has(web_fonts_t *f,const css_style_t *st,uint32_t cp){set_t *s=find_set(f,st);const entry_t *e=s?choose(f,s,cp):NULL;return e&&glyph_of(e->in,cp)!=0;}
int web_fonts_info(const web_fonts_t *f,int i,web_face_info_t *o){
    if(i<0||(unsigned)i>=f->count||!f->faces[i].web)return 0;
    const face_t *a=&f->faces[i];*o=(web_face_info_t){a->family,a->weight_min,a->weight_max,a->italic,a->ready,a->failed,a->wanted};return 1;
}
void web_fonts_want(web_fonts_t *f,int i){if(i>=0&&(unsigned)i<f->count&&f->faces[i].web)f->faces[i].wanted=1;}
/* ---- shaping ---- */
static float advance_of(instance_t *i,uint32_t g){
    if(g>(uint32_t)i->ft->num_glyphs)g=0;
    if(i->advance[g]<0){FT_Fixed v=0;if(FT_Get_Advance(i->ft,g,FT_LOAD_NO_SCALE,&v))v=0;i->advance[g]=v<0?0:(int)v;}
    return (float)i->advance[g]/i->upem;
}
static int invisible(uint32_t c){return c<32||c==0xad||(c>=0x200b&&c<=0x200f)||(c>=0x202a&&c<=0x202e)||(c>=0x2060&&c<=0x206f)||(c>=0xfe00&&c<=0xfe0f)||c==0xfeff||(c>=0x7f&&c<0xa0);}
static uint32_t next_cp(const char *s,size_t n,size_t *at){
    unsigned char c=(unsigned char)s[*at];uint32_t cp=c;size_t k=c<0x80?1:c<0xc0?1:c<0xe0?2:c<0xf0?3:4;if(c>=0x80&&c<0xc0)cp=0xfffd;
    if(k>n-*at){*at=n;return 0xfffd;}
    if(k>1){cp=c&(0x7fu>>k);for(size_t i=1;i<k;i++)cp=cp<<6|((unsigned char)s[*at+i]&63);}
    *at+=k;return cp;
}
unsigned web_fonts_used(web_fonts_t *f,const css_style_t *st,const char *t,size_t n,int *out,unsigned max){
    set_t *s=find_set(f,st);unsigned count=0;if(!s)return 0;
    for(unsigned i=0;i<s->count&&count<max;i++){
        const face_t *a=&f->faces[s->list[i].face];if(!a->web)continue;
        int hit=0;for(size_t at=0;at<n&&!hit;)hit=in_range(a,next_cp(t,n,&at));
        if(hit)out[count++]=s->list[i].face;
    }
    return count;
}
static uint32_t upper(uint32_t c){if((c>='a'&&c<='z')||(c>=0xe0&&c<0xff&&c!=0xf7)||(c>=0x3b1&&c<=0x3c9&&c!=0x3c2)||(c>=0x430&&c<=0x44f))return c-32;if(c>=0x450&&c<=0x45f)return c-80;if((c>=0x100&&c<0x138&&c&1)||(c>=0x14a&&c<0x178&&c&1))return c-1;return c;}
static uint32_t mirror(uint32_t c){static const char a[]="()[]{}<>";const char *p=c<128&&c?strchr(a,(int)c):NULL;if(p)return (uint32_t)(unsigned char)a[(p-a)^1];return c==0xab?0xbb:c==0xbb?0xab:c;}
static glyph_t *push(web_fonts_t *f,size_t n){
    if(n>=f->glyph_capacity){size_t c=f->glyph_capacity?f->glyph_capacity*2:256;glyph_t *g=realloc(f->glyphs,c*sizeof(*g));if(!g)return NULL;f->glyphs=g;f->glyph_capacity=c;}
    return &f->glyphs[n];
}
#ifdef MYOS_HAVE_HARFBUZZ
static size_t shape_run(web_fonts_t *f,size_t n,const entry_t *e,const char *s,size_t from,size_t to,size_t all,float scale,int reversed,int ligatures){
    instance_t *in=e->in;if(!in->hb){in->hb=hb_ft_font_create_referenced(in->ft);hb_font_set_scale(in->hb,(int)in->upem,(int)in->upem);hb_ft_font_set_load_flags(in->hb,FT_LOAD_NO_SCALE);hb_ot_font_set_funcs(in->hb);}
    hb_buffer_t *b=hb_buffer_create();hb_buffer_add_utf8(b,s,(int)all,(unsigned)from,(int)(to-from));
    hb_buffer_guess_segment_properties(b);hb_buffer_set_direction(b,reversed?HB_DIRECTION_RTL:HB_DIRECTION_LTR);
    hb_feature_t off[4]={{HB_TAG('k','e','r','n'),0,0,(unsigned)-1},{HB_TAG('l','i','g','a'),0,0,(unsigned)-1},{HB_TAG('c','l','i','g'),0,0,(unsigned)-1}};
    hb_shape(in->hb,b,f->kerning?off+1:off,f->kerning?(ligatures?0:2):3);
    unsigned count=0;hb_glyph_info_t *g=hb_buffer_get_glyph_infos(b,&count);hb_glyph_position_t *p=hb_buffer_get_glyph_positions(b,NULL);
    for(unsigned i=0;i<count;i++){
        glyph_t *o=push(f,n);if(!o)break;
        size_t at=g[i].cluster;uint32_t cp=next_cp(s,all,&at);
        *o=(glyph_t){.e=e,.glyph=g[i].codepoint,.cluster=g[i].cluster,.advance=(float)p[i].x_advance/in->upem*scale,.dx=(float)p[i].x_offset/in->upem*scale,.dy=(float)p[i].y_offset/in->upem*scale,.scale=scale,.space=cp==' '||cp==0xa0};
        if(invisible(cp)){o->glyph=0xffffffffu;o->advance=0;}
        n++;
    }
    hb_buffer_destroy(b);return n;
}
#endif
/* Fills f->glyphs, from left to right; advances are in ems. */
static size_t shape(web_fonts_t *f,const css_style_t *st,const char *s,size_t n,int reversed){
    set_t *set=find_set(f,st);if(!set)return 0;
    size_t count=0;const entry_t *e=NULL;
#ifdef MYOS_HAVE_HARFBUZZ
    if(!st->font_caps){
        size_t from=0;const entry_t *run=NULL;
        for(size_t at=0;at<n;){
            size_t start=at;uint32_t cp=next_cp(s,n,&at);if(run&&(invisible(cp)||cp==0x20||(cp>=0x300&&cp<0x370)))continue;
            e=choose(f,set,cp);if(!e)return 0;
            if(run&&e!=run){count=shape_run(f,count,run,s,from,start,n,1,reversed,st->letter_spacing==0);from=start;}
            run=e;
        }
        if(run){
            /* runs of a reversed text are in the wrong order when there are several */
            size_t first=count;count=shape_run(f,count,run,s,from,n,n,1,reversed,st->letter_spacing==0);
            if(reversed&&first){glyph_t *t=malloc(count*sizeof(*t));if(t){memcpy(t,f->glyphs+first,(count-first)*sizeof(*t));memcpy(t+count-first,f->glyphs,first*sizeof(*t));memcpy(f->glyphs,t,count*sizeof(*t));free(t);}}
        }
        return count;
    }
#endif
    uint32_t before=0;const entry_t *be=NULL;
    for(size_t at=0;at<n;){
        size_t start=at;uint32_t cp=next_cp(s,n,&at);float scale=1;
        if(invisible(cp))continue;
        if(st->font_caps){uint32_t u=upper(cp);if(u!=cp||st->font_caps==2){scale=0.7f;cp=u;}}
        if(reversed)cp=mirror(cp);
        e=choose(f,set,cp);if(!e)continue;
        uint32_t g=glyph_of(e->in,cp);glyph_t *o=push(f,count);if(!o)break;
        *o=(glyph_t){.e=e,.glyph=g,.cluster=(uint32_t)start,.advance=advance_of(e->in,g)*scale,.scale=scale,.space=cp==' '||cp==0xa0};
        if(f->kerning&&be==e&&before&&g&&FT_HAS_KERNING(e->in->ft)){
            FT_Vector k;if(!FT_Get_Kerning(e->in->ft,reversed?g:before,reversed?before:g,FT_KERNING_UNSCALED,&k)&&k.x)(reversed?o:&f->glyphs[count-1])->advance+=(float)k.x/e->in->upem*scale;
        }
        before=g;be=e;count++;
    }
    if(reversed)for(size_t i=0;i<count/2;i++){glyph_t t=f->glyphs[i];f->glyphs[i]=f->glyphs[count-1-i];f->glyphs[count-1-i]=t;}
    return count;
}
static float size_of(const css_style_t *s){return floorf(s->font_size*64)/64;} /* FreeType has no finer sizes, and browsers count with these */
float web_font_width(web_fonts_t *f,const css_style_t *s,const char *t,size_t n){
    size_t c=shape(f,s,t,n,0);double w=0;for(size_t i=0;i<c;i++)w+=f->glyphs[i].advance;
    return (float)(w*size_of(s));
}
static instance_t *first(web_fonts_t *f,const css_style_t *s){ /* of the font that has a space: it gives the metrics */
    set_t *set=find_set(f,s);const entry_t *e=set?choose(f,set,' '):NULL;return e?e->in:NULL;
}
void web_font_metrics(web_fonts_t *f,const css_style_t *s,float *ascent,float *descent,float *line,float *xh){
    instance_t *i=first(f,s);float z=size_of(s);if(!i){*ascent=roundf(z*0.9f);*descent=roundf(z*0.25f);*line=*ascent+*descent;*xh=z/2;return;}
    float up=(float)i->ft->ascender,down=-(float)i->ft->descender,gap=(float)(i->ft->height-i->ft->ascender+i->ft->descender);
    TT_OS2 *o=FT_Get_Sfnt_Table(i->ft,FT_SFNT_OS2);if(o&&o->version!=0xffff&&(o->fsSelection&128)&&(o->sTypoAscender||o->sTypoDescender)){up=o->sTypoAscender;down=-(float)o->sTypoDescender;gap=o->sTypoLineGap;}
    float k=z/i->upem,a=roundf(up*k),d=roundf(down*k);
    *ascent=a;*descent=d;*line=a+d+roundf(gap>0?gap*k:0);
    *xh=o&&o->version!=0xffff&&o->version>=2&&o->sxHeight>0?(float)o->sxHeight*k:z*0.5f;
}
void web_font_letters(web_fonts_t *f,const css_style_t *s,float *average,float *widest){
    instance_t *i=first(f,s);float z=size_of(s),k=i?z/i->upem:0;*average=z/2;*widest=z*2;if(!i)return;
    TT_OS2 *o=FT_Get_Sfnt_Table(i->ft,FT_SFNT_OS2);if(o&&o->version!=0xffff&&o->xAvgCharWidth>0)*average=(float)o->xAvgCharWidth*k;
    *average=fmaxf(*average,roundf(*average));*widest=fmaxf(roundf((float)(i->ft->bbox.xMax-i->ft->bbox.xMin)*k),*average);
}
void web_font_lines(web_fonts_t *f,const css_style_t *s,float *under,float *thick,float *through){
    instance_t *i=first(f,s);float z=s->font_size;*thick=z/10>1?z/10:1;*under=*thick;*through=z*0.3f;if(!i)return;
    float k=z/i->upem;if(i->ft->underline_thickness>0)*thick=(float)i->ft->underline_thickness*k;
    float middle=-(float)i->ft->underline_position*k;*under=middle-*thick/2;
    TT_OS2 *o=FT_Get_Sfnt_Table(i->ft,FT_SFNT_OS2);if(o&&o->version!=0xffff&&o->yStrikeoutPosition>0)*through=(float)o->yStrikeoutPosition*k;
}
/* ---- pixels ---- */
#define SLANT 0.25f
static float embolden(float px){ /* extra width of made-up bold letters */
    float k=px<=9?1.0f/24:px>=36?1.0f/32:1.0f/24+(px-9)/27*(1.0f/32-1.0f/24);return px*k;
}
static int outline(const glyph_t *g,float px){ /* in face->glyph, 26.6 */
    FT_Face ft=g->e->in->ft;if(FT_Set_Char_Size(ft,0,(FT_F26Dot6)(px*64),72,72)||FT_Load_Glyph(ft,g->glyph,FT_LOAD_NO_HINTING|FT_LOAD_NO_BITMAP)||ft->glyph->format!=FT_GLYPH_FORMAT_OUTLINE)return 0;
    FT_Outline *o=&ft->glyph->outline;
    if(g->e->bold){FT_Pos e=(FT_Pos)lrintf(embolden(px)*64);FT_Outline_Embolden(o,e);FT_Outline_Translate(o,-e/2,-e/2);}
    if(g->e->italic){FT_Matrix m={65536,(FT_Fixed)(SLANT*65536),0,65536};FT_Outline_Transform(o,&m);}
    return 1;
}
static const bitmap_t *bitmap(web_fonts_t *f,const glyph_t *g,float px,int sub){
    uint64_t key=1ull|(uint64_t)g->glyph<<1|(uint64_t)(sub&3)<<17|(uint64_t)g->e->bold<<19|(uint64_t)g->e->italic<<20|(uint64_t)((uint32_t)lrintf(px*16)&0x3fff)<<21|(uint64_t)g->e->in->id<<35;
    size_t at=(size_t)((key*0x9e3779b97f4a7c15ull)>>51)&(BITMAPS-1);
    for(unsigned k=0;k<16;k++){bitmap_t *b=&f->bitmaps[(at+k)&(BITMAPS-1)];if(b->key==key)return b;if(!b->key)break;}
    if(f->bitmap_bytes>16u<<20||f->bitmap_count>BITMAPS/2)drop_bitmaps(f);
    bitmap_t *b=&f->bitmaps[at];for(unsigned k=0;k<16;k++){bitmap_t *q=&f->bitmaps[(at+k)&(BITMAPS-1)];if(!q->key){b=q;break;}}
    if(b->key){f->bitmap_bytes-=(size_t)b->w*b->h;f->bitmap_count--;free(b->px);}
    *b=(bitmap_t){.key=key};f->bitmap_count++;
    if(!outline(g,px))return b;
    FT_GlyphSlot s=g->e->in->ft->glyph;if(sub)FT_Outline_Translate(&s->outline,sub*16,0);
    if(FT_Render_Glyph(s,FT_RENDER_MODE_NORMAL)||!s->bitmap.width||!s->bitmap.rows)return b;
    b->w=(uint16_t)s->bitmap.width;b->h=(uint16_t)s->bitmap.rows;b->left=(int16_t)s->bitmap_left;b->top=(int16_t)s->bitmap_top;
    b->px=malloc((size_t)b->w*b->h);if(!b->px){b->w=b->h=0;return b;}
    for(unsigned y=0;y<b->h;y++)memcpy(b->px+(size_t)y*b->w,s->bitmap.buffer+(ptrdiff_t)y*s->bitmap.pitch,b->w);
    f->bitmap_bytes+=(size_t)b->w*b->h;return b;
}
static int to_move(const FT_Vector *v,void *c){web_path_t *p=((void **)c)[0];const float *o=((void **)c)[1];if(p->open)web_path_close(p);web_path_move(p,o[0]+(float)v->x/64,o[1]-(float)v->y/64);return 0;}
static int to_line(const FT_Vector *v,void *c){web_path_t *p=((void **)c)[0];const float *o=((void **)c)[1];web_path_line(p,o[0]+(float)v->x/64,o[1]-(float)v->y/64);return 0;}
static int to_quad(const FT_Vector *a,const FT_Vector *v,void *c){web_path_t *p=((void **)c)[0];const float *o=((void **)c)[1];web_path_quad(p,o[0]+(float)a->x/64,o[1]-(float)a->y/64,o[0]+(float)v->x/64,o[1]-(float)v->y/64);return 0;}
static int to_cubic(const FT_Vector *a,const FT_Vector *b,const FT_Vector *v,void *c){web_path_t *p=((void **)c)[0];const float *o=((void **)c)[1];web_path_cubic(p,o[0]+(float)a->x/64,o[1]-(float)a->y/64,o[0]+(float)b->x/64,o[1]-(float)b->y/64,o[0]+(float)v->x/64,o[1]-(float)v->y/64);return 0;}
static float step(const glyph_t *g,const css_style_t *s,const web_run_t *r){ /* to the next letter */
    float w=g->advance*size_of(s)+s->letter_spacing;if(g->space)w+=s->word_spacing+(r?r->space:0);return w;
}
static void path_of(web_fonts_t *f,const css_style_t *s,size_t n,float x,float y,const web_run_t *r,float detail,web_path_t *out){
    static const FT_Outline_Funcs fn={to_move,to_line,to_quad,to_cubic,0,0};
    for(size_t i=0;i<n;i++){
        const glyph_t *g=&f->glyphs[i];
        if(g->glyph!=0xffffffffu&&outline(g,s->font_size*g->scale*detail)){
            web_path_t one={0};float zero[2]={0,0};void *c[2]={&one,zero};FT_Outline_Decompose(&g->e->in->ft->glyph->outline,&fn,c);web_path_close(&one);
            web_matrix_t m={1/detail,0,0,1/detail,x+g->dx*s->font_size,y-g->dy*s->font_size};web_path_add(out,&one,&m);web_path_free(&one);
        }
        x+=step(g,s,r);
    }
}
void web_font_box(web_fonts_t *f,const css_style_t *s,const char *t,size_t n,float out[4]){
    static const web_run_t plain;float x=0;int any=0;memset(out,0,4*sizeof(*out));
    for(size_t i=0,c=shape(f,s,t,n,0);i<c;i++){
        const glyph_t *g=&f->glyphs[i];
        if(g->glyph!=0xffffffffu&&outline(g,s->font_size*g->scale)){
            FT_BBox b;FT_Outline_Get_CBox(&g->e->in->ft->glyph->outline,&b);float at=x+g->dx*s->font_size,up=g->dy*s->font_size;
            if(b.xMax>b.xMin){
                float q[4]={at+floorf((float)b.xMin/64),-up-ceilf((float)b.yMax/64),at+ceilf((float)b.xMax/64),-up-floorf((float)b.yMin/64)};
                for(int k=0;k<4;k++)out[k]=!any?q[k]:k<2?fminf(out[k],q[k]):fmaxf(out[k],q[k]);
                any=1;
            }
        }
        x+=step(g,s,&plain);
    }
}
void web_font_path(web_fonts_t *f,const css_style_t *s,const char *t,size_t n,float x,float y,const web_run_t *r,web_path_t *out){
    size_t c=shape(f,s,t,n,r&&r->reversed);float z=s->font_size;path_of(f,s,c,x,y,r,z>0&&z<100?100/z:1,out);
}
void web_font_draw(web_fonts_t *f,web_surface_t *to,const web_clip_t *clip,const web_matrix_t *m,const css_style_t *s,const char *t,size_t n,float x,float y,const web_run_t *r,const web_brush_t *b,int op){
    size_t c=shape(f,s,t,n,r&&r->reversed);float size=s->font_size*(float)m->a;if(!c)return;
    if(m->b!=0||m->c!=0||m->a!=m->d||m->a<=0||size>200){
        web_path_t p={0};float px=s->font_size*(float)web_matrix_scale(m);path_of(f,s,c,x,y,r,px>0&&px<100?100/s->font_size:1,&p);
        web_fill_path(to,clip,&p,m,0,b,op);web_path_free(&p);return;
    }
    double px,py;web_matrix_point(m,x,y,&px,&py);int base=(int)floor(py+0.5);
    for(size_t i=0;i<c;i++){
        const glyph_t *g=&f->glyphs[i];
        if(g->glyph!=0xffffffffu&&!(g->space&&g->glyph<5)&&size*g->scale>=0.5f){
            double at=px+g->dx*size+0.125;int left=(int)floor(at),sub=(int)((at-left)*4);
            const bitmap_t *k=bitmap(f,g,size*g->scale,sub);
            if(k->px)web_fill_mask(to,clip,left+k->left,base-(int)lrintf(g->dy*size)-k->top,k->w,k->h,k->px,k->w,b,op);
        }
        px+=step(g,s,r)*m->a;
    }
}
unsigned web_font_gaps(web_fonts_t *f,const css_style_t *s,const char *t,size_t n,const web_run_t *r,float scale,float y0,float y1,float *out,unsigned max){
    size_t c=shape(f,s,t,n,r&&r->reversed);float x=0,size=s->font_size*scale;unsigned k=0;if(size>200)return 0;
    for(size_t i=0;i<c&&k+2<=max;i++){
        const glyph_t *g=&f->glyphs[i];
        if(g->glyph!=0xffffffffu&&!g->space&&size*g->scale>=4){
            const bitmap_t *b=bitmap(f,g,size*g->scale,0);int from=(int)floorf(y0*scale)+b->top,to=(int)ceilf(y1*scale)+b->top,lo=b->w,hi=-1;
            if(b->px&&to>0&&from<b->h){
                if(from<0)from=0;if(to>b->h)to=b->h;
                for(int y=from;y<to;y++)for(int q=0;q<b->w;q++)if(b->px[y*b->w+q]>40){if(q<lo)lo=q;if(q>hi)hi=q;}
                if(hi>=lo){float a=x+(float)(b->left+lo)/scale,z=x+(float)(b->left+hi+1)/scale;if(k&&a<=out[k-1])out[k-1]=z;else{out[k++]=a;out[k++]=z;}}
            }
        }
        x+=step(g,s,r);
    }
    return k;
}
