/* SVG static raster fallback. No scripts, network, external resources or fonts. */
#include "svg.h"
#include <stdlib.h>
#include <string.h>
#include <math.h>
#define NANOSVG_IMPLEMENTATION
#include "vendor/nanosvg.h"
#define NANOSVGRAST_IMPLEMENTATION
#include "vendor/nanosvgrast.h"

static int sane(float f){return isfinite(f) && fabsf(f)<=65536.0f;}
typedef struct {const char *name,*content;const char **attrs;int child,next;} svg_node_t;
typedef struct {svg_node_t nodes[1024];int stack[64],last[64];unsigned count,depth,failed;} svg_tree_t;
static const char *svg_attr(const svg_node_t *n,const char *key){
    if(n->attrs)for(unsigned i=0;n->attrs[i];i+=2)if(!strcmp(n->attrs[i],key))return n->attrs[i+1];return NULL;
}
static void svg_record(void *opaque,const char *name,const char **attrs){
    svg_tree_t *t=opaque;if(t->failed)return;
    if(t->count==1024||t->depth==64){t->failed=1;return;}
    unsigned idx=t->count++,depth=t->depth;
    svg_node_t *n=&t->nodes[idx];n->name=name;n->next=n->child=-1;
    unsigned count=0;while(attrs[count]&&count<254)count+=2;
    n->attrs=calloc(count+2,sizeof(*n->attrs));if(!n->attrs){t->failed=1;return;}
    memcpy(n->attrs,attrs,count*sizeof(*attrs));
    if(depth){
        svg_node_t *parent=&t->nodes[t->stack[depth-1]];
        if(parent->child<0)parent->child=(int)idx;else t->nodes[t->last[depth-1]].next=(int)idx;
        t->last[depth-1]=(int)idx;
    }
    t->stack[depth]=(int)idx;t->last[depth]=-1;t->depth++;
}
static void svg_end(void *opaque,const char *name){
    svg_tree_t *t=opaque;if(t->failed)return;
    if(!t->depth||strcmp(t->nodes[t->stack[t->depth-1]].name,name)){t->failed=1;return;}t->depth--;
}
static void svg_content(void *opaque,const char *text){
    svg_tree_t *t=opaque;if(t->depth&&!t->failed)t->nodes[t->stack[t->depth-1]].content=text;
}
static int svg_find(svg_tree_t *t,const char *id){
    if(!id||*id!='#'||!id[1]||strlen(id)>64)return -1;
    for(unsigned i=0;i<t->count;i++){const char *s=svg_attr(&t->nodes[i],"id");if(s&&!strcmp(s,id+1))return (int)i;}return -1;
}
static int svg_shape(const char *s){
    return !strcmp(s,"path")||!strcmp(s,"rect")||!strcmp(s,"circle")||!strcmp(s,"ellipse")||!strcmp(s,"line")||!strcmp(s,"polygon")||!strcmp(s,"polyline");
}
typedef struct {unsigned visits;size_t bytes;int path[48];} svg_replay_t;
static void svg_replay(NSVGparser *p,svg_tree_t *t,int index,svg_replay_t *b,unsigned depth,int referenced,int defs,uint32_t color,const char *fill,const char *stroke){
    if(index<0||depth>=48||b->visits>=2048||b->bytes>524288)return;
    for(unsigned i=0;i<depth;i++)if(b->path[i]==index)return;
    b->path[depth]=index;b->visits++;
    svg_node_t *n=&t->nodes[index];const char *tag=n->name;
    for(unsigned i=0;n->attrs[i];i++)b->bytes+=strlen(n->attrs[i]);
    if(b->bytes>524288)return;
    if(!strcmp(tag,"use")&&!defs){
        const char *href=svg_attr(n,"href");if(!href)href=svg_attr(n,"xlink:href");
        int target=svg_find(t,href);if(target<0)return;
        nsvg__pushAttr(p);nsvg__parseAttribs(p,n->attrs);
        float x=0,y=0,xf[6];const char *sx=svg_attr(n,"x"),*sy=svg_attr(n,"y");
        if(sx)x=nsvg__parseCoordinate(p,sx,0,nsvg__actualWidth(p));if(sy)y=nsvg__parseCoordinate(p,sy,0,nsvg__actualHeight(p));
        nsvg__xformSetTranslation(xf,x,y);nsvg__xformPremultiply(nsvg__getAttr(p)->xform,xf);
        svg_replay(p,t,target,b,depth+1,1,0,color,NULL,NULL);
        nsvg__popAttr(p);return;
    }
    if(!strcmp(tag,"symbol")&&!referenced)return;
    int group=!strcmp(tag,"g")||!strcmp(tag,"symbol");
    int root=!strcmp(tag,"svg")&&depth==0;
    int grad=!strcmp(tag,"linearGradient")||!strcmp(tag,"radialGradient")||!strcmp(tag,"stop");
    int style=!strcmp(tag,"style"),definition=!strcmp(tag,"defs");
    if(defs&&!grad&&!style&&!definition)return;
    if(!group&&!root&&!grad&&!style&&!definition&&!svg_shape(tag))return;
    if(group){nsvg__pushAttr(p);nsvg__parseAttribs(p,n->attrs);}
    else if(root){
        nsvg__getAttr(p)->currentColor=NSVG_RGB((color>>16)&255,(color>>8)&255,color&255);
        nsvg__parseSVG(p,n->attrs);
        if(fill&&*fill)nsvg__parseAttr(p,"fill",fill);
        if(stroke&&*stroke)nsvg__parseAttr(p,"stroke",stroke);
    }else if(!definition)nsvg__startElement(p,tag,n->attrs);
    if(style&&n->content)nsvg__content(p,n->content);
    for(int child=n->child;child>=0;child=t->nodes[child].next)svg_replay(p,t,child,b,depth+1,referenced,defs||definition,color,NULL,NULL);
    if(group)nsvg__popAttr(p);else if(!root&&!definition)nsvg__endElement(p,tag);
}
static NSVGimage *svg_parse(char *input,uint32_t color,const char *fill,const char *stroke){
    svg_tree_t *t=calloc(1,sizeof(*t));if(!t)return NULL;
    nsvg__parseXML(input,svg_record,svg_end,svg_content,t);
    NSVGimage *image=NULL;
    if(!t->failed&&!t->depth&&t->count&&!strcmp(t->nodes[0].name,"svg")){
        NSVGparser *p=nsvg__createParser();
        if(p){p->dpi=96.0f;svg_replay_t b={0};svg_replay(p,t,0,&b,0,0,0,color,fill,stroke);
            nsvg__createGradients(p);nsvg__scaleToViewbox(p,"px");image=p->image;p->image=NULL;nsvg__deleteParser(p);}
    }
    for(unsigned i=0;i<t->count;i++)free(t->nodes[i].attrs);free(t);return image;
}
int web_svg_decode_styled(const void *data,size_t n,size_t budget,gd_rgba_t *out,uint32_t color,const char *fill,const char *stroke) {
    if(!out || !data || !n || n>131072 || !budget || memchr(data,0,n))return -1;
    /* Limit parser work before allocating its intermediate path geometry. */
    const unsigned char *bytes=data;
    size_t tags=0;
    for(size_t i=0;i<n;i++)if(bytes[i]=='<' && ++tags>1024)return -1;
    char *copy=malloc(n+1);
    if(!copy)return -1;
    memcpy(copy,data,n);copy[n]=0;
    NSVGimage *image=svg_parse(copy,color,fill,stroke);
    free(copy);
    if(!image)return -1;
    int rc=-1;
    if(!sane(image->width)||!sane(image->height)||image->width<=0||image->height<=0)goto done;
    size_t points=0,shapes=0;
    for(NSVGshape *s=image->shapes;s;s=s->next){
        if(++shapes>512 || !sane(s->strokeWidth) || s->strokeWidth>2048)goto done;
        for(NSVGpath *p=s->paths;p;p=p->next){
            if(p->npts<0 || (size_t)p->npts>16384-points)goto done;
            points+=(size_t)p->npts;
            for(int i=0;i<p->npts*2;i++)if(!sane(p->pts[i]))goto done;
        }
    }
    float scale=fminf(1.0f,fminf(1024.0f/image->width,1024.0f/image->height));
    unsigned w=(unsigned)ceilf(image->width*scale),h=(unsigned)ceilf(image->height*scale);
    while((size_t)w*h>budget && (w>1||h>1)){
        scale*=0.5f;w=(unsigned)ceilf(image->width*scale);h=(unsigned)ceilf(image->height*scale);
    }
    if(!w||!h||(size_t)w*h>budget)goto done;
    NSVGrasterizer *r=nsvgCreateRasterizer();
    if(!r)goto done;
    unsigned char *pixels=calloc((size_t)w*h,4);
    if(pixels){
        nsvgRasterize(r,image,0,0,scale,pixels,(int)w,(int)h,(int)w*4);
        *out=(gd_rgba_t){w,h,pixels};rc=0;
    }
    nsvgDeleteRasterizer(r);
done:
    nsvgDelete(image);return rc;
}

int web_svg_decode(const void *data,size_t n,size_t budget,gd_rgba_t *out){return web_svg_decode_styled(data,n,budget,out,0,NULL,NULL);}
