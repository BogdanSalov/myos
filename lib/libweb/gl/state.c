/* The state of WebGL: objects, programs and their uniforms, where drawing
 * goes to. Interface: gl.h. */
#include "gl.h"
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

void gl_fail(web_gl_t *g,uint32_t e){if(!g->error)g->error=e;}
uint32_t gl_name(gl_names_t *n,void *p){ /* numbers from 1; freed ones are not used again */
    if(!p)return 0;
    if((n->count&15)==0){void *q=realloc(n->v,(n->count+16)*sizeof(*n->v));if(!q)return 0;n->v=q;}
    n->v[n->count++]=p;return n->count;
}
void *gl_of(const gl_names_t *n,uint32_t i){return i&&i<=n->count?n->v[i-1]:NULL;}
void gl_forget(gl_names_t *n,uint32_t i){if(i&&i<=n->count)n->v[i-1]=NULL;}

web_gl_t *web_gl_create(int version,int w,int h,int alpha,int depth,int stencil){
    web_gl_t *g=calloc(1,sizeof(*g));if(!g)return NULL;
    g->refs=1;g->version=version;g->alpha=(uint8_t)alpha;g->has_depth=(uint8_t)depth;g->has_stencil=(uint8_t)stencil;g->premultiplied=1;
    if(!web_gl_resize(g,w,h)){web_gl_free(g);return NULL;}
    g->depth_write=1;g->color_mask=15;g->dither=1;g->depth_func=0x201;g->cull_face=0x405;g->front=0x901;g->far=1;g->line=1;g->clear_depth=1;g->pack_align=g->unpack_align=4;g->default_draw=g->default_read=0x405;
    g->blend=(gl_blend_t){.rgb=0x8006,.alpha=0x8006,.src_rgb=1,.src_alpha=1};
    for(int i=0;i<2;i++)g->stencil[i]=(gl_stencil_t){.func=0x207,.read=~0u,.write=~0u,.fail=0x1e00,.zfail=0x1e00,.pass=0x1e00};
    g->view[2]=g->cut[2]=w;g->view[3]=g->cut[3]=h;for(int i=0;i<16;i++){g->attribute[i][3]=1;g->first.a[i].size=4;g->first.a[i].type=0x1406;}
    return g;
}
int web_gl_resize(web_gl_t *g,int w,int h){
    const gl_format_t *c=gl_format_of(g->alpha?0x8058:0x8051,0,0),*d=gl_format_of(g->has_stencil?0x88f0:0x81a6,0,0);w=w<1?1:w>8192?8192:w;h=h<1?1:h>8192?8192:h;
    if(!gl_image_new(&g->back,c,w,h,1)||!gl_image_new(&g->deep,d,w,h,1))return 0;
    for(size_t i=0,n=(size_t)w*(size_t)h;i<n;i++)((float *)g->deep.px)[i]=1;
    g->w=w;g->h=h;g->drawn=1;g->shown=0;return 1;
}
#define ALL(names,type,free_) for(uint32_t i_=0;i_<g->names.count;i_++){type *o=g->names.v[i_];if(o){free_;}}free(g->names.v)
static void texture_free(gl_texture_t *t){for(int f=0;f<6;f++)for(int l=0;l<GL_LEVELS;l++)gl_image_free(&t->level[f][l]);free(t);}
void web_gl_free(web_gl_t *g){
    if(!g||--g->refs>0)return;
    gl_pool_free(g->pool);ALL(programs,gl_program_t,gl_program_free(o));ALL(shaders,gl_source_t,(gl_shader_free(o->s),free(o->source),free(o)));
    ALL(buffers,gl_buffer_t,(free(o->data),free(o)));ALL(textures,gl_texture_t,texture_free(o));ALL(renders,gl_render_t,(gl_image_free(&o->image),free(o)));ALL(frames,gl_frame_t,free(o));ALL(arrays,gl_array_t,free(o));ALL(samplers,gl_filter_t,free(o));ALL(feedbacks,void,free(o));
    gl_image_free(&g->back);gl_image_free(&g->deep);free(g);
}
void web_gl_show(web_gl_t *g,uint32_t *px,int w,int h,int stride,int done){
    for(int y=0;y<g->h&&y<h;y++){
        const uint8_t *s=(const uint8_t *)g->back.px+(size_t)(g->h-1-y)*(size_t)g->w*4;uint32_t *o=px+(size_t)y*(size_t)stride;
        for(int x=0;x<g->w&&x<w;x++,s+=4){uint32_t a=g->alpha?s[3]:255,r=s[0],q=s[1],b=s[2];if(!g->premultiplied&&a<255){r=(r*a+127)/255;q=(q*a+127)/255;b=(b*a+127)/255;}r=r>a?a:r;q=q>a?a:q;b=b>a?a:b;o[x]=a<<24|r<<16|q<<8|b;}
    }
    if(done){g->drawn=0;g->shown=!g->keep;}
}
/* ---- where drawing goes ---- */
static int attached(web_gl_t *g,const gl_attach_t *a,gl_target_t *o){
    if(a->kind==1){gl_texture_t *t=gl_of(&g->textures,a->id);if(!t||!t->format||!t->level[a->face][a->level].px)return 0;*o=(gl_target_t){&t->level[a->face][a->level],t->format,a->layer};return a->layer<o->image->d;}
    if(a->kind==2){gl_render_t *r=gl_of(&g->renders,a->id);if(!r||!r->format||!r->image.px)return 0;*o=(gl_target_t){&r->image,r->format,0};return 1;}
    return 0;
}
int gl_target_of(web_gl_t *g,int draw,int index,gl_target_t *o){
    uint32_t id=draw?g->frame_draw:g->frame_read;const gl_frame_t *f=gl_of(&g->frames,id);
    if(!f){
        if(index<0){if(index==-1?!g->has_depth:!g->has_stencil)return 0;*o=(gl_target_t){&g->deep,gl_format_of(g->has_stencil?0x88f0:0x81a6,0,0),0};return 1;}
        if(index||!(draw?g->default_draw:g->default_read))return 0;
        *o=(gl_target_t){&g->back,gl_format_of(g->alpha?0x8058:0x8051,0,0),0};return 1;
    }
    if(index==-1)return attached(g,&f->depth,o)&&o->format->parts;
    if(index==-2)return attached(g,&f->stencil,o)&&o->image->stencil;
    uint32_t to=draw?f->draw[index]:f->read;if(to<0x8ce0||to>0x8ce7)return 0;
    return attached(g,&f->color[to-0x8ce0],o);
}
uint32_t gl_frame_status(web_gl_t *g,uint32_t id){
    const gl_frame_t *f=gl_of(&g->frames,id);if(!f)return 0x8cd5;
    int any=0,w=0,h=0;
    for(int i=0;i<10;i++){
        const gl_attach_t *a=i<8?&f->color[i]:i==8?&f->depth:&f->stencil;gl_target_t t;if(!a->kind)continue;
        if(!attached(g,a,&t)||!t.image->w||!t.image->h)return 0x8cd6;
        int color=t.format->kind<GL_KIND_DEPTH;if(i<8?!color||!t.format->draws:color||(i==9&&!t.format->stencil)||(i==8&&!t.format->parts))return 0x8cd6;
        if(i<8&&t.format->kind==GL_KIND_FLOAT&&!(g->extensions&32))return 0x8cd6;
        if(any&&(w!=t.image->w||h!=t.image->h)&&g->version<2)return 0x8cd9;
        w=t.image->w;h=t.image->h;any=1;
    }
    return any?0x8cd5:0x8cd7;
}
/* ---- programs ---- */
static void empty(gl_program_t *p){
    gl_shader_free(p->vs);gl_shader_free(p->fs);p->vs=p->fs=NULL;free(p->log);p->log=NULL;free(p->uniforms);free(p->blocks);free(p->links);free(p->inputs);free(p->places);free(p->values);p->uniforms=NULL;p->blocks=NULL;p->links=NULL;p->inputs=NULL;p->places=NULL;p->values=NULL;
    p->uniform_count=p->block_count=p->link_count=p->input_count=p->place_count=p->varyings=p->out_count=p->linked=0;web_arena_free(&p->arena);p->arena=(web_arena_t){0};
}
void gl_program_free(gl_program_t *p){empty(p);for(int i=0;i<p->bound_count;i++)free(p->bound[i].name);for(int i=0;i<p->capture_count;i++)free(p->captured[i]);free(p);}
static int wrong(gl_program_t *p,const char *form,const char *name){char b[300];snprintf(b,sizeof(b),form,name);free(p->log);p->log=strdup(b);return 0;}
#define MORE(v,n) ({int ok_=1;if(((n)&15)==0){void *q_=realloc(v,(size_t)((n)+16)*sizeof(*(v)));if(q_)v=q_;else ok_=0;}ok_;})
/* std140: where a value stands in a block. */
static int aligned(gl_type_t t){
    if(t.array>=0||t.cols>1||t.base==GL_T_STRUCT)return 16;
    return t.rows==1?4:t.rows==2?8:16;
}
static int spread(gl_program_t *p,int pixel,int block,const char *name,gl_type_t t,int reg,int at,int *end){ /* a uniform with all its members; at: in a block */
    char *n;gl_type_t e=t;int count=t.array>=0?t.array:1,size;e.array=t.more;e.more=-1;size=gl_type_size(e);
    at=(at+aligned(t)-1)/aligned(t)*aligned(t);
    if(e.base==GL_T_STRUCT||e.array>=0){
        int from=at;
        for(int i=0;i<count;i++){
            size_t z=strlen(name)+16;char *base=web_arena_alloc(&p->arena,z);if(!base)return 0;
            if(t.array>=0)snprintf(base,z,"%s[%d]",name,i);else snprintf(base,z,"%s",name);
            from=(from+15)/16*16;
            if(e.array>=0){if(!spread(p,pixel,block,base,e,reg+i*size,from,&from))return 0;continue;}
            for(int k=0;k<e.s->count;k++){z=strlen(base)+strlen(e.s->fields[k].name)+2;n=web_arena_alloc(&p->arena,z);if(!n)return 0;snprintf(n,z,"%s.%s",base,e.s->fields[k].name);if(!spread(p,pixel,block,n,e.s->fields[k].type,reg+i*size+e.s->fields[k].at,from,&from))return 0;}
            from=(from+15)/16*16;
        }
        *end=from;return 1;
    }
    int step=e.cols>1?16:0,stride=e.cols>1?16*e.cols:t.array>=0?16:4*e.rows;*end=at+stride*count;
    size_t z=strlen(name)+4;n=web_arena_alloc(&p->arena,z);if(!n)return 0;
    snprintf(n,z,"%s%s",name,t.array>=0?"[0]":"");
    for(int i=0;i<p->uniform_count;i++)if(!strcmp(p->uniforms[i].name,n)){
        gl_uniform_t *u=&p->uniforms[i];if(u->type.base!=e.base||u->type.cols!=e.cols||u->type.rows!=e.rows||u->type.sampler!=e.sampler||u->size!=count)return wrong(p,"Types of uniform '%s' differ between the shaders",n);
        if(pixel)u->pixel=reg;else u->vertex=reg;
        return 1;
    }
    if(!MORE(p->uniforms,p->uniform_count))return 0;
    p->uniforms[p->uniform_count++]=(gl_uniform_t){.name=n,.type=e,.size=count,.parts=size,.block=block,.offset=at,.stride=stride,.step=step,.location=-1,.vertex=pixel?-1:reg,.pixel=pixel?reg:-1};return 1;
}
static const gl_var_t *find(const gl_var_t *v,int n,const char *name){for(int i=0;i<n;i++)if(!strcmp(v[i].name,name))return &v[i];return NULL;}
static int uniforms(gl_program_t *p,const gl_shader_t *s){
    int end=0;
    for(int i=0;i<s->uniform_count;i++){const gl_var_t *u=&s->uniforms[i];if(u->block<0&&u->used&&!spread(p,s->fragment,-1,u->name,u->type,u->reg,0,&end))return 0;}
    for(int b=0;b<s->block_count;b++){
        const gl_block_t *k=&s->blocks[b];int many=k->array>0?k->array:1;
        for(int q=0;q<many;q++){
            size_t z=strlen(k->name)+16;char *name=web_arena_alloc(&p->arena,z);if(!name)return 0;
            if(k->array>0)snprintf(name,z,"%s[%d]",k->name,q);else snprintf(name,z,"%s",k->name);
            int at=0;while(at<p->block_count&&strcmp(p->blocks[at].name,name))at++;
            if(at==p->block_count){if(!MORE(p->blocks,at))return 0;p->blocks[p->block_count++]=(gl_uniforms_t){.name=name};}
            if(s->fragment)p->blocks[at].pixel=1;else p->blocks[at].vertex=1;
            int from=0;for(int i=0;i<k->count;i++){const gl_var_t *u=&s->uniforms[k->first+q*k->count+i];char *full=(char *)(uintptr_t)u->name;if(k->array>0){size_t y=strlen(u->name)+16;full=web_arena_alloc(&p->arena,y);if(!full)return 0;const char *d=strchr(u->name,'.');snprintf(full,y,"%.*s[%d]%s",d?(int)(d-u->name):0,u->name,q,d?d:u->name);}if(!spread(p,s->fragment,at,full,u->type,u->reg,from,&from))return 0;}
            p->blocks[at].size=(from+15)/16*16;
        }
    }
    return 1;
}
static int link(gl_program_t *p){
    const gl_shader_t *v=p->vs,*f=p->fs;if(v->version!=f->version)return wrong(p,"%s","Versions of linked shaders have to match.");
    if(!uniforms(p,v)||!uniforms(p,f))return p->log?0:wrong(p,"%s","out of memory");
    for(int i=0;i<f->in_count;i++){
        const gl_var_t *q=&f->ins[i],*o=find(v->outs,v->out_count,q->name);if(!q->used)continue;
        if(!o)return wrong(p,"FRAGMENT varying %s does not match any VERTEX varying",q->name);
        if(gl_type_size(o->type)!=gl_type_size(q->type)||o->type.base!=q->type.base||o->type.rows!=q->type.rows)return wrong(p,"Types of varying '%s' differ between VERTEX and FRAGMENT shaders.",q->name);
        if(!MORE(p->links,p->link_count))return 0;
        int n=gl_type_size(q->type);p->links[p->link_count++]=(gl_link_t){o->reg,q->reg,n,(uint8_t)(q->flat||q->type.base!=GL_T_FLOAT)};p->varyings+=n;
    }
    if(p->varyings>120)return wrong(p,"%s","too many varyings");
    uint32_t taken=0;
    for(int pass=0;pass<2;pass++)for(int i=0;i<v->in_count;i++){ /* those with a place first */
        const gl_var_t *a=&v->ins[i];if(!a->used)continue;
        int at=a->location,n=a->type.cols*(a->type.array>0?a->type.array:1);for(int k=0;k<p->bound_count&&at<0;k++)if(!strcmp(p->bound[k].name,a->name))at=p->bound[k].location;
        if((at>=0)==pass)continue;
        if(at<0){at=0;while(at+n<=16&&taken>>at&((1u<<n)-1))at++;if(at+n>16)return wrong(p,"%s","too many attributes");}
        if(at+n>16)return wrong(p,"The location of attribute '%s' is out of range",a->name);
        taken|=((1u<<n)-1)<<at;if(!MORE(p->inputs,p->input_count))return 0;
        char *name=web_arena_strndup(&p->arena,a->name,strlen(a->name));p->inputs[p->input_count++]=(gl_input_t){name?name:"",a->type,at,a->reg};
    }
    if(f->version<300){if(f->color>=0)for(int i=0;i<f->colors;i++){p->outs[p->out_count].reg=f->color+4*i;p->outs[p->out_count].n=4;p->outs[p->out_count++].location=i;}}
    else for(int i=0;i<f->out_count;i++){const gl_var_t *o=&f->outs[i];int many=o->type.array>0?o->type.array:1;for(int k=0;k<many&&p->out_count<8;k++){int n=o->type.rows,at=(o->location<0?0:o->location)+k;if(at>7)return wrong(p,"The location of output '%s' is out of range",o->name);p->outs[p->out_count].reg=o->reg+k*n;p->outs[p->out_count].n=n;p->outs[p->out_count++].location=at;}}
    for(int i=0;i<p->capture_count;i++){
        const char *n=p->captured[i];if(!strcmp(n,"gl_Position")&&v->position>=0){p->captures[i].reg=v->position;p->captures[i].n=4;p->capture_types[i]=(gl_type_t){GL_T_FLOAT,1,4,0,-1,-1,NULL};continue;}
        const gl_var_t *o=find(v->outs,v->out_count,n);if(!o)return wrong(p,"Transform feedback varying '%s' does not exist in the vertex shader.",n);
        p->captures[i].reg=o->reg;p->captures[i].n=gl_type_size(o->type);p->capture_types[i]=o->type;
    }
    int words=0,places=0;for(int i=0;i<p->uniform_count;i++)if(p->uniforms[i].block<0){p->uniforms[i].offset=words;words+=p->uniforms[i].parts*p->uniforms[i].size;p->uniforms[i].location=places;places+=p->uniforms[i].size;}
    p->values=calloc((size_t)words+1,4);p->places=calloc((size_t)places+1,sizeof(*p->places));if(!p->values||!p->places)return 0;
    for(int i=0;i<p->uniform_count;i++){gl_uniform_t *u=&p->uniforms[i];if(u->block<0)for(int k=0;k<u->size;k++){p->places[u->location+k].uniform=i;p->places[u->location+k].element=k;}if(u->block<0&&!strncmp(u->name,"gl_DepthRange.",14)){float one=u->name[14]=='n'?0:1;memcpy(p->values+u->offset,&one,4);}}
    p->place_count=places;return 1;
}
void gl_link(web_gl_t *g,gl_program_t *p){
    empty(p);p->vertex=p->attached[0];p->pixel=p->attached[1];
    if(!p->vertex||!p->pixel){wrong(p,"%s","Missing a shader: a vertex and a fragment shader are needed.");return;}
    if(!p->vertex->compiled||!p->pixel->compiled){wrong(p,"%s","Attached shader is not compiled.");return;}
    /* the program keeps its code when the shaders change */
    int outs=g->version>1||g->extensions&GL_X_BUFFERS?8:1;p->vs=gl_shader_compile(p->vertex->source?p->vertex->source:"",0,g->extensions&15,outs);p->fs=gl_shader_compile(p->pixel->source?p->pixel->source:"",1,g->extensions&15,outs);
    if(!p->vs||!p->fs||p->vs->log||p->fs->log){wrong(p,"%s","Attached shader is not compiled.");return;}
    p->linked=link(p);if(!p->linked&&!p->log)wrong(p,"%s","out of memory");
}
void gl_uniform_set(web_gl_t *g,int location,const void *data,int count,int parts,int kind,int transpose){
    gl_program_t *p=gl_of(&g->programs,g->program);if(!p||!p->linked){gl_fail(g,0x502);return;}
    if(location<0||location>=p->place_count){gl_fail(g,0x502);return;}
    const gl_uniform_t *u=&p->uniforms[p->places[location].uniform];int at=p->places[location].element,base=u->type.base;
    if(u->parts!=parts||(count>1&&u->size==1&&!strstr(u->name,"[0]"))||(base==GL_T_FLOAT&&kind!=GL_T_FLOAT)||(base==GL_T_INT&&kind!=GL_T_INT)||(base==GL_T_UINT&&kind!=GL_T_UINT)||(base==GL_T_SAMPLER&&kind!=GL_T_INT)){gl_fail(g,0x502);return;}
    if(count>u->size-at)count=u->size-at;
    uint32_t *o=p->values+u->offset+at*parts;const uint32_t *s=data;
    for(int i=0;i<count;i++,o+=parts,s+=parts)for(int k=0;k<parts;k++){
        uint32_t v=s[transpose?(k%u->type.rows)*u->type.cols+k/u->type.rows:k];
        if(base==GL_T_BOOL){float f;memcpy(&f,&v,4);v=(kind==GL_T_FLOAT?f!=0:v!=0)?~0u:0;}
        if(base==GL_T_SAMPLER&&v>=32){gl_fail(g,0x501);return;}
        o[k]=v;
    }
}
