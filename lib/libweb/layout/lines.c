#include <web.h>
#include <stdlib.h>
#include <string.h>

void web_layout_free(web_layout_t *l) {
    if(l) { free(l->lines); free(l->boxes);free(l->paint); memset(l,0,sizeof(*l)); }
}
static size_t next(const char *s,size_t at,size_t n) {
    at++;
    while(at<n && ((unsigned char)s[at]&0xc0)==0x80) at++;
    return at;
}
static int push(web_layout_t *l,web_line_t fragment) {
    if(l->count==WEB_LINE_MAX) { l->truncated=1; return 1; }
    if(l->count==l->capacity) {
        size_t cap=l->capacity?l->capacity*2:64;
        web_line_t *p=realloc(l->lines,cap*sizeof(*p));
        if(!p) return -1;
        l->lines=p; l->capacity=cap;
    }
    l->lines[l->count++]=fragment;
    return 0;
}
typedef struct {size_t lf,le,bf,be;int h;} flow_atom_t;
typedef struct {
    web_layout_t *out;
    flow_atom_t *atoms;size_t atom_count,atom_capacity;
    int width,x,y,height,zoom,ox,oy,align,nowrap;
    size_t first;
} flow_t;
static void end_line(flow_t *f,int gap) {
    /* Bottom align differently sized runs and images on one line. */
    int spare=f->width-f->x;
    int shift=spare>0?(f->align==WEB_ALIGN_CENTER?spare/2:f->align==WEB_ALIGN_RIGHT?spare:0):0;
    size_t atom=0;
    for(size_t i=f->first;i<f->out->count;i++){
        while(atom<f->atom_count&&i>=f->atoms[atom].le)atom++;
        if(atom<f->atom_count&&i>=f->atoms[atom].lf)continue;
        f->out->lines[i].x+=shift;
        int extra=f->height-f->out->lines[i].h;
        f->out->lines[i].y=f->oy+f->y+(f->out->lines[i].vertical_align==1?0:f->out->lines[i].vertical_align==2?extra/2:extra);
    }
    for(size_t i=0;i<f->atom_count;i++){
        flow_atom_t *a=&f->atoms[i];int dy=f->height-a->h;
        for(size_t j=a->lf;j<a->le;j++)if(f->out->lines[j].position!=WEB_POSITION_FIXED){f->out->lines[j].x+=shift;f->out->lines[j].y+=dy;f->out->lines[j].pin_origin+=dy;}
        for(size_t j=a->bf;j<a->be;j++)if(f->out->boxes[j].position!=WEB_POSITION_FIXED){f->out->boxes[j].x+=shift;f->out->boxes[j].y+=dy;f->out->boxes[j].pin_origin+=dy;}
    }
    f->atom_count=0;
    f->y+=f->height;
    if(f->y && gap==2) f->y+=8*f->zoom;
    f->x=0; f->height=0; f->first=f->out->count;
}
static int fragment(flow_t *f,size_t b,size_t at,size_t n,int w,int h,int align,int vertical_align) {
    if(!f->nowrap&&w>f->width) w=f->width;
    if(w<1) w=1;
    if(!f->nowrap&&f->x && w>f->width-f->x) end_line(f,0);
    if(f->first==f->out->count)f->align=align;
    int rc=push(f->out,(web_line_t){.block=b,.start=at,.length=n,.x=f->ox+f->x,.y=f->oy+f->y,.w=w,.h=h,.vertical_align=vertical_align});
    if(!rc) {
        f->x+=w;
        if(h>f->height) f->height=h;
    }
    return rc;
}
static int measured(web_measure_t measure,void *ctx,const char *s,size_t n,int scale) {
    char buf[256];
    memcpy(buf,s,n); buf[n]=0;
    int w=measure(buf,scale,ctx);
    return w>0?w:1;
}
static int styled_measure(web_layout_t *out,web_measure_t measure,void *ctx,const web_block_t *b,const char *s,size_t n,int scale,int zoom){
    if(!out->style_measure)return measured(measure,ctx,s,n,scale);
    char text[256];memcpy(text,s,n);text[n]=0;
    int w=out->style_measure(text,b,zoom,ctx);return w>0?w:1;
}
static int layout_range(const web_page_t *,size_t,size_t,int,int,web_measure_t,void *,
                        web_layout_t *,int,int,unsigned,int *);
static int minimum(int a,int b){return a<b?a:b;}
static int maximum(int a,int b){return a>b?a:b;}
static size_t item_end(const web_page_t *p,size_t i,size_t stop) {
    const web_block_t *b=&p->blocks[i];
    return b->box_kind==1 && b->box_end>i && b->box_end<stop?b->box_end+1:i+1;
}
static int visible_item(const web_block_t *v) {
    return v->box_kind==1 || v->control || v->pixels.rgba || (v->text && v->text[strspn(v->text," ")]);
}
static int add_box(web_layout_t *out,web_box_rect_t rect,size_t *index) {
    if(out->box_count>=WEB_BLOCK_MAX){out->truncated=1;return 1;}
    if(out->box_count==out->box_capacity) {
        size_t cap=out->box_capacity?out->box_capacity*2:32;
        web_box_rect_t *v=realloc(out->boxes,cap*sizeof(*v));
        if(!v)return -1;
        out->boxes=v;out->box_capacity=cap;
    }
    *index=out->box_count;out->boxes[out->box_count++]=rect;return 0;
}
static void shift_range(web_layout_t *out,size_t first,size_t boxes,int dx,int dy) {
    for(size_t i=first;i<out->count;i++)if(out->lines[i].position!=WEB_POSITION_FIXED){out->lines[i].x+=dx;out->lines[i].y+=dy;out->lines[i].pin_origin+=dy;}
    for(size_t i=boxes;i<out->box_count;i++)if(out->boxes[i].position!=WEB_POSITION_FIXED){out->boxes[i].x+=dx;out->boxes[i].y+=dy;out->boxes[i].pin_origin+=dy;}
}
static int scaled_value(int value,int scale){
    int64_t v=(int64_t)value*scale/1000;return v>1000000?1000000:v< -1000000?-1000000:(int)v;
}
static void scale_geometry(web_layout_t *out,size_t first,size_t ri,int ox,int oy,int scale){
    for(size_t i=first;i<out->count;i++){
        web_line_t *v=&out->lines[i];if(v->position==WEB_POSITION_FIXED)continue;
        v->x=ox+scaled_value(v->x-ox,scale);v->y=oy+scaled_value(v->y-oy,scale);v->pin_origin=oy+scaled_value(v->pin_origin-oy,scale);
        v->w=maximum(1,scaled_value(v->w,scale));v->h=maximum(1,scaled_value(v->h,scale));
        v->visual_scale=minimum(16000,maximum(63,scaled_value(v->visual_scale?v->visual_scale:1000,scale)));
    }
    for(size_t i=ri;i<out->box_count;i++){
        web_box_rect_t *v=&out->boxes[i];if(v->position==WEB_POSITION_FIXED)continue;
        v->x=ox+scaled_value(v->x-ox,scale);v->y=oy+scaled_value(v->y-oy,scale);v->pin_origin=oy+scaled_value(v->pin_origin-oy,scale);
        v->w=maximum(1,scaled_value(v->w,scale));v->h=maximum(1,scaled_value(v->h,scale));
        v->scroll_max_x=scaled_value(v->scroll_max_x,scale);v->scroll_max_y=scaled_value(v->scroll_max_y,scale);
        v->radius=minimum(256,scaled_value(v->radius,scale));v->border=scaled_value(v->border,scale);
        for(unsigned j=0;j<4;j++){v->corners[j]=minimum(256,scaled_value(v->corners[j],scale));v->border_sides[j]=scaled_value(v->border_sides[j],scale);}
    }
}
static int layout_table(const web_page_t *,size_t,size_t,int,int,web_measure_t,void *,web_layout_t *,int,int,unsigned,int *);
static int intrinsic(const web_page_t *p,size_t start,size_t stop,int mode,int zoom,web_measure_t measure,void *ctx,web_layout_t *out){
    int widest=1,line=0;
    for(size_t i=start;i<stop;i++){
        const web_block_t *b=&p->blocks[i];if(b->break_before){widest=maximum(widest,line);line=0;}
        if(b->box_kind||!b->text)continue;
        int width=0;
        if(b->pixels.rgba)width=b->box.width&&!b->box.width_percent?b->box.width*zoom:(int)b->pixels.width*zoom;
        else if(b->control)width=b->box.width&&!b->box.width_percent?b->box.width*zoom:120*zoom;
        else{
            size_t n=strlen(b->text);for(size_t k=0;k<n;){
                size_t e=k;while(e<n&&e-k<240&&(!mode||b->text[e]!=' '))e=next(b->text,e,n);
                if(e==k){e++;k=e;continue;}
                int w=styled_measure(out,measure,ctx,b,b->text+k,e-k,b->scale,zoom);
                if(mode==1)widest=maximum(widest,w);else width+=w;k=e;
            }
        }
        if(mode==1)widest=maximum(widest,width);else line=minimum(32768,line+width);
    }
    return maximum(widest,line);
}
static int layout_box(const web_page_t *p,size_t start,size_t stop,int available,int zoom,
                      web_measure_t measure,void *ctx,web_layout_t *out,int x,int y,unsigned depth,int *height,int flex_item) {
    if(depth>64){out->truncated=1;return 1;}
    const web_block_t *node=&p->blocks[start];
    const web_box_style_t *b=&node->box;
    int ml=minimum(b->margin[3]*zoom,available-1),mr=minimum(b->margin[1]*zoom,available-1-ml);
    int mt=b->margin[0]*zoom,mb=b->margin[2]*zoom;
    int outer=maximum(1,available-ml-mr);
    int edges[4];uint32_t colors[4];
    for(unsigned i=0;i<4;i++){
        edges[i]=((b->border_mask&(1u<<i))?b->border_sides[i]:b->border)*zoom;
        colors[i]=(b->border_color_mask&(1u<<i))?b->border_colors[i]:b->border_color;
    }
    edges[3]=minimum(edges[3],outer-1);edges[1]=minimum(edges[1],outer-1-edges[3]);
    int horizontal=edges[3]+edges[1],vertical_border=edges[0]+edges[2];
    int border=edges[0]==edges[1]&&edges[0]==edges[2]&&edges[0]==edges[3]?edges[0]:0;
    int pl=minimum(b->padding[3]*zoom,outer-1-horizontal);
    int pr=minimum(b->padding[1]*zoom,outer-1-horizontal-pl);
    int pt=b->padding[0]*zoom,pb=b->padding[2]*zoom;
    int deco=pl+pr+horizontal;
    if(b->width && !flex_item) {
        int wanted=b->width_percent?available*b->width/100:b->width*zoom;
        if(!b->border_box)wanted+=deco;
        outer=maximum(deco+1,minimum(outer,wanted));
    }
    if(b->has_max_width) {
        int cap=b->max_width_percent?available*b->max_width/100:b->max_width*zoom;
        if(!b->border_box)cap+=deco;
        outer=maximum(deco+1,minimum(outer,cap));
    }
    if(b->min_width){int floor=b->min_width_percent?available*b->min_width/100:b->min_width*zoom;if(!b->border_box)floor+=deco;outer=maximum(outer,minimum(available-ml-mr,floor));}
    if(b->intrinsic_width&&!flex_item){int wanted=intrinsic(p,start+1,stop,b->intrinsic_width==1?1:0,zoom,measure,ctx,out)+deco;outer=maximum(deco+1,minimum(outer,wanted));}
    int spare=maximum(0,available-ml-mr-outer);
    if(b->auto_margin & (1u<<3)) ml+=(b->auto_margin & (1u<<1))?spare/2:spare;
    int content=maximum(1,outer-deco),cx=x+ml+pl+edges[3],cy=y+mt+pt+edges[0];
    size_t ri=0,first=out->count;
    int rc=add_box(out,(web_box_rect_t){.x=x+ml,.y=y+mt,.w=outer,.h=0,.border=border,
                                      .background=node->background,.border_color=b->border_color,
                                      .radius=b->radius*zoom,.hidden=node->hidden,.block=start},&ri);
    if(rc)return rc;
    for(unsigned i=0;i<4;i++){out->boxes[ri].corners[i]=((b->corner_mask&(1u<<i))?b->corners[i]:b->radius)*zoom;out->boxes[ri].border_sides[i]=edges[i];out->boxes[ri].border_colors[i]=colors[i];}
    out->boxes[ri].background_alpha=node->background_alpha;out->boxes[ri].background_alpha_set=node->background_alpha_set;
    out->boxes[ri].opacity_set=b->opacity_set;out->boxes[ri].opacity=b->opacity;
    out->boxes[ri].affine_set=b->affine_set;memcpy(out->boxes[ri].affine,b->affine,sizeof(b->affine));out->boxes[ri].affine[4]*=zoom;out->boxes[ri].affine[5]*=zoom;
    out->boxes[ri].origin_x=b->origin_set?b->origin_x:50;out->boxes[ri].origin_y=b->origin_set?b->origin_y:50;
    out->boxes[ri].gradient=b->gradient;out->boxes[ri].gradient_start=b->gradient_start;out->boxes[ri].gradient_end=b->gradient_end;
    out->boxes[ri].shadow=b->shadow;out->boxes[ri].shadow_x=b->shadow_x*zoom;out->boxes[ri].shadow_y=b->shadow_y*zoom;
    out->boxes[ri].shadow_blur=b->shadow_blur*zoom;out->boxes[ri].shadow_color=b->shadow_color;
    int rowgap=b->row_gap_set?b->row_gap:b->gap,colgap=b->column_gap_set?b->column_gap:b->gap;
    int previous_height=out->containing_height;
    int bh=b->height_percent?(previous_height>0?previous_height*b->height/100:0):b->height*zoom;
    int mh=b->min_height_percent?(previous_height>0?previous_height*b->min_height/100:0):b->min_height*zoom;
    int maxh=b->max_height_percent?(previous_height>0?previous_height*b->max_height/100:0):b->max_height*zoom;
    out->containing_height=bh?maximum(0,bh-(b->border_box?pt+pb+vertical_border:0)):0;
    int used=0;
    if(b->mode==WEB_BOX_TABLE) {
        rc=layout_table(p,start+1,stop,content,zoom,measure,ctx,out,cx,cy,depth+1,&used);
        if(rc)return rc;
    } else if(b->mode==WEB_BOX_FLEX_ROW) {
        /* Bounded single-line flex sizing. Explicit widths are the basis;
         * unspecified items share the remaining space in the reader fallback. */
        typedef struct {size_t start,end,lf,bf;int basis,w,h,grow,shrink;} item_t;
        size_t count=0;
        for(size_t i=start+1;i<stop;i=item_end(p,i,stop))
            if(visible_item(&p->blocks[i]))count++;
        if(count>0) {
            item_t *items=calloc(count,sizeof(*items));
            if(!items)return -1;
            size_t n=0;int gap=minimum(colgap*zoom,count>1?maximum(0,content-(int)count)/((int)count-1):0);
            int space=maximum(1,content-gap*((int)count-1)),sum=0,autos=0;
            int64_t grows=0,shrinks=0;
            for(size_t i=start+1;i<stop && n<count;i=item_end(p,i,stop)) {
                if(!visible_item(&p->blocks[i]))continue;
                const web_box_style_t *s=&p->blocks[i].box;
                item_t *it=&items[n++];it->start=i;it->end=item_end(p,i,stop);
                it->basis=s->basis_set?(s->basis_percent?content*s->basis/100:s->basis*zoom):
                    s->width?(s->width_percent?content*s->width/100:s->width*zoom):0;
                if(it->basis && !s->border_box && p->blocks[i].box_kind==1)
                    it->basis+=(s->padding[1]+s->padding[3]+2*s->border)*zoom;
                if(!it->basis && !s->basis_set)autos++;
                sum+=it->basis;it->grow=s->grow;it->shrink=s->shrink_set?s->shrink:100;
            }
            /* Stable order sort, bounded by the document block budget. */
            for(size_t i=1;i<n;i++){item_t key=items[i];size_t j=i;while(j&&p->blocks[items[j-1].start].box.order>p->blocks[key.start].box.order){items[j]=items[j-1];j--;}items[j]=key;}
            int auto_basis=autos?maximum(1,(space-sum)/autos):0;
            if(b->wrap)auto_basis=maximum(1,content/maximum(1,(int)n));
            for(size_t i=0;i<n;i++)if(!items[i].basis&&!p->blocks[items[i].start].box.basis_set)items[i].basis=auto_basis;
            size_t line=0;int line_y=0;
            while(line<n){
            size_t end=n;
            if(b->wrap){int occupied=0;end=line;while(end<n){int next=maximum(1,items[end].basis);if(end>line&&occupied+colgap*zoom+next>content)break;occupied+=(end>line?colgap*zoom:0)+next;end++;}}
            size_t count_line=end-line;
            gap=minimum(colgap*zoom,count_line>1?maximum(0,content-(int)count_line)/((int)count_line-1):0);
            space=maximum(1,content-gap*((int)count_line-1));grows=shrinks=0;
            int row_height=0;
            sum=0;
            for(size_t i=line;i<end;i++){
                item_t *it=&items[i];if(!it->basis && !p->blocks[it->start].box.basis_set)it->basis=auto_basis;
                it->w=it->basis;sum+=it->w;grows+=it->grow;shrinks+=(int64_t)it->shrink*it->basis;
            }
            int free_space=space-sum;
            int64_t previous=0,weight=0;
            for(size_t i=line;i<end;i++){
                item_t *it=&items[i];
                if(free_space>0 && grows){weight+=it->grow;int64_t share=(int64_t)free_space*weight/grows;it->w+=(int)(share-previous);previous=share;}
                else if(free_space<0 && shrinks){weight+=(int64_t)it->shrink*it->basis;int64_t share=(int64_t)free_space*weight/shrinks;it->w=maximum(1,it->w+(int)(share-previous));previous=share;}
            }
            sum=0;for(size_t i=line;i<end;i++){items[i].w=maximum(1,items[i].w);sum+=items[i].w;}
            int extra=maximum(0,space-sum),left=0;
            if(b->justify==WEB_JUSTIFY_CENTER)left=extra/2;
            else if(b->justify==WEB_JUSTIFY_END)left=extra;
            for(size_t i=line;i<end;i++){
                item_t *it=&items[i];int shift=0;
                if(b->justify==WEB_JUSTIFY_BETWEEN && count_line>1)shift=(int)((int64_t)extra*(i-line)/(count_line-1));
                if(b->justify==WEB_JUSTIFY_AROUND)shift=(int)((int64_t)extra*(2*(i-line)+1)/(2*count_line));
                if(b->justify==WEB_JUSTIFY_EVENLY)shift=(int)((int64_t)extra*(i-line+1)/(count_line+1));
                int item_x=b->reverse?content-left-shift-it->w:left+shift;
                it->lf=out->count;it->bf=out->box_count;
                if(p->blocks[it->start].box_kind==1)
                    rc=layout_box(p,it->start,it->end-1,maximum(1,it->w),zoom,measure,ctx,out,cx+item_x,cy+line_y,depth+1,&it->h,1);
                else rc=layout_range(p,it->start,it->end,maximum(1,it->w),zoom,measure,ctx,out,cx+item_x,cy+line_y,depth+1,&it->h);
                if(rc){free(items);return rc;}
                row_height=maximum(row_height,it->h);left+=it->w+gap;
            }
            int cross=b->wrap?row_height:maximum(row_height,bh-pt-pb-vertical_border);
            for(size_t i=line;i<end;i++){
                item_t *it=&items[i];
                int align=p->blocks[it->start].box.self_align?p->blocks[it->start].box.self_align-1:b->cross;
                int dy=align==WEB_CROSS_CENTER?(cross-it->h)/2:align==WEB_CROSS_END?cross-it->h:0;
                size_t le=i+1<end?items[i+1].lf:out->count,be=i+1<end?items[i+1].bf:out->box_count;
                for(size_t j=it->lf;j<le;j++)if(out->lines[j].position!=WEB_POSITION_FIXED){out->lines[j].y+=dy;out->lines[j].pin_origin+=dy;}
                for(size_t j=it->bf;j<be;j++)if(out->boxes[j].position!=WEB_POSITION_FIXED){out->boxes[j].y+=dy;out->boxes[j].pin_origin+=dy;}
                if(align==WEB_CROSS_STRETCH && it->bf<be && !p->blocks[it->start].box.height)
                    out->boxes[it->bf].h+=cross-it->h;
            }
            line_y+=cross;line=end;if(line<n)line_y+=rowgap*zoom;
            }
            used=line_y;
            if(b->wrap==2){ /* Reverse row stacking, preserving each item's internal layout. */
                for(size_t i=0;i<n;i++){
                    item_t *it=&items[i];size_t le=i+1<n?items[i+1].lf:out->count,be=i+1<n?items[i+1].bf:out->box_count;
                    int yy=it->bf<be?out->boxes[it->bf].y:it->lf<le?out->lines[it->lf].y:cy;
                    int hh=it->bf<be?out->boxes[it->bf].h:it->h;int dy=used-2*(yy-cy)-hh;
                    for(size_t j=it->lf;j<le;j++)if(out->lines[j].position!=WEB_POSITION_FIXED){out->lines[j].y+=dy;out->lines[j].pin_origin+=dy;}
                    for(size_t j=it->bf;j<be;j++)if(out->boxes[j].position!=WEB_POSITION_FIXED){out->boxes[j].y+=dy;out->boxes[j].pin_origin+=dy;}
                }
            }
            free(items);
        }
    } else if(b->mode==WEB_BOX_GRID) {
        typedef struct {size_t start,end,lf,le,bf,be;int col,row,cs,rs,h;} grid_item_t;
        int cols=maximum(1,minimum(b->columns?b->columns:1,minimum(content,12)));
        int gap=minimum(colgap*zoom,cols>1?(content-cols)/(cols-1):0),rg=rowgap*zoom;
        int space=content-gap*(cols-1),tracks[12]={0},offsets[13]={0};
        int fixed=0,weight=0;
        for(int j=0;j<cols;j++){int v=b->grid_widths[j];if(v>0){tracks[j]=minimum(space,v*zoom);fixed+=tracks[j];}else weight+=v<0?-v:100;}
        int remaining=maximum(0,space-fixed),acc=0,prior=0;
        for(int j=0;j<cols;j++){if(b->grid_widths[j]<=0){acc+=b->grid_widths[j]<0?-b->grid_widths[j]:100;int k=weight?remaining*acc/weight:0;tracks[j]=maximum(1,k-prior);prior=k;}offsets[j+1]=offsets[j]+tracks[j]+gap;}
        grid_item_t *items=calloc(stop-start,sizeof(*items));unsigned short *occupancy=calloc(512,sizeof(*occupancy));
        int *rows=calloc(513,sizeof(*rows)),*ys=calloc(513,sizeof(*ys));
        if(!items||!occupancy||!rows||!ys){free(items);free(occupancy);free(rows);free(ys);return -1;}
        size_t count=0;int cursor=0,nrows=b->grid_rows;
        for(size_t i=start+1;i<stop;i=item_end(p,i,stop)){
            if(!visible_item(&p->blocks[i]))continue;
            const web_box_style_t *s=&p->blocks[i].box;
            int cs=minimum(cols,maximum(1,s->grid_span)),rs=maximum(1,s->grid_row_span);
            int row=s->grid_row?s->grid_row-1:cursor/cols,col=s->grid_col?minimum(cols-1,s->grid_col-1):cursor%cols;
            if(s->grid_col&&col+cs>cols)cs=cols-col;
            int placed=0;
            for(int j=0;j<512*cols;j++){
                if(row+rs>512)break;
                if(col+cs<=cols){
                    unsigned mask=((1u<<cs)-1u)<<col;int free_slot=1;
                    for(int k=0;k<rs;k++)if(occupancy[row+k]&mask){free_slot=0;break;}
                    if(free_slot||(s->grid_row&&s->grid_col)){
                        for(int k=0;k<rs;k++)occupancy[row+k]|=(unsigned short)mask;
                        placed=1;break;
                    }
                }
                if(s->grid_col){row++;}
                else if(s->grid_row){if(++col>=cols)break;}
                else if(++col>=cols){col=0;row++;}
            }
            if(!placed){out->truncated=1;continue;}
            if(!s->grid_col&&!s->grid_row)cursor=row*cols+col+cs;
            nrows=maximum(nrows,row+rs);
            items[count++]=(grid_item_t){.start=i,.end=item_end(p,i,stop),.col=col,.row=row,.cs=cs,.rs=rs};
        }
        for(int j=0;j<b->grid_rows;j++)if(b->grid_heights[j]>0)rows[j]=b->grid_heights[j]*zoom;
        for(size_t i=0;i<count;i++){
            grid_item_t *it=&items[i];it->lf=out->count;it->bf=out->box_count;
            int slot=maximum(1,offsets[it->col+it->cs]-offsets[it->col]-gap);
            rc=layout_range(p,it->start,it->end,slot,zoom,measure,ctx,out,cx+offsets[it->col],cy,depth+1,&it->h);
            it->le=out->count;it->be=out->box_count;
            if(rc){free(items);free(occupancy);free(rows);free(ys);return rc;}
            if(it->rs==1)rows[it->row]=maximum(rows[it->row],it->h);
        }
        for(size_t i=0;i<count;i++){
            grid_item_t *it=&items[i];int have=rg*(it->rs-1);
            for(int j=0;j<it->rs;j++)have+=rows[it->row+j];
            if(it->h>have)rows[it->row+it->rs-1]+=it->h-have;
        }
        int row_sum=0,row_weight=0;
        for(int j=0;j<nrows;j++){row_sum+=rows[j];if(j<b->grid_rows&&b->grid_heights[j]<0)row_weight-=b->grid_heights[j];}
        int spare_h=maximum(0,bh-pt-pb-vertical_border-row_sum-rg*maximum(0,nrows-1));
        for(int j=0;j<nrows;j++){
            if(row_weight&&j<b->grid_rows&&b->grid_heights[j]<0)rows[j]+=(int)((int64_t)spare_h*(-b->grid_heights[j])/row_weight);
            ys[j+1]=ys[j]+rows[j]+rg;
        }
        for(size_t i=0;i<count;i++){
            grid_item_t *it=&items[i];int dy=ys[it->row];
            for(size_t j=it->lf;j<it->le;j++)if(out->lines[j].position!=WEB_POSITION_FIXED){out->lines[j].y+=dy;out->lines[j].pin_origin+=dy;}
            for(size_t j=it->bf;j<it->be;j++)if(out->boxes[j].position!=WEB_POSITION_FIXED){out->boxes[j].y+=dy;out->boxes[j].pin_origin+=dy;}
        }
        used=nrows?ys[nrows]-rg:0;
        free(items);free(occupancy);free(rows);free(ys);
    } else if(b->mode==WEB_BOX_FLEX_COLUMN) {
        unsigned items=0;
        typedef struct {size_t lf,bf;int h,y;} column_item_t;
        column_item_t *positions=b->reverse?calloc(stop-start,sizeof(*positions)):NULL;
        if(b->reverse&&!positions)return -1;
        for(size_t i=start+1;i<stop;) {
            size_t next=item_end(p,i,stop);
            if(visible_item(&p->blocks[i])) {
                if(items)used+=rowgap*zoom;
                if(positions)positions[items]=(column_item_t){.lf=out->count,.bf=out->box_count,.y=used};
                int child=0;
                rc=layout_range(p,i,next,content,zoom,measure,ctx,out,cx,cy+used,depth+1,&child);
                if(rc){free(positions);return rc;}
                if(positions)positions[items].h=child;
                items++;used+=child;
            }
            i=next;
        }
        if(positions){
            for(unsigned i=0;i<items;i++){
                column_item_t *it=&positions[i];int dy=used-2*it->y-it->h;
                size_t le=i+1<items?positions[i+1].lf:out->count,be=i+1<items?positions[i+1].bf:out->box_count;
                for(size_t j=it->lf;j<le;j++)if(out->lines[j].position!=WEB_POSITION_FIXED){out->lines[j].y+=dy;out->lines[j].pin_origin+=dy;}
                for(size_t j=it->bf;j<be;j++)if(out->boxes[j].position!=WEB_POSITION_FIXED){out->boxes[j].y+=dy;out->boxes[j].pin_origin+=dy;}
            }
            free(positions);
        }
    } else {
        rc=layout_range(p,start+1,stop,content,zoom,measure,ctx,out,cx,cy,depth+1,&used);
        if(rc)return rc;
    }
    int vertical=pt+pb+vertical_border;
    out->containing_height=previous_height;
    int specified=maximum(bh,mh);
    if(specified && b->border_box)specified=maximum(0,specified-vertical);
    if(b->aspect_w&&!b->height){int ratio=(int)((int64_t)content*b->aspect_h/b->aspect_w);specified=maximum(specified,minimum(ratio,32768));}
    int total=maximum(used,specified)+vertical;
    int clamp=node->line_clamp>0?node->line_clamp*(node->line_height?node->line_height:node->font_px?node->font_px+(node->font_px+2)/3:16*node->scale)*zoom:0;
    if(clamp&&used>clamp){total=minimum(total,clamp+vertical);int bottom=cy+clamp;size_t last=SIZE_MAX;
        for(size_t i=first;i<out->count;i++)if(out->lines[i].y+out->lines[i].h<=bottom&&out->lines[i].length)last=i;
        if(last!=SIZE_MAX)out->lines[last].ellipsis=1;
    }
    if(bh&&b->overflow_y)total=specified+vertical;
    if(b->has_max_height&&(!b->max_height_percent||previous_height>0)){int cap=maxh+(b->border_box?0:vertical);total=maximum(vertical,minimum(total,maximum(cap,mh+(b->border_box?0:vertical))));}
    out->boxes[ri].h=total;
    out->boxes[ri].overflow_x=b->overflow_x;out->boxes[ri].overflow_y=clamp?1:b->overflow_y;
    if(b->overflow_y>=2)out->boxes[ri].scroll_max_y=maximum(0,used+vertical-total);
    if(b->overflow_x>=2){
        int right=x+ml+outer;
        for(size_t i=first;i<out->count;i++)if(!out->lines[i].clip_parent&&out->lines[i].position!=WEB_POSITION_FIXED)out->boxes[ri].scroll_max_x=maximum(out->boxes[ri].scroll_max_x,out->lines[i].x+out->lines[i].w-right);
        for(size_t i=ri+1;i<out->box_count;i++)if(!out->boxes[i].clip_parent&&out->boxes[i].position!=WEB_POSITION_FIXED)out->boxes[ri].scroll_max_x=maximum(out->boxes[ri].scroll_max_x,out->boxes[i].x+out->boxes[i].w-right);
    }
    if(b->overflow_x||b->overflow_y||clamp){
        for(size_t i=first;i<out->count;i++)if(!out->lines[i].clip_parent&&out->lines[i].position!=WEB_POSITION_FIXED)out->lines[i].clip_parent=ri+1;
        for(size_t i=ri+1;i<out->box_count;i++)if(!out->boxes[i].clip_parent&&out->boxes[i].position!=WEB_POSITION_FIXED)out->boxes[i].clip_parent=ri+1;
    }
    if(b->text_ellipsis&&b->overflow_x){
        int right=out->boxes[ri].x+outer-edges[1];
        for(size_t i=first;i<out->count;i++)if(out->lines[i].x<right&&out->lines[i].x+out->lines[i].w>right&&out->lines[i].length){out->lines[i].ellipsis=1;out->lines[i].w=right-out->lines[i].x;}
    }
    if(b->transform_scale&&b->transform_scale!=1000){
        int ox=out->boxes[ri].x+outer*(b->origin_set?b->origin_x:50)/100,oy=out->boxes[ri].y+total*(b->origin_set?b->origin_y:50)/100;
        scale_geometry(out,first,ri,ox,oy,b->transform_scale);
    }
    int dx=b->translate_percent&1?outer*b->translate_x/100:b->translate_x*zoom;int dy=b->translate_percent&2?total*b->translate_y/100:b->translate_y*zoom;
    if(dx||dy)shift_range(out,first,ri,dx,dy);
    web_box_rect_t *anim=&out->boxes[ri];anim->line_first=first;anim->line_end=out->count;anim->box_end=out->box_count;anim->node=node->event_node;
    anim->translate[0]=dx;anim->translate[1]=dy;anim->transition_ms=b->transition_ms;
    if(b->animation_defined&&b->animation_ms){
        anim->anim_ms=b->animation_ms;anim->anim_delay=b->animation_delay;anim->anim_repeat=b->animation_repeat?b->animation_repeat:1;anim->anim_fill=b->animation_fill;anim->anim_ease=b->animation_ease;
        for(unsigned i=0;i<2;i++){anim->anim_from[i]=b->animation_from[i]*zoom-anim->translate[i];anim->anim_to[i]=b->animation_to[i]*zoom-anim->translate[i];}
        out->animated=1;
    }
    if(b->position==WEB_POSITION_RELATIVE) {
        int dx=(b->offsets&8?b->offset[3]:-b->offset[1])*zoom;
        int dy=(b->offsets&1?b->offset[0]:-b->offset[2])*zoom;
        shift_range(out,first,ri,dx,dy);
    }
    if(b->position==WEB_POSITION_FIXED || (b->position==WEB_POSITION_STICKY && (b->offsets&1))) {
        int origin=out->boxes[ri].y,top=(b->offsets&1)?b->offset[0]*zoom:origin;
        for(size_t i=first;i<out->count;i++)if(!out->lines[i].position) {
            out->lines[i].position=b->position;out->lines[i].pin_top=top;out->lines[i].pin_origin=origin;
        }
        for(size_t i=ri;i<out->box_count;i++)if(!out->boxes[i].position) {
            out->boxes[i].position=b->position;out->boxes[i].pin_top=top;out->boxes[i].pin_origin=origin;
        }
    }
    if((b->z_set&&(b->position||flex_item))||b->position==WEB_POSITION_FIXED||b->position==WEB_POSITION_STICKY||b->translate_x||b->translate_y||b->animation_defined||b->transition_ms||b->transform_scale||b->affine_set||b->opacity_set){
        out->boxes[ri].stack_context=1;out->boxes[ri].z_index=b->z_set?b->z_index:0;
        for(size_t i=first;i<out->count;i++)if(!out->lines[i].stack_parent)out->lines[i].stack_parent=ri+1;
        for(size_t i=ri+1;i<out->box_count;i++)if(!out->boxes[i].stack_parent)out->boxes[i].stack_parent=ri+1;
    }
    *height=mt+total+mb;return 0;
}

/* One shared logical column grid across row groups.  Each spanning cell
 * participates in row height constraints before coordinates are finalized.
 * This is an equal-track table model, not CSS intrinsic table sizing. */
typedef struct {size_t block,end;unsigned row,col,rs,cs;size_t lf,le,bf,be;int h;} table_cell_t;
typedef struct {size_t start,end;int height;} table_row_t;
static int layout_table(const web_page_t *p,size_t start,size_t stop,int width,int zoom,
                        web_measure_t measure,void *ctx,web_layout_t *out,int x,int y,unsigned depth,int *height) {
    if(depth>64){out->truncated=1;return 1;}
    size_t cap=stop-start;
    table_row_t *rows=calloc(cap?cap:1,sizeof(*rows));
    table_cell_t *cells=calloc(cap?cap:1,sizeof(*cells));
    if(!rows||!cells){free(rows);free(cells);return -1;}
    unsigned nr=0,nc=0,columns=0,until[64]={0};
    int rc=0,caption=0;
    for(size_t i=start;i<stop;){
        const web_block_t *v=&p->blocks[i];
        if(v->box_kind!=1){i++;continue;}
        size_t end=item_end(p,i,stop);
        if(end<=i+1){i++;continue;}
        if(v->box.mode==WEB_BOX_TABLE_GROUP){i++;continue;}
        if(v->box.mode==WEB_BOX_TABLE_CAPTION){
            int h=0;rc=layout_box(p,i,end-1,width,zoom,measure,ctx,out,x,y+caption,depth+1,&h,0);
            if(rc)goto done;
            caption+=h;i=end;continue;
        }
        if(v->box.mode!=WEB_BOX_TABLE_ROW){i=end;continue;}
        unsigned row=nr++;
        rows[row]=(table_row_t){i,end,0};
        unsigned col=0;
        for(size_t j=i+1;j<end-1;){
            size_t next=item_end(p,j,end-1);
            const web_block_t *cell=&p->blocks[j];
            if(cell->box_kind!=1 || !cell->box.colspan){j=next;continue;}
            unsigned cs=cell->box.colspan,rs=cell->box.rowspan?cell->box.rowspan:1;
            if(cs>64)cs=64;
            while(col<64) {
                while(col<64 && until[col]>row)col++;
                if(col+cs>64)break;
                unsigned k=0;while(k<cs && until[col+k]<=row)k++;
                if(k==cs)break;
                col+=k+1;
            }
            if(col+cs>64){out->truncated=1;break;}
            for(unsigned k=0;k<cs;k++)until[col+k]=row+rs;
            cells[nc++]=(table_cell_t){.block=j,.end=next-1,.row=row,.col=col,.cs=cs,.rs=rs};
            col+=cs;if(col>columns)columns=col;
            j=next;
        }
        i=end;
    }
    if(!columns){*height=caption;goto done;}
    for(unsigned i=0;i<nc;i++){
        table_cell_t *c=&cells[i];
        int left=width*(int)c->col/(int)columns;
        int right=width*(int)(c->col+c->cs)/(int)columns;
        c->lf=out->count;c->bf=out->box_count;
        rc=layout_box(p,c->block,c->end,maximum(1,right-left),zoom,measure,ctx,out,x+left,0,depth+1,&c->h,1);
        c->le=out->count;c->be=out->box_count;
        if(rc)goto done;
        if(c->rs>nr-c->row)c->rs=nr-c->row;
        if(c->rs==1)rows[c->row].height=maximum(rows[c->row].height,c->h);
    }
    for(unsigned i=0;i<nc;i++){
        table_cell_t *c=&cells[i];if(c->rs<=1)continue;
        int have=0;for(unsigned k=0;k<c->rs;k++)have+=rows[c->row+k].height;
        int extra=maximum(0,c->h-have);
        for(unsigned k=0;k<c->rs;k++)rows[c->row+k].height+=extra*(int)(k+1)/(int)c->rs-extra*(int)k/(int)c->rs;
    }
    int *offset=calloc(nr+1,sizeof(*offset));
    if(!offset){rc=-1;goto done;}
    for(unsigned i=0;i<nr;i++)offset[i+1]=offset[i]+rows[i].height;
    for(unsigned i=0;i<nc;i++){
        table_cell_t *c=&cells[i];int dy=y+caption+offset[c->row];
        for(size_t j=c->lf;j<c->le;j++)if(out->lines[j].position!=WEB_POSITION_FIXED){out->lines[j].y+=dy;out->lines[j].pin_origin+=dy;}
        for(size_t j=c->bf;j<c->be;j++)if(out->boxes[j].position!=WEB_POSITION_FIXED){out->boxes[j].y+=dy;out->boxes[j].pin_origin+=dy;}
        if(c->bf<c->be)out->boxes[c->bf].h+=maximum(0,offset[c->row+c->rs]-offset[c->row]-c->h);
    }
    *height=caption+offset[nr];free(offset);
done:
    free(rows);free(cells);return rc;
}

static int layout_range(const web_page_t *p,size_t start,size_t stop,int width,int zoom,
                        web_measure_t measure,void *ctx,web_layout_t *out,int ox,int oy,unsigned depth,int *height) {
    if(depth>128){out->truncated=1;return 1;}
    flow_t f={.out=out,.width=width,.zoom=zoom,.ox=ox,.oy=oy,.first=out->count};
    int rc=0;
    for(size_t b=start;b<stop;b++) {
        const web_block_t *block=&p->blocks[b];
        f.nowrap=block->whitespace==WEB_SPACE_NOWRAP||block->whitespace==WEB_SPACE_PRE;
        if(block->box_kind==3) continue;
        if(block->break_before) end_line(&f,block->break_before);
        if(block->box_kind==1 && block->box_end>b && block->box_end<stop) {
            int height=0;
            const web_box_style_t *s=&block->box;
            if(s->inline_box&&!s->position){
                int span=s->width?(s->width_percent?width*s->width/100:s->width*zoom):intrinsic(p,b+1,block->box_end,0,zoom,measure,ctx,out);
                span=minimum(width,maximum(1,span+(s->border_box?0:(s->padding[1]+s->padding[3]+2*s->border)*zoom)));
                if(f.x&&f.x+span>width)end_line(&f,0);
                if(f.atom_count==f.atom_capacity){size_t cap=f.atom_capacity?f.atom_capacity*2:4;flow_atom_t *v=realloc(f.atoms,cap*sizeof(*v));if(!v){rc=-1;goto done;}f.atoms=v;f.atom_capacity=cap;}
                size_t lf=out->count,bf=out->box_count;
                rc=layout_box(p,b,block->box_end,span,zoom,measure,ctx,out,ox+f.x,oy+f.y,depth+1,&height,1);
                if(rc)goto done;
                if(!f.x)f.align=block->align;
                f.atoms[f.atom_count++]=(flow_atom_t){lf,out->count,bf,out->box_count,height};f.x+=span;f.height=maximum(f.height,height);b=block->box_end;continue;
            }
            end_line(&f,0);
            int fixed=s->position==WEB_POSITION_FIXED;
            int abs=s->position==WEB_POSITION_ABSOLUTE || fixed;
            int span=fixed?out->viewport_width:width;
            int ax=abs && (s->offsets&8)?minimum(span-1,s->offset[3]*zoom):0;
            if(abs && !(s->offsets&8) && (s->offsets&2) && s->width)
                ax=maximum(0,span-s->offset[1]*zoom-(s->width_percent?span*s->width/100:s->width*zoom));
            int ay=abs && (s->offsets&1)?s->offset[0]*zoom:f.y;
            rc=layout_box(p,b,block->box_end,span-ax,zoom,measure,ctx,out,(fixed?0:ox)+ax,(fixed?0:oy)+ay,depth+1,&height,0);
            f.first=out->count;
            if(rc) goto done;
            if(!abs)f.y+=height;
            b=block->box_end; continue;
        }
        if(block->box_kind) continue;
        if(block->control) {
            web_form_info_t info;
            if(web_form_info(p,block->control,&info)) continue;
            int w=(info.kind==WEB_FORM_TEXT||info.kind==WEB_FORM_PASSWORD)?260*zoom:(info.kind==WEB_FORM_CHECKBOX||info.kind==WEB_FORM_RADIO)?28*zoom:info.kind==WEB_FORM_SELECT?180*zoom:120*zoom;
            int h=32*zoom;
            if(block->box.width) w=block->box.width_percent?width*block->box.width/100:block->box.width*zoom;
            if(block->box.height)h=block->box.height_percent?(out->containing_height>0?out->containing_height*block->box.height/100:h):block->box.height*zoom;
            if(h>240*zoom) h=240*zoom;
            if((info.kind==WEB_FORM_SUBMIT||info.kind==WEB_FORM_BUTTON||info.kind==WEB_FORM_RESET) && !block->box.width && info.label) {
                size_t n=strlen(info.label); if(n>255)n=255;
                w=maximum(72*zoom,measured(measure,ctx,info.label,n,1)+24*zoom);
            }
            if(block->box.min_width)w=maximum(w,block->box.min_width_percent?width*block->box.min_width/100:block->box.min_width*zoom);
            if(block->box.has_max_width)w=minimum(w,block->box.max_width_percent?width*block->box.max_width/100:block->box.max_width*zoom);
            h=maximum(h,block->box.min_height_percent?(out->containing_height>0?out->containing_height*block->box.min_height/100:0):block->box.min_height*zoom);
            if(block->box.has_max_height&&!block->box.max_height_percent)h=minimum(h,block->box.max_height*zoom);
            if(!block->box.border_box){
                int edges[4];for(unsigned j=0;j<4;j++)edges[j]=(block->box.border_mask&(1u<<j))?block->box.border_sides[j]:block->box.border;
                if(block->box.width)w+=(edges[1]+edges[3]+block->box.padding[1]+block->box.padding[3])*zoom;
                if(block->box.height)h+=(edges[0]+edges[2]+block->box.padding[0]+block->box.padding[2])*zoom;
            }
            w=maximum(1,w);h=maximum(1,h);
            rc=fragment(&f,b,0,0,w,h,block->align,block->vertical_align);
            if(rc) goto done;
            continue;
        }
        if(block->pixels.rgba && block->pixels.width && block->pixels.height) {
            uint64_t w=(uint64_t)block->pixels.width*zoom,h=(uint64_t)block->pixels.height*zoom;
            const web_box_style_t *style=&block->box;
            if(style->width) {
                w=style->width_percent?(uint64_t)width*style->width/100:(uint64_t)style->width*zoom;
                w=w?w:1;
                h=w*block->pixels.height/block->pixels.width;
            }
            if(style->height) {
                h=(uint64_t)style->height*zoom;
                if(!style->width)w=h*block->pixels.width/block->pixels.height;
            }
            if(style->aspect_w&&!style->height)h=w*style->aspect_h/style->aspect_w;
            if(style->has_max_width) {
                uint64_t cap=style->max_width_percent?(uint64_t)width*style->max_width/100:(uint64_t)style->max_width*zoom;
                if(!cap)cap=1;
                if(w>cap){h=h*cap/w;w=cap;}
            }
            if(w>(unsigned)width) { h=h*(unsigned)width/w; w=(unsigned)width; }
            if(h>480u*(unsigned)zoom) { w=w*480u*(unsigned)zoom/h; h=480u*(unsigned)zoom; }
            rc=fragment(&f,b,0,0,(int)(w?w:1),(int)(h?h:1),block->align,block->vertical_align);
            if(rc) break;
            continue;
        }
        if(!block->text) continue;
        const char *s=block->text;
        size_t n=strlen(s),at=0;
        int scale=block->scale<1?1:block->scale>3?3:block->scale;
        int font_px=block->font_px?block->font_px:12*scale;
        int height=(block->line_height?block->line_height:out->style_measure?font_px+(font_px+2)/3:16*scale)*zoom;
        int preserve=block->whitespace==WEB_SPACE_PRE||block->whitespace==WEB_SPACE_PRESERVE;
        if(n&&!f.x&&(b==start||block->break_before)&&block->text_indent)f.x=minimum(width-1,block->text_indent*zoom);
        while(at<n) {
            if(s[at]=='\n'&&(preserve||block->whitespace==WEB_SPACE_PRE_LINE)){
                if(!f.height)f.height=height;
                end_line(&f,0);at++;continue;
            }
            if(s[at]==' '&&preserve){
                int w=styled_measure(out,measure,ctx,block," ",1,scale,zoom);
                rc=fragment(&f,b,at,1,w,height,block->align,block->vertical_align);if(rc)goto done;
                at++;continue;
            }
            if(s[at]==' ') {
                size_t end=at+1;
                while(end<n && s[end]==' ') end++;
                int w=styled_measure(out,measure,ctx,block," ",1,scale,zoom);
                if(f.x && (f.nowrap||w<width-f.x)) f.x+=w;
                else if(f.x) end_line(&f,0);
                at=end; continue;
            }
            /* Keep a whole word on the line where possible. Long words split
             * at UTF-8 boundaries; contiguous same-style words share a run. */
            size_t end=at;
            while(end<n && s[end]!=' ' && s[end]!='\n') {
                size_t k=next(s,end,n);
                if(k-at>255) break;
                end=k;
            }
            if(end==at) { rc=-1; goto done; }
            int w=styled_measure(out,measure,ctx,block,s+at,end-at,scale,zoom);
            if(!f.nowrap&&f.x && w>width-f.x) end_line(&f,0);
            if(f.nowrap||w<=width) {
                /* Extend the run by complete words while it fits. */
                size_t trial=end;
                while(!preserve && trial<n && s[trial]==' ') {
                    size_t k=trial;
                    while(k<n && s[k]==' ') k++;
                    if(k==n) break;
                    while(k<n && s[k]!=' ' && s[k]!='\n') {
                        size_t j=next(s,k,n);
                        if(j-at>255) break;
                        k=j;
                    }
                    if(k<=trial || k-at>255 || (k<n && s[k]!=' ' && s[k]!='\n')) break;
                    int more=styled_measure(out,measure,ctx,block,s+at,k-at,scale,zoom);
                    if(!f.nowrap&&more>width-f.x) break;
                    trial=k; end=k; w=more;
                }
            } else {
                size_t bounds[255],count=0;
                for(size_t k=at;k<end;) { k=next(s,k,n); bounds[count++]=k; }
                size_t lo=0,hi=count;
                while(lo<hi) {
                    size_t mid=lo+(hi-lo)/2;
                    if(styled_measure(out,measure,ctx,block,s+at,bounds[mid]-at,scale,zoom)<=width) lo=mid+1;
                    else hi=mid;
                }
                end=bounds[lo?lo-1:0];
                w=styled_measure(out,measure,ctx,block,s+at,end-at,scale,zoom);
            }
            rc=fragment(&f,b,at,end-at,w,height,block->align,block->vertical_align);
            if(rc) goto done;
            at=end;
        }
    }
done:
    end_line(&f,0);free(f.atoms); *height=f.y;
    return rc;
}
/* Flatten nested stacking contexts atomically. Within each context negative
 * positioned contexts precede regular source-order paint, positive follow it.
 * This is a reader display list, not the full CSS stacking-phase algorithm. */
typedef struct {size_t group,block,index;int is_box,z;} paint_record_t;
static int paint_compare(const void *aa,const void *bb){
    const paint_record_t *a=aa,*b=bb;
    if(a->group!=b->group)return a->group<b->group?-1:1;
    if(a->z!=b->z)return a->z<b->z?-1:1;
    if(a->block!=b->block)return a->block<b->block?-1:1;
    if(a->is_box!=b->is_box)return a->is_box?-1:1;
    return a->index<b->index?-1:a->index>b->index?1:0;
}
static void paint_group(web_layout_t *l,const paint_record_t *records,const size_t *start,const size_t *end,size_t group,unsigned depth){
    if(depth>128)return;
    for(size_t i=start[group];i<end[group];i++){
        const paint_record_t *p=&records[i];
        l->paint[l->paint_count++]=(web_paint_item_t){p->index,p->is_box};
        if(p->is_box&&l->boxes[p->index].stack_context){
            paint_group(l,records,start,end,p->index+1,depth+1);
            if(l->boxes[p->index].opacity_set||l->boxes[p->index].affine_set)l->paint[l->paint_count++]=(web_paint_item_t){p->index,2};
        }
    }
}
static int build_paint(web_layout_t *l){
    size_t count=l->count+l->box_count;
    if(!count)return 0;
    paint_record_t *r=calloc(count,sizeof(*r));size_t *start=calloc(l->box_count+1,sizeof(*start)),*end=calloc(l->box_count+1,sizeof(*end));
    l->paint=calloc(count+l->box_count,sizeof(*l->paint));
    if(!r||!start||!end||!l->paint){free(r);free(start);free(end);return -1;}
    for(size_t i=0;i<l->box_count;i++){const web_box_rect_t *b=&l->boxes[i];r[i]=(paint_record_t){b->stack_parent,b->block,i,1,b->stack_context?b->z_index:0};}
    for(size_t i=0;i<l->count;i++){const web_line_t *b=&l->lines[i];r[l->box_count+i]=(paint_record_t){b->stack_parent,b->block,i,0,0};}
    qsort(r,count,sizeof(*r),paint_compare);
    for(size_t i=0;i<count;){size_t j=i+1;while(j<count&&r[j].group==r[i].group)j++;start[r[i].group]=i;end[r[i].group]=j;i=j;}
    paint_group(l,r,start,end,0,0);
    size_t extra=0;for(size_t i=0;i<l->box_count;i++)if(l->boxes[i].opacity_set||l->boxes[i].affine_set)extra++;
    free(r);free(start);free(end);return l->paint_count==count+extra?0:-1;
}
int web_layout_styled(const web_page_t *p,int width,int zoom,web_measure_t measure,web_style_measure_t styled,void *ctx,web_layout_t *out) {
    if(!out)return -1;
    memset(out,0,sizeof(*out));
    if(!p || !measure || width<=0 || width>32768 || zoom<1 || zoom>2)return -1;
    out->viewport_width=width;out->containing_height=(p->viewport_height?p->viewport_height:768)*zoom;out->style_measure=styled;
    int rc=layout_range(p,0,p->count,width,zoom,measure,ctx,out,0,0,0,&out->height);
    if(rc<0){web_layout_free(out);return -1;}
    if(rc>0) out->truncated=1;
    {
        for(size_t i=0;i<out->count;i++) if(out->lines[i].position!=WEB_POSITION_FIXED&&!out->lines[i].clip_parent)out->height=maximum(out->height,out->lines[i].y+out->lines[i].h);
        for(size_t i=0;i<out->box_count;i++) if(out->boxes[i].position!=WEB_POSITION_FIXED&&!out->boxes[i].clip_parent)out->height=maximum(out->height,out->boxes[i].y+out->boxes[i].h);
    }
    out->style_measure=NULL;if(build_paint(out)){web_layout_free(out);return -1;}return 0;
}
int web_layout_zoom(const web_page_t *p,int width,int zoom,web_measure_t measure,void *ctx,web_layout_t *out){return web_layout_styled(p,width,zoom,measure,NULL,ctx,out);}
int web_layout(const web_page_t *p,int width,web_measure_t measure,void *ctx,web_layout_t *out) {
    return web_layout_zoom(p,width,1,measure,ctx,out);
}

static int hex_digit(unsigned char c) {
    if(c>='0' && c<='9')return c-'0';
    if(c>='a' && c<='f')return c-'a'+10;
    if(c>='A' && c<='F')return c-'A'+10;
    return -1;
}
int web_layout_anchor(const web_page_t *page,const web_layout_t *layout,const char *fragment) {
    if(!page || !layout || !fragment)return -1;
    if(*fragment=='#')fragment++;
    if(!*fragment)return 0;
    char id[WEB_URL_MAX+1];
    size_t n=0;
    for(size_t i=0;fragment[i];i++) {
        unsigned char c=(unsigned char)fragment[i];
        if(n==WEB_URL_MAX)return -1;
        if(c=='%' && fragment[i+1] && fragment[i+2]) {
            int a=hex_digit(fragment[i+1]),b=hex_digit(fragment[i+2]);
            if(a>=0 && b>=0){c=(unsigned char)((a<<4)|b);i+=2;}
        }
        if(!c)return -1;
        id[n++]=(char)c;
    }
    id[n]=0;
    for(size_t i=0;i<page->count;i++) {
        const char *key=page->blocks[i].anchor;
        if(!key || strcmp(key,id))continue;
        for(size_t j=0;j<layout->count;j++)
            if(layout->lines[j].block>i)return layout->lines[j].y;
        return layout->height;
    }
    return -1;
}

int web_viewport_y(int y,int position,int pin_top,int pin_origin,int scroll) {
    if(position==WEB_POSITION_FIXED)return y-pin_origin+pin_top;
    if(position==WEB_POSITION_STICKY && pin_origin-scroll<pin_top)return y-pin_origin+pin_top;
    return y-scroll;
}

void web_layout_clip(const web_layout_t *l,size_t parent,int scroll,int rect[4]){
    for(unsigned depth=0;parent&&parent<=l->box_count&&depth<128;depth++){
        const web_box_rect_t *b=&l->boxes[parent-1];
        int y=web_viewport_y(b->y,b->position,b->pin_top,b->pin_origin,scroll);
        if(b->overflow_x){int right=minimum(rect[0]+rect[2],b->x+b->w);rect[0]=maximum(rect[0],b->x);rect[2]=maximum(0,right-rect[0]);}
        if(b->overflow_y){int bottom=minimum(rect[1]+rect[3],y+b->h);rect[1]=maximum(rect[1],y);rect[3]=maximum(0,bottom-rect[1]);}
        parent=b->clip_parent;
    }
}

static void animation_shift(web_layout_t *l,size_t index,int x,int y){
    web_box_rect_t *b=&l->boxes[index];int dx=x-b->anim_current[0],dy=y-b->anim_current[1];
    b->anim_current[0]=x;b->anim_current[1]=y;
    for(size_t i=b->line_first;i<b->line_end;i++){l->lines[i].x+=dx;l->lines[i].y+=dy;l->lines[i].pin_origin+=dy;}
    for(size_t i=index;i<b->box_end;i++){l->boxes[i].x+=dx;l->boxes[i].y+=dy;l->boxes[i].pin_origin+=dy;}
}
int web_layout_animate(web_layout_t *l,uint64_t now){
    if(!l||!l->animated)return 0;
    int changed=0,active=0;
    for(size_t i=0;i<l->box_count;i++){
        web_box_rect_t *b=&l->boxes[i];if(!b->anim_ms||b->anim_done)continue;
        if(!b->anim_started){b->anim_start=now;b->anim_started=1;}
        uint64_t elapsed=now>=b->anim_start?now-b->anim_start:0;
        int x=0,y=0;double progress=0;
        if(elapsed<(unsigned)b->anim_delay){
            if(b->anim_fill&2){x=b->anim_from[0];y=b->anim_from[1];}
        }else{
            elapsed-=b->anim_delay;
            if(b->anim_repeat>0&&elapsed>=(uint64_t)b->anim_ms*b->anim_repeat){
                b->anim_done=1;
                if(b->anim_fill&1){x=b->anim_to[0];y=b->anim_to[1];}
            }else{
                progress=(double)(elapsed%(unsigned)b->anim_ms)/b->anim_ms;
                if(b->anim_ease==1)progress*=progress;
                else if(b->anim_ease==2)progress=1-(1-progress)*(1-progress);
                else if(b->anim_ease==3)progress=progress*progress*(3-2*progress);
                x=b->anim_from[0]+(int)((b->anim_to[0]-b->anim_from[0])*progress);
                y=b->anim_from[1]+(int)((b->anim_to[1]-b->anim_from[1])*progress);
            }
        }
        if(x!=b->anim_current[0]||y!=b->anim_current[1]){animation_shift(l,i,x,y);changed=1;}
        if(!b->anim_done)active=1;
    }
    l->animated=active;return changed;
}
void web_layout_transitions(web_layout_t *next,const web_layout_t *previous){
    if(!next||!previous)return;
    /* Node identity is available only for the same live scripted DOM. */
    size_t budget=200000;
    for(size_t i=0;i<next->box_count&&budget;i++){
        web_box_rect_t *b=&next->boxes[i];if(!b->transition_ms||b->anim_ms||!b->node)continue;
        for(size_t j=0;j<previous->box_count&&budget;j++,budget--){
            const web_box_rect_t *a=&previous->boxes[j];if(a->node!=b->node)continue;
            int x=a->translate[0]+a->anim_current[0]-b->translate[0],y=a->translate[1]+a->anim_current[1]-b->translate[1];
            if(x||y){b->anim_ms=b->transition_ms;b->anim_repeat=1;b->anim_fill=1;b->anim_from[0]=x;b->anim_from[1]=y;next->animated=1;animation_shift(next,i,x,y);}
            break;
        }
    }
}

int web_layout_scroll_box(web_layout_t *l,size_t index,int delta,int horizontal){
    if(!l||index>=l->box_count||!delta)return 0;
    web_box_rect_t *b=&l->boxes[index];
    int max=horizontal?b->scroll_max_x:b->scroll_max_y;
    if(!max)return 0;
    int *offset=horizontal?&b->scroll_x:&b->scroll_y;
    int64_t wanted=(int64_t)*offset+delta;
    int next=wanted<0?0:wanted>max?max:(int)wanted,shift=*offset-next;
    if(!shift)return 0;
    *offset=next;
    int dx=horizontal?shift:0,dy=horizontal?0:shift;
    for(size_t i=b->line_first;i<b->line_end;i++)if(l->lines[i].position!=WEB_POSITION_FIXED){l->lines[i].x+=dx;l->lines[i].y+=dy;l->lines[i].pin_origin+=dy;}
    for(size_t i=index+1;i<b->box_end;i++)if(l->boxes[i].position!=WEB_POSITION_FIXED){l->boxes[i].x+=dx;l->boxes[i].y+=dy;l->boxes[i].pin_origin+=dy;}
    return 1;
}
int web_layout_scroll_at(web_layout_t *l,int x,int y,int page_scroll,int delta,int horizontal){
    if(!l||!delta)return 0;
    for(size_t n=l->paint_count;n>0;){
        const web_paint_item_t *item=&l->paint[--n];if(item->is_box!=1)continue;
        size_t index=item->index;web_box_rect_t *b=&l->boxes[index];
        int max=horizontal?b->scroll_max_x:b->scroll_max_y;
        if(!max||b->hidden)continue;
        int top=web_viewport_y(b->y,b->position,b->pin_top,b->pin_origin,page_scroll);
        if(x<b->x||x>=b->x+b->w||y<top||y>=top+b->h)continue;
        int clip[4]={x,y,1,1};web_layout_clip(l,b->clip_parent,page_scroll,clip);
        if(!clip[2]||!clip[3])continue;
        if(web_layout_scroll_box(l,index,delta,horizontal))return 1;
    }
    return 0;
}

void web_layout_local_point(const web_layout_t *l,size_t parent,int scroll,int *x,int *y){
    size_t chain[128];unsigned count=0;
    while(parent&&parent<=l->box_count&&count<128){chain[count++]=parent-1;parent=l->boxes[parent-1].stack_parent;}
    double px=*x,py=*y;
    while(count){
        const web_box_rect_t *b=&l->boxes[chain[--count]];if(!b->affine_set)continue;
        const double *a=b->affine;double det=a[0]*a[3]-a[1]*a[2];if(det<0.0001&&det> -0.0001)continue;
        double ox=b->x+b->w*b->origin_x/100.0,oy=web_viewport_y(b->y,b->position,b->pin_top,b->pin_origin,scroll)+b->h*b->origin_y/100.0;
        double xx=px-ox-a[4],yy=py-oy-a[5];px=ox+(a[3]*xx-a[2]*yy)/det;py=oy+(-a[1]*xx+a[0]*yy)/det;
        if(px>1000000||px< -1000000||py>1000000||py< -1000000){*x=*y=-1000000;return;}
    }
    *x=(int)px;*y=(int)py;
}
