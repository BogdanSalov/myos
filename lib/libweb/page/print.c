/* A page on paper: laid out again for `print` on sheets of A4, cut between
 * lines, and written as a PDF with a picture of every sheet. */
#include "page.h"
#include "../script/script.h"
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <zlib.h>

enum { PAPER_W=794, PAPER_H=1123, EDGE=38, FINE=2, MOST=300 }; /* CSS pixels of A4; pixels in one; sheets */
typedef struct { float from,to; } keep_t; /* what is not cut; to<from: a sheet has to end at `from` */
typedef struct { keep_t *v; size_t count,room; } keeps_t;
static void keep(keeps_t *k,float from,float to){if(!WEB_GROW(k->v,k->room,k->count+1))k->v[k->count++]=(keep_t){from,to};}
static void collect(keeps_t *k,const web_box_t *b){
    const css_style_t *s=b->style;if(b->inner==BOX_TEXT||b->inner==BOX_BREAK||s->position==CSS_FIXED)return;
    if(b->inner!=BOX_INLINE&&!b->is_root){
        if(s->break_before>1)keep(k,b->ay,-1);
        if(s->break_after>1)keep(k,b->ay+b->h,-1);
        if(b->inner==BOX_REPLACED||b->inner==BOX_ROW||b->control||s->break_inside)keep(k,b->ay,b->ay+b->h);
        if(b->inner==BOX_REPLACED)return;
    }
    for(uint32_t i=0;i<b->line_count;i++)keep(k,b->ay+b->lines[i].y,b->ay+b->lines[i].y+b->lines[i].h);
    for(const web_box_t *c=b->first;c;c=c->next)collect(k,c);
}
static float cut(const keeps_t *k,float from,float room){ /* where the sheet that starts at `from` ends */
    float end=from+room;for(size_t i=0;i<k->count;i++)if(k->v[i].to<k->v[i].from&&k->v[i].from>from+1&&k->v[i].from<end)end=k->v[i].from;
    float z=end;for(int again=1;again;){again=0;for(size_t i=0;i<k->count;i++){const keep_t *q=&k->v[i];if(q->from<z-0.5f&&q->to>z+0.5f&&q->from>from+1&&q->to-q->from<=room){z=q->from;again=1;}}}
    return z>from+room/8?z:end;
}
static int sheet(FILE *f,const web_surface_t *s,long *at){ /* as the object of a picture */
    size_t row=(size_t)s->width*3,raw=row*(size_t)s->height;uLong n=compressBound((uLong)raw);uint8_t *b=malloc(raw),*z=malloc(n);int ok=0;
    if(b&&z){
        for(int y=0;y<s->height;y++)for(int x=0;x<s->width;x++){uint32_t c=s->px[(size_t)y*(size_t)s->stride+(size_t)x];uint8_t *o=b+(size_t)y*row+(size_t)x*3;o[0]=(uint8_t)(c>>16);o[1]=(uint8_t)(c>>8);o[2]=(uint8_t)c;}
        if(compress2(z,&n,b,(uLong)raw,4)==Z_OK){
            *at=ftell(f);fprintf(f,"<</Type/XObject/Subtype/Image/Width %d/Height %d/ColorSpace/DeviceRGB/BitsPerComponent 8/Filter/FlateDecode/Length %lu>>stream\n",s->width,s->height,(unsigned long)n);
            ok=fwrite(z,1,n,f)==n;fputs("\nendstream endobj\n",f);
        }
    }
    free(b);free(z);return ok;
}
static char *paper(web_page_t *p,size_t *size){
    float all_w=0,all=0;web_scene_extent(p->scene,&all_w,&all);keeps_t k={0};collect(&k,p->tree->root);
    float shrink=all_w>p->width?max_f(p->width/all_w,0.4f):1,room=p->height/shrink,at=0;char *out=NULL;FILE *f=open_memstream(&out,size);long *where=calloc(MOST*3+3,sizeof(*where));int n=0;
    web_surface_t s;int w=(PAPER_W-2*EDGE)*FINE,h=(PAPER_H-2*EDGE)*FINE;if(!f||!where||!web_surface_init(&s,w,h)){if(f)fclose(f);free(out);free(where);free(k.v);return NULL;}
    fputs("%PDF-1.4\n%\xe2\xe3\xcf\xd3\n",f);
    while(n<MOST&&(!n||at<all-1)){ /* objects: 1 the catalog, 2 the pages, then three for each sheet */
        float end=cut(&k,at,room);if(end>all)end=all;
        for(int y=0;y<h;y++)for(int x=0;x<w;x++)s.px[(size_t)y*(size_t)s.stride+(size_t)x]=0xffffffffu;
        web_look_t look={.zoom=FINE*shrink,.scroll_y=at,.canvas=0xffffffffu};web_clip_t c={0,0,w,(int)ceilf((end-at)*look.zoom),NULL,0};if(c.y1>h)c.y1=h;
        web_scene_draw(p->scene,&s,&c,&look);int id=3+n*3;char draw[100];int m=snprintf(draw,sizeof(draw),"q %.2f 0 0 %.2f %.2f %.2f cm /P Do Q",(PAPER_W-2*EDGE)*0.75,(PAPER_H-2*EDGE)*0.75,EDGE*0.75,EDGE*0.75);
        where[id]=ftell(f);fprintf(f,"%d 0 obj<</Type/Page/Parent 2 0 R/MediaBox[0 0 %.2f %.2f]/Resources<</XObject<</P %d 0 R>>>>/Contents %d 0 R>>endobj\n",id,PAPER_W*0.75,PAPER_H*0.75,id+2,id+1);
        where[id+1]=ftell(f);fprintf(f,"%d 0 obj<</Length %d>>stream\n%s\nendstream endobj\n",id+1,m,draw);
        where[id+2]=ftell(f);fprintf(f,"%d 0 obj",id+2);long data;n++;if(!sheet(f,&s,&data))break;
        at=end;
    }
    where[1]=ftell(f);fputs("1 0 obj<</Type/Catalog/Pages 2 0 R>>endobj\n",f);
    where[2]=ftell(f);fprintf(f,"2 0 obj<</Type/Pages/Count %d/Kids[",n);for(int i=0;i<n;i++)fprintf(f,"%d 0 R ",3+i*3);
    fputs("]>>endobj\n",f);
    long table=ftell(f);fprintf(f,"xref\n0 %d\n0000000000 65535 f \n",3+n*3);for(int i=1;i<3+n*3;i++)fprintf(f,"%010ld 00000 n \n",where[i]);
    fprintf(f,"trailer<</Size %d/Root 1 0 R>>\nstartxref\n%ld\n%%%%EOF\n",3+n*3,table);
    web_surface_free(&s);free(where);free(k.v);int bad=ferror(f);if(fclose(f)||bad){free(out);return NULL;}
    return out;
}
static void print(void *ctx){
    web_page_t *p=ctx;if(!web_page_alive(p)||p->printing!=1)return;
    if(!p->loaded)return; /* web_page_print_later() comes again */
    web_event(p,NULL,"beforeprint",0);
    float w=p->width,h=p->height,k=p->scale,x=p->scroll_x,y=p->scroll_y;
    p->printing=2;p->width=PAPER_W-2*EDGE;p->height=PAPER_H-2*EDGE;p->scale=FINE;web_page_dirty(p,WEB_DIRTY_MEDIA|WEB_DIRTY_TREE|WEB_DIRTY_PAINT);web_page_update(p);
    size_t n=0;char *data=p->scene&&p->tree?paper(p,&n):NULL;
    p->printing=0;p->width=w;p->height=h;p->scale=k;p->scroll_x=x;p->scroll_y=y;web_page_dirty(p,WEB_DIRTY_MEDIA|WEB_DIRTY_TREE|WEB_DIRTY_PAINT);web_page_update(p);
    web_event(p,NULL,"afterprint",0);if(!data)return;
    char name[200];snprintf(name,sizeof(name),"%.*s.pdf",190,p->title&&*p->title?p->title:"page");for(char *c=name;*c;c++)if(strchr("/\\:*?\"<>|\n\r\t",*c))*c='-';
    web_request_t r={.kind=WEB_ASK_DOWNLOAD,.url=p->url,.text=name,.data=data,.size=n};web_view_ask(p->view,&r,NULL,NULL);free(data);
}
void web_page_print(web_page_t *p){if(p->printing)return;p->printing=1;web_view_post(p->view,print,p);}
void web_page_print_later(web_page_t *p){if(p->printing==1)web_view_post(p->view,print,p);}
