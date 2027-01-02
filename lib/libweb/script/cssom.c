/* Styles for scripts: declarations of style= and of rules, computed values,
 * the text of style sheets, media queries. The objects over them are in
 * js/css.js. Interface: core.h. */
#include "core.h"
#include "../style/values.h"
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

#define FN(name) static WEB_FN(name)
#define PUSH(v) JS_SetPropertyUint32(c,r,u++,(v))
/* The same value on several sides is written once. */
static void fold(char *v){
    char *at[4];int n=0,depth=0;if(strchr(v,'/')||strchr(v,','))return;
    for(char *q=v;*q;q++){if((q==v||q[-1]==' ')&&!depth){if(n==4)return;at[n++]=q;}if(*q=='(')depth++;if(*q==')')depth--;}
    #define SAME(x,y) (strcspn(at[x]," ")==strcspn(at[y]," ")&&!strncmp(at[x],at[y],strcspn(at[x]," ")))
    if(n==4&&SAME(3,1)){at[3][-1]=0;n=3;}
    if(n==3&&SAME(2,0)){at[2][-1]=0;n=2;}
    if(n==2&&SAME(1,0))at[1][-1]=0;
    #undef SAME
}
/* A word that says what is so anyway, unless it stands alone. */
static void drop_word(char *v,const char *w){
    size_t n=strlen(w);int depth=0;
    for(char *q=v;*q;q++){
        if(*q=='(')depth++;
        if(*q==')')depth--;
        if(depth||(q!=v&&q[-1]!=' ')||strncmp(q,w,n)||(q[n]&&q[n]!=' '&&q[n]!=','))continue;
        if(q[n]==' ')memmove(q,q+n+1,strlen(q+n));else if(q!=v&&q>v+1&&q[-2]!=',')memmove(q-1,q+n,strlen(q+n)+1);
    }
}
/* The normal form of `name: value`; NULL: not valid. The name may change too. */
static char *normal(const char **name,size_t *k,const char *v,size_t z){
    while(z&&(unsigned char)*v<=' '){v++;z--;}
    while(z&&(unsigned char)v[z-1]<=' ')z--;
    if(*k>2&&**name=='-'&&(*name)[1]=='-')return strndup(v,z);
    if(!z)return NULL;
    web_arena_t a={0};css_decls_t d={.arena=&a};char *o=NULL;int id=css_find_property(*name,*k);
    if(css_parse_declaration(&d,*name,*k,v,z,0)&&d.count){
        css_canonical(name,k,&v,&z);char *e;int flex=css_word(*name,*k,"flex");
        if(flex&&css_word(v,z,"none"))o=strdup("0 0 auto");else if(flex&&css_word(v,z,"auto"))o=strdup("1 1 auto");
        else if(flex&&strtod(v,&e)>=0&&e==v+z){if(asprintf(&o,"%.6g 1 0%%",strtod(v,NULL))<0)o=NULL;}
        else o=css_tidy(v,z,css_tidy_how(id),NULL);
        if(o&&css_word(*name,*k,"transition")){static const char *const plain[]={"all","ease","normal"};for(int i=0;i<3;i++)drop_word(o,plain[i]);}
        if(o&&id>=CSS_LONGHANDS&&d.count>1&&!css_word(*name,*k,"background")&&!css_word(*name,*k,"mask")&&!css_word(*name,*k,"list-style")&&(css_tidy_how(id)&CSS_TIDY_LENGTHS||(*k>7&&!memcmp(*name,"border-",7))||css_word(*name,*k,"overflow")))fold(o);
    }
    free(d.list);web_arena_free(&a);return o;
}
FN(decls){ /* text -> [name, value, "important" or "", ...]; with a second argument: descriptors of an @-rule, whatever they are */
    (void)self;size_t k;const char *t=web_str(c,ARG(0),&k);if(!t)return JS_EXCEPTION;
    JSValue r=JS_NewArray(c);uint32_t u=0;css_cur_t cur={t,t+k};web_script_t *owner=JS_GetContextOpaque(c);web_page_t *p=owner?owner->page:NULL;int quirks=p&&web_page_quirks(p);
    while(cur.p<cur.end){
        css_tok_t name;css_cur_t v;int important;css_skip_ws(&cur);if(cur.p>=cur.end)break;
        const char *before=cur.p;if(!css_read_declaration(&cur,&name,&v,&important)){if(cur.p<=before)cur.p=before+1;while(cur.p<cur.end&&*cur.p!=';')cur.p++;if(cur.p<cur.end)cur.p++;continue;}
        char low[80];if(name.n>=sizeof(low))continue;
        int custom=name.n>2&&name.s[0]=='-'&&name.s[1]=='-';for(size_t i=0;i<name.n;i++)low[i]=(char)(!custom&&name.s[i]>='A'&&name.s[i]<='Z'?name.s[i]+32:name.s[i]);
        const char *as=low;size_t z=name.n;char *o=n>1?css_word(low,z,"unicode-range")?strndup(v.p,(size_t)(v.end-v.p)):css_tidy(v.p,(size_t)(v.end-v.p),0,NULL):normal(&as,&z,v.p,(size_t)(v.end-v.p)),*fixed;if(!o&&n<2&&quirks&&(fixed=css_quirk(low,name.n,v.p,(size_t)(v.end-v.p)))){o=normal(&as,&z,fixed,strlen(fixed));free(fixed);}if(!o)continue;
        PUSH(JS_NewStringLen(c,as,z));PUSH(JS_NewString(c,o));PUSH(JS_NewString(c,important?"important":""));free(o);
    }
    JS_FreeCString(c,t);return r;
}
FN(decl){ /* (name, value) -> the normal form or null */
    (void)self;size_t k,z;const char *t=web_str(c,ARG(0),&k),*v=t?web_str(c,ARG(1),&z):NULL;if(!v){JS_FreeCString(c,t);return JS_EXCEPTION;}
    const char *as=t;char *o=normal(&as,&k,v,z),*fixed;web_script_t *owner=JS_GetContextOpaque(c);web_page_t *p=owner?owner->page:NULL;if(!o&&p&&web_page_quirks(p)&&(fixed=css_quirk(t,k,v,z))){o=normal(&as,&k,fixed,strlen(fixed));free(fixed);}JS_FreeCString(c,t);JS_FreeCString(c,v);return web_take_str(c,o);
}
FN(canonical){(void)self;size_t k;const char *t=web_str(c,ARG(0),&k),*q=t;if(!t)return JS_EXCEPTION;css_canonical(&q,&k,NULL,NULL);JSValue r=JS_NewStringLen(c,q,k);JS_FreeCString(c,t);return r;} /* the name of a property that other names mean too */
FN(longhands){ /* of a shorthand; null: it is none */
    (void)self;size_t k;const char *t=web_str(c,ARG(0),&k);if(!t)return JS_EXCEPTION;
    int id=css_find_property(t,k);JSValue r=JS_NewArray(c);uint32_t u=0;const char *piece;if(id<0)while((piece=css_kept_piece(t,k,(int)u)))PUSH(JS_NewString(c,piece));
    JS_FreeCString(c,t);if(u)return r;
    const short *l=id<0?NULL:css_shorthand_list(id);if(!l){JS_FreeValue(c,r);return JS_NULL;}
    for(;*l>=0;l++)PUSH(JS_NewString(c,css_property_name(*l)));
    return r;
}
static css_style_t *from_text(const char *t,size_t k,web_arena_t *a){ /* what these declarations make of an element without a parent */
    css_style_t *s=WEB_NEW(a,css_style_t),*initial=WEB_NEW(a,css_style_t);css_decls_t d={.arena=a};if(!s||!initial)return NULL;
    css_style_initial(initial);css_style_initial(s);css_parse_declarations(&d,t,k);css_env_t e={.em=16,.rem=16,.vw=10,.vh=10,.line_height=16,.arena=a};
    for(size_t i=0;i<d.count;i++)if(d.list[i].prop<CSS_LONGHANDS)css_apply(s,d.list[i].prop,&d.list[i].v,initial,initial,&e);
    free(d.list);return s;
}
FN(decl_value){ /* (declarations, name): what the property is when only a longer or shorter one was written */
    (void)self;size_t k,z;const char *t=web_str(c,ARG(0),&k),*v=t?web_str(c,ARG(1),&z):NULL;if(!v){JS_FreeCString(c,t);return JS_EXCEPTION;}
    web_arena_t m={0};char b[1024]="";int kept=css_find_property(v,z)<0?css_kept_find(v,z):-1;
    if(kept>=0){ /* the last declaration that says something about it */
        css_decls_t d={.arena=&m};css_parse_declarations(&d,t,k);
        for(size_t i=0;i<d.count;i++)if(d.list[i].prop==CSS_KEPT){const css_var_t *q=d.list[i].v.p;char *o=css_kept_part(kept,q->name,q->value),*y=o?css_tidy(o,strlen(o),CSS_TIDY_LOWER|CSS_TIDY_LENGTHS,NULL):NULL;if(y)snprintf(b,sizeof(b),"%s",y);free(o);free(y);}
        free(d.list);web_arena_free(&m);JS_FreeCString(c,t);JS_FreeCString(c,v);return JS_NewString(c,b);
    }
    css_style_t *s=from_text(t,k,&m);if(s)css_serialize(s,css_find_property(v,z),b,sizeof(b));
    web_arena_free(&m);JS_FreeCString(c,t);JS_FreeCString(c,v);return JS_NewString(c,b);
}
FN(kept_names){(void)self;JSValue r=JS_NewArray(c);uint32_t u=0;int listed;const char *t;for(unsigned i=0;(t=css_kept_name(i,&listed));i++){PUSH(JS_NewString(c,t));PUSH(JS_NewBool(c,listed));}return r;} /* [name, among the computed ones, ...] */
FN(property_names){(void)self;JSValue r=JS_NewArray(c);uint32_t u=0;int all=n>0&&JS_ToBool(c,a[0])>0;for(unsigned i=all?CSS_LONGHANDS:0;all||i<CSS_LONGHANDS;i++){const char *t=css_known_name(i);if(!t)break;PUSH(JS_NewString(c,t));}return r;} /* (false) the longhands, (true) the shorthands and other names */
FN(supports){
    (void)self;size_t k,z=0;const char *t=web_str(c,ARG(0),&k),*v=n>1?web_str(c,a[1],&z):NULL;if(!t||(n>1&&!v)){JS_FreeCString(c,t);return JS_EXCEPTION;}
    int ok=n>1?(k>2&&t[0]=='-'&&t[1]=='-')||css_supports(t,k,v,z):css_supports_condition(t,k);if(!ok&&n==1){char *q=NULL;if(asprintf(&q,"(%s)",t)>0)ok=css_supports_condition(q,strlen(q));free(q);}
    JS_FreeCString(c,t);JS_FreeCString(c,v);return JS_NewBool(c,ok);
}
/* ---- computed values ---- */
static const css_style_t *style_of(web_script_t *s,web_page_t *p,web_node_t *n,int pseudo){
    const web_box_t *b=p->tree?web_tree_box(p->tree,n):NULL;
    if(!pseudo&&b)return b->style;
    if(pseudo&&b)for(const web_box_t *k=b->first;k;k=k->next)if(k->pseudo==pseudo&&(!k->node||k->node==n))return k->style;
    if(!p->styler)return NULL;
    if(s->computed_ticks!=p->ticks){web_arena_free(&s->computed);memset(&s->computed,0,sizeof(s->computed));web_map_free(&s->computed_styles);memset(&s->computed_styles,0,sizeof(s->computed_styles));s->computed_ticks=p->ticks;}
    if(!pseudo){const css_style_t *k=web_map_get(&s->computed_styles,n);if(k)return k;}
    web_node_t *up=n->parent;web_extra_t *x=up?web_extra_of(up):NULL;if(x&&x->host&&!up->parent)up=x->host;
    const css_style_t *parent=up&&up->type==LXB_DOM_NODE_TYPE_ELEMENT?style_of(s,p,up,0):css_styler_initial(p->styler);if(!parent)return NULL;
    web_node_t *chain[256];int k=0;for(web_node_t *q=n->parent;q&&q->type==LXB_DOM_NODE_TYPE_ELEMENT&&k<256;q=q->parent)chain[k++]=q;
    for(int i=k;i--;)css_styler_enter(p->styler,chain[i]);
    size_t z=0;const char *in=css_attr(n,"style",&z);css_style_t *o;
    if(pseudo){const css_style_t *me=style_of(s,p,n,0);o=me?css_styler_style(p->styler,n,pseudo,me,NULL,0,&s->computed):NULL;}
    else o=css_styler_style(p->styler,n,0,parent,in,z,&s->computed);
    for(int i=0;i<k;i++)css_styler_leave(p->styler,chain[i]);
    if(o&&!pseudo)web_map_set(&s->computed_styles,n,o);
    return o;
}
static JSValue pixels(JSContext *c,float v){char b[40];double x=round((double)v*10000)/10000;snprintf(b,sizeof(b),"%.6gpx",x==0?0:x);return JS_NewString(c,b);}
/* A property that is only kept, as a computed value; free(). */
static char *kept_value(web_script_t *s,web_page_t *p,web_node_t *n,int pseudo,int id){
    const css_style_t *y=style_of(s,p,n,pseudo);char *v=NULL;if(!y)return NULL;
    web_node_t *chain[256];int k=0;for(web_node_t *q=n->parent;q&&q->type==LXB_DOM_NODE_TYPE_ELEMENT&&k<256;q=q->parent)chain[k++]=q;
    for(int i=k;i--;)css_styler_enter(p->styler,chain[i]);
    size_t z=0;const char *in=css_attr(n,"style",&z);v=css_styler_kept(p->styler,n,pseudo,id,in,z);
    for(int i=0;i<k;i++)css_styler_leave(p->styler,chain[i]);
    if(v&&strstr(v,"var(")){web_arena_t a={0};size_t m=0;char *r=css_resolve_vars(y->vars,v,strlen(v),&a,&m);free(v);v=r&&css_kept_valid(id,r,m)?strndup(r,m):NULL;web_arena_free(&a);}
    int up=!v?css_kept_inherited(id):!strcasecmp(v,"inherit")||(css_kept_inherited(id)&&(!strcasecmp(v,"unset")||!strcasecmp(v,"revert")));
    if(up||!v||!strcasecmp(v,"initial")||!strcasecmp(v,"unset")||!strcasecmp(v,"revert")||!strcasecmp(v,"revert-layer")){
        free(v);web_node_t *q=pseudo?n:n->parent;web_extra_t *x=q?web_extra_of(q):NULL;if(x&&x->host&&!q->parent)q=x->host;
        if(up&&q&&q->type==LXB_DOM_NODE_TYPE_ELEMENT)return kept_value(s,p,q,0,id);
        return strdup(css_kept_initial(id));
    }
    css_media_t m=web_page_media(p);css_env_t e={.em=y->font_size,.rem=css_styler_initial(p->styler)->em_parent,.vw=m.width,.vh=m.height,.line_height=css_line_height(y),.dark=m.dark,.current=y->color};if(e.rem<=0)e.rem=16;
    static const struct {const char *name,*from,*to;} same[]={{"font-stretch","normal","100%"},{"font-stretch","ultra-condensed","50%"},{"font-stretch","extra-condensed","62.5%"},{"font-stretch","condensed","75%"},{"font-stretch","semi-condensed","87.5%"},{"font-stretch","semi-expanded","112.5%"},{"font-stretch","expanded","125%"},{"font-stretch","extra-expanded","150%"},{"font-stretch","ultra-expanded","200%"},{"text-size-adjust","none","100%"}};
    for(size_t i=0;i<sizeof(same)/sizeof(*same);i++)if(!strcmp(same[i].name,css_kept_name((unsigned)id,NULL))&&!strcasecmp(v,same[i].from)){free(v);return strdup(same[i].to);}
    char *o=css_tidy(v,strlen(v),CSS_TIDY_LOWER|(css_kept_initial(id)[0]=='0'&&strstr(css_kept_initial(id),"px")?CSS_TIDY_LENGTHS:0),&e);free(v);return o;
}
char *web_kept(web_page_t *p,web_node_t *n,const char *name){int k=css_kept_find(name,strlen(name));return p->script&&k>=0&&web_connected(p,n)?kept_value(p->script,p,n,0,k):NULL;}
FN(computed){ /* (element, pseudo number, name) */
    WEB_SCRIPT(c);web_node_t *me=web_node_of(ARG(0));int pseudo=0;JS_ToInt32(c,&pseudo,ARG(1));size_t k;const char *t=web_str(c,ARG(2),&k);if(!me||!t){JS_FreeCString(c,t);return JS_NewString(c,"");}
    p=me->owner_document->user;if(p->script)s=p->script;
    web_page_update(p);const css_style_t *y=web_connected(p,me)?style_of(s,p,me,pseudo):NULL;JSValue r=JS_NewString(c,"");if(!y)goto out;
    if(k>2&&t[0]=='-'&&t[1]=='-'){const css_var_t *v=css_var_find(y->vars,t,k);if(v){JS_FreeValue(c,r);const char *q=v->value;size_t z=v->length;while(z&&(unsigned char)*q<=' '){q++;z--;}while(z&&(unsigned char)q[z-1]<=' ')z--;r=JS_NewStringLen(c,q,z);}goto out;}
    int id=css_find_property(t,k);if(id<0){int q=css_kept_find(t,k);char *v=q<0?NULL:kept_value(s,p,me,pseudo,q);if(v){JS_FreeValue(c,r);r=JS_NewString(c,v);free(v);}goto out;}
    const web_box_t *b=pseudo?NULL:web_tree_box(p->tree,me);
    if(b&&b->inner!=BOX_INLINE){ /* what the layout made of it */
        float pad=y->box_sizing?0:1,v=NAN;int pos=y->position==CSS_ABSOLUTE||y->position==CSS_FIXED;
        switch(id){
        case CSS_P_WIDTH:v=max_f(b->w-pad*box_hpad(b),0);break;
        case CSS_P_HEIGHT:v=max_f(b->h-pad*box_vpad(b),0);break;
        case CSS_P_MARGIN_TOP:v=b->margin[0];break;case CSS_P_MARGIN_RIGHT:v=b->margin[1];break;case CSS_P_MARGIN_BOTTOM:v=b->margin[2];break;case CSS_P_MARGIN_LEFT:v=b->margin[3];break;
        case CSS_P_PADDING_TOP:v=b->padding[0];break;case CSS_P_PADDING_RIGHT:v=b->padding[1];break;case CSS_P_PADDING_BOTTOM:v=b->padding[2];break;case CSS_P_PADDING_LEFT:v=b->padding[3];break;
        case CSS_P_TOP:case CSS_P_LEFT:case CSS_P_RIGHT:case CSS_P_BOTTOM:
            if(pos){
                const web_box_t *u=b->parent;while(u&&u->parent&&(y->position==CSS_FIXED?1:u->style->position==CSS_STATIC&&!u->style->transform))u=u->parent;
                float x0,y0,x1,y1;if(!u)break;web_box_origin(b,&x0,&y0);web_box_origin(u,&x1,&y1);float w=u->parent?u->w:p->width,h=u->parent?u->h:p->height;if(u->parent){x1+=u->border[3];y1+=u->border[0];w-=u->border[1]+u->border[3];h-=u->border[0]+u->border[2];}
                v=id==CSS_P_TOP?y0-y1-b->margin[0]:id==CSS_P_LEFT?x0-x1-b->margin[3]:id==CSS_P_RIGHT?x1+w-x0-b->w-b->margin[1]:y1+h-y0-b->h-b->margin[2];
            }else if(y->position==CSS_RELATIVE){
                char near[64],far[64];css_serialize(y,id,near,sizeof(near));css_serialize(y,id==CSS_P_TOP?CSS_P_BOTTOM:id==CSS_P_BOTTOM?CSS_P_TOP:id==CSS_P_LEFT?CSS_P_RIGHT:CSS_P_LEFT,far,sizeof(far));
                if(!strcmp(near,"auto"))v=strcmp(far,"auto")?-strtof(far,NULL):0;
            }break;
        case CSS_P_MIN_WIDTH:case CSS_P_MIN_HEIGHT:{char o[16];css_serialize(y,id,o,sizeof(o));if(!strcmp(o,"auto")&&!(b->parent&&(b->parent->inner==BOX_FLEX||b->parent->inner==BOX_GRID)))v=0;break;}
        case CSS_P_GRID_COLUMNS:case CSS_P_GRID_ROWS:{
            const float *x=id==CSS_P_GRID_COLUMNS?b->track_x:b->track_y;int count=id==CSS_P_GRID_COLUMNS?b->track_cols:b->track_rows;if(b->inner!=BOX_GRID||!x||!count)break;
            char o[2048];size_t u=0;for(int i=0;i<count&&u<sizeof(o)-20;i++)u+=(size_t)snprintf(o+u,sizeof(o)-u,"%s%.6gpx",i?" ":"",round((double)x[i*2+1]*1000)/1000);JS_FreeValue(c,r);r=JS_NewString(c,o);goto out;}
        case CSS_P_ORIGIN:case CSS_P_PERSPECTIVE_ORIGIN:{
            const css_pos_list_t *q=y->perspective_origin;int own=id==CSS_P_ORIGIN,set=own?y->origin_set:q!=NULL;char o[120],z[40]="";if(own&&set&&y->origin_z!=0)snprintf(z,sizeof(z)," %.6gpx",(double)y->origin_z);
            snprintf(o,sizeof(o),"%.6gpx %.6gpx%s",round((double)(set?css_len(own?&y->origin_x:&q->x,b->w):b->w/2)*1000)/1000,round((double)(set?css_len(own?&y->origin_y:&q->y,b->h):b->h/2)*1000)/1000,z);JS_FreeValue(c,r);r=JS_NewString(c,o);goto out;}
        case CSS_P_TRANSFORM:{
            int part=0;for(const css_transform_t *i=y->transform;i;i=i->next)part|=i->fn==CSS_TF_TRANSLATE&&(i->x.t||i->x.pct!=0||i->y.t||i->y.pct!=0);if(!part)break; /* percentages are of the box */
            css_transform_t whole={.fn=CSS_TF_MATRIX};css_mat_one(whole.m);css_transform_apply(whole.m,y->transform,b->w,b->h);css_style_t copy=*y;copy.transform=&whole;char o[400];css_serialize(&copy,id,o,sizeof(o));JS_FreeValue(c,r);r=JS_NewString(c,o);goto out;}
        default:break;
        }
        if(!isnan(v)){JS_FreeValue(c,r);r=pixels(c,v);goto out;}
    }
    char o[4096];css_serialize_name(y,t,k,o,sizeof(o));
    JS_FreeValue(c,r);r=JS_NewString(c,o);
out:
    JS_FreeCString(c,t);return r;
}
/* ---- style sheets ---- */
FN(rules){ /* text -> [name of the at-rule or "", what stands before the block, the block or null, ...] */
    (void)self;size_t k;const char *t=web_str(c,ARG(0),&k);if(!t)return JS_EXCEPTION;
    JSValue r=JS_NewArray(c);uint32_t u=0;css_cur_t cur={t,t+k};
    for(;;){
        css_skip_ws(&cur);css_cur_t start=cur;css_tok_t first=css_next_solid(&cur);if(first.t==CSS_T_END)break;
        if(first.t==CSS_T_DELIM&&(first.c==';'||first.c=='}'))continue;
        const char *from=first.t==CSS_T_AT?cur.p:start.p,*end=NULL,*a0=NULL,*a1=NULL;if(first.t!=CSS_T_AT)cur=start;
        for(;;){
            css_cur_t at=cur;css_tok_t x=css_next(&cur);if(x.t==CSS_T_END){end=cur.end;break;}
            if(x.t==CSS_T_FUNC){css_block(&cur,')');continue;}
            if(x.t!=CSS_T_DELIM)continue;
            if(x.c=='('||x.c=='['){css_block(&cur,x.c=='('?')':']');continue;}
            if(x.c==';'&&first.t==CSS_T_AT){end=at.p;break;}
            if(x.c=='{'){end=at.p;css_cur_t in=css_block(&cur,'}');a0=in.p;a1=in.end;break;}
        }
        while(end>from&&(unsigned char)end[-1]<=' ')end--;
        while(from<end&&(unsigned char)*from<=' ')from++;
        if(first.t!=CSS_T_AT&&!a0)break;
        char low[40]="";if(first.t==CSS_T_AT)for(size_t i=0;i<first.n&&i<sizeof(low)-1;i++){low[i]=(char)(first.s[i]>='A'&&first.s[i]<='Z'?first.s[i]+32:first.s[i]);low[i+1]=0;}
        PUSH(JS_NewString(c,low));PUSH(JS_NewStringLen(c,from,(size_t)(end-from)));PUSH(a0?JS_NewStringLen(c,a0,(size_t)(a1-a0)):JS_NULL);
    }
    JS_FreeCString(c,t);return r;
}
static JSClassID sheet_class;
static void sheet_gone(JSRuntime *rt,JSValue v){ /* one that is still in use goes with its page */
    (void)rt;web_sheet_t *k=JS_GetOpaque(v,sheet_class);if(k&&k->adopted==2){
        web_page_t *p=web_page_by_serial(k->page);if(p)web_sheet_drop(p,k->sheet);else css_sheet_free(k->sheet);
        free(k->text);free(k->base);free(k);}
}
static web_sheet_t *sheet_of(web_page_t *p,JSValueConst v){
    web_sheet_t *k=JS_GetOpaque(v,sheet_class);if(k)return k;
    web_node_t *n=web_node_of(v);for(k=p->sheets;k&&n;k=k->next)if(k->node==n)return k;
    return NULL;
}
FN(sheet_new){
    WEB_SCRIPT(c);if(!JS_IsRegisteredClass(JS_GetRuntime(c),sheet_class)){JSClassDef d={"StyleSheetData",sheet_gone,NULL,NULL,NULL};JS_NewClass(JS_GetRuntime(c),sheet_class,&d);}
    web_sheet_t *k=calloc(1,sizeof(*k));JSValue r=JS_NewObjectClass(c,(int)sheet_class);if(!k||JS_IsException(r)){free(k);return r;}
    static uint32_t serial;k->serial=__atomic_add_fetch(&serial,1,__ATOMIC_RELAXED)|0x80000000u;k->adopted=2;k->page=p->serial;k->base=strdup(p->base);JS_SetOpaque(r,k);return r;
}
/* (element or data of a sheet) -> [address or null, text or null when it may not be read, disabled, media] */
FN(sheet_info){
    WEB_SCRIPT(c);web_node_t *k=web_node_of(ARG(0));if(k)p=k->owner_document->user;
    web_sheet_t *x=sheet_of(p,ARG(0));if(!x||x->fetch)return JS_NULL;
    JSValue r=JS_NewArray(c);uint32_t u=0;int mine=!x->url||web_page_same_origin(p,x->base?x->base:x->url)||(k&&web_has(k,"crossorigin"));
    PUSH(x->url?JS_NewString(c,x->url):JS_NULL);PUSH(mine?JS_NewStringLen(c,x->text?x->text:"",x->text?x->length:0):JS_NULL);PUSH(JS_NewBool(c,x->disabled));PUSH(x->cond?JS_NewStringLen(c,x->cond->text,x->cond->length):JS_NewString(c,""));PUSH(JS_NewUint32(c,x->serial));return r;
}
FN(sheet_add){ /* (sheet, text): at its end */
    WEB_SCRIPT(c);web_node_t *k=web_node_of(ARG(0));if(k)p=k->owner_document->user;
    web_sheet_t *x=sheet_of(p,ARG(0));size_t z;const char *t=x?web_str(c,ARG(1),&z):NULL;if(!t)return JS_FALSE;
    char *o=malloc(x->length+z+1);if(o){if(x->text)memcpy(o,x->text,x->length);memcpy(o+x->length,t,z);o[x->length+z]=0;web_sheet_write(p,x,o,x->length+z);}JS_FreeCString(c,t);return JS_TRUE;
}
FN(selector_ok){WEB_SCRIPT(c);size_t k;const char *t=web_str(c,ARG(0),&k);if(!t)return JS_EXCEPTION;int ok=web_selector(s,t,k)!=NULL;JS_FreeCString(c,t);return JS_NewBool(c,ok);}
FN(sheet_write){ /* (sheet, text or undefined, disabled or undefined, media or undefined) */
    WEB_SCRIPT(c);web_node_t *k=web_node_of(ARG(0));if(k)p=k->owner_document->user;
    web_sheet_t *x=sheet_of(p,ARG(0));if(!x)return JS_FALSE;
    if(!JS_IsUndefined(ARG(1))){size_t z;const char *t=web_str(c,a[1],&z);char *o=t?malloc(z+1):NULL;if(o){memcpy(o,t,z);o[z]=0;web_sheet_write(p,x,o,z);}JS_FreeCString(c,t);}
    if(!JS_IsUndefined(ARG(2))){x->disabled=JS_ToBool(c,a[2])>0;web_page_dirty(p,WEB_DIRTY_SHEETS);}
    if(!JS_IsUndefined(ARG(3))){char *t=web_js_dup(c,a[3]);free(x->cond);x->cond=NULL;if(t&&*t){x->cond=calloc(1,sizeof(css_cond_t)+strlen(t)+1);if(x->cond){char *q=(char *)(x->cond+1);strcpy(q,t);x->cond->text=q;x->cond->length=strlen(q);}}free(t);web_page_dirty(p,WEB_DIRTY_SHEETS);}
    return JS_TRUE;
}
FN(sheet_nodes){WEB_SCRIPT(c);JSValue r=JS_NewArray(c);uint32_t u=0;for(web_sheet_t *k=p->sheets;k;k=k->next)if(k->node&&!k->fetch&&!k->failed)PUSH(web_wrap(c,k->node));return r;}
FN(adopt){ /* ([data, ...], root or null) for the document or a shadow root */
    WEB_SCRIPT(c);web_node_t *root=web_node_of(ARG(1));
    web_sheet_t *list[256];size_t count=0;uint32_t len=0;JSValue l=JS_GetPropertyStr(c,ARG(0),"length");JS_ToUint32(c,&len,l);
    for(uint32_t i=0;i<len&&count<256;i++){JSValue v=JS_GetPropertyUint32(c,a[0],i);web_sheet_t *k=JS_GetOpaque(v,sheet_class);if(k)list[count++]=k;JS_FreeValue(c,v);}
    if(root)web_sheets_adopt_in(p,root,list,count);else web_sheets_adopt(p,list,count);
    return JS_UNDEFINED;
}
void web_cssom_free(web_script_t *s){web_page_t *p=s->page;web_sheets_adopt(p,NULL,0);for(size_t i=0;i<p->root_count;i++)web_sheets_adopt_in(p,p->roots[i],NULL,0);
    web_arena_free(&s->computed);web_map_free(&s->computed_styles);}
/* ---- animations of scripts ---- */
FN(ease){ /* (timing function, 0..1) */
    (void)self;size_t k;const char *t=web_str(c,ARG(0),&k);if(!t)return JS_EXCEPTION;
    css_cur_t z={t,t+k};css_timing_t o;double x=web_num(c,ARG(1),0);int ok=css_read_timing(&z,&o);JS_FreeCString(c,t);return JS_NewFloat64(c,ok?css_ease(&o,x):x);
}
FN(mix){ /* (property, value, value, 0..1) -> the text between them */
    (void)self;size_t k,z[2];const char *name=web_str(c,ARG(0),&k),*v[2]={name?web_str(c,ARG(1),&z[0]):NULL,NULL};v[1]=v[0]?web_str(c,ARG(2),&z[1]):NULL;JSValue r=JS_EXCEPTION;if(!v[1])goto out;
    double t=web_num(c,ARG(3),0);r=JS_NewString(c,v[t<0.5?0:1]);int id=css_find_property(name,k);if(id<0||id>=CSS_LONGHANDS)goto out;
    web_arena_t m={0};css_style_t *s[3]={0};css_env_t e={.em=16,.rem=16,.vw=800,.vh=600,.line_height=16,.arena=&m};int ok=1;
    for(int i=0;i<3;i++){if(!(s[i]=WEB_NEW(&m,css_style_t))){ok=0;break;}css_style_initial(s[i]);}
    for(int i=0;i<2&&ok;i++){css_decls_t d={.arena=&m};ok=css_parse_declaration(&d,name,k,v[i],z[i],0)&&d.count;if(ok)css_apply(s[i],id,&d.list[0].v,s[2],s[2],&e);free(d.list);}
    if(ok&&css_mix(s[2],id,s[0],s[1],t,&m)){char b[2048];css_serialize(s[2],id,b,sizeof(b));if(*b){JS_FreeValue(c,r);r=JS_NewString(c,b);}}
    web_arena_free(&m);
out:
    JS_FreeCString(c,name);JS_FreeCString(c,v[0]);JS_FreeCString(c,v[1]);return r;
}
FN(override){ /* (element, key, declarations or null) */
    WEB_SCRIPT(c);web_node_t *k=web_node_of(ARG(0));int32_t key=0;JS_ToInt32(c,&key,ARG(1));if(!k)return JS_UNDEFINED;
    char *t=JS_IsNull(ARG(2))?NULL:web_js_dup(c,ARG(2));web_anims_override(k->owner_document->user,k,key,t);free(t);return JS_UNDEFINED;
}
/* ---- the rest ---- */
FN(media_text){WEB_SCRIPT(c);size_t k;const char *t=web_str(c,ARG(0),&k);if(!t)return JS_EXCEPTION;css_media_t m=web_page_media(p);char *r=css_media_text(t,k,&m);JS_FreeCString(c,t);return web_take_str(c,r);}
FN(media){WEB_SCRIPT(c);size_t k;const char *t=web_str(c,ARG(0),&k);if(!t)return JS_EXCEPTION;css_media_t m=web_page_media(p);int ok=!k||css_media_match(t,k,&m);JS_FreeCString(c,t);return JS_NewBool(c,ok);}
FN(color){ /* text -> 0xAARRGGBB or null, for canvas */
    (void)self;size_t k;const char *t=web_str(c,ARG(0),&k);if(!t)return JS_EXCEPTION;
    css_color_t o;css_env_t e={.current=0xff000000u};int ok=css_parse_color(t,k,&e,&o);JS_FreeCString(c,t);return ok?JS_NewUint32(c,o):JS_NULL;
}
FN(escape){ /* CSS.escape */
    (void)self;size_t k;const char *t=web_str(c,ARG(0),&k);if(!t)return JS_EXCEPTION;
    char *o=malloc(k*8+4);size_t u=0;if(!o){JS_FreeCString(c,t);return JS_ThrowOutOfMemory(c);}
    for(size_t i=0;i<k;i++){
        unsigned char x=(unsigned char)t[i];int digit=x>='0'&&x<='9';
        if(!x){memcpy(o+u,"\xef\xbf\xbd",3);u+=3;}else if(x<32||x==127||(digit&&(i==0||(i==1&&*t=='-'))))u+=(size_t)sprintf(o+u,"\\%x ",x);
        else if(x>=128||x=='-'||x=='_'||digit||(x>='a'&&x<='z')||(x>='A'&&x<='Z')){if(x=='-'&&k==1)o[u++]='\\';o[u++]=(char)x;}else{o[u++]='\\';o[u++]=(char)x;}
    }
    JSValue r=JS_NewStringLen(c,o,u);free(o);JS_FreeCString(c,t);return r;
}
/* Fonts added by scripts: (family, weight text, italic, unicode-range or null, bytes) -> does FreeType take it */
FN(font_add){
    WEB_SCRIPT(c);size_t k=0;char *local=JS_IsString(ARG(4))?web_js_dup(c,a[4]):NULL;uint8_t *b=local?NULL:web_bytes(c,ARG(4),&k);char *family=web_js_dup(c,ARG(0)),*range=JS_IsString(ARG(3))?web_js_dup(c,a[3]):NULL;int lo=400,hi=400;const char *w=JS_ToCString(c,ARG(1));
    if(w){if(!strcmp(w,"bold"))lo=hi=700;else if(sscanf(w,"%d %d",&lo,&hi)==1)hi=lo;}JS_FreeCString(c,w);
    int ok=0;if((local||(b&&k))&&family&&p->fonts){int f=web_fonts_declare(p->fonts,family,lo,hi,JS_ToBool(c,ARG(2))>0,range,NULL);ok=f>=0&&(local?web_fonts_load_local(p->fonts,f,local):web_fonts_load(p->fonts,f,b,k));}
    free(family);free(range);free(local);if(ok)web_page_dirty(p,WEB_DIRTY_TREE);return JS_NewBool(c,ok);
}
/* () -> the numbers of the fonts of @font-face rules; (font, text) -> those this text uses, undefined: not a font */
FN(font_faces){
    WEB_SCRIPT(c);web_page_update(p);JSValue r=JS_NewArray(c);int face[64];unsigned count=0,k=0;
    if(n){
        web_arena_t arena={0};css_style_t style;size_t length;const char *font=JS_ToCString(c,a[0]),*t=JS_ToCStringLen(c,&length,ARG(1));int ok=font&&t&&web_font_style(p,&arena,font,&style);
        if(ok)count=web_fonts_used(p->fonts,&style,t,length,face,64);
        JS_FreeCString(c,font);JS_FreeCString(c,t);web_arena_free(&arena);if(!ok){JS_FreeValue(c,r);return JS_UNDEFINED;}
        for(unsigned i=0;i<count;i++)JS_SetPropertyUint32(c,r,k++,JS_NewInt32(c,face[i]));
    }else for(size_t i=0;i<p->face_count;i++)if(web_page_face(p,p->faces[i].face))JS_SetPropertyUint32(c,r,k++,JS_NewInt32(c,p->faces[i].face));
    return r;
}
/* (number) -> family, style, weight, unicode-range, 0 not asked for 1 loading 2 loaded 3 failed */
FN(font_face){
    WEB_SCRIPT(c);int i=-1;JS_ToInt32(c,&i,ARG(0));web_face_info_t f;if(!web_fonts_info(p->fonts,i,&f))return JS_UNDEFINED;
    const css_font_face_t *rule=web_page_face(p,i);char w[32];snprintf(w,sizeof(w),f.weight_min==f.weight_max?"%d":"%d %d",f.weight_min,f.weight_max);
    JSValue r=JS_NewArray(c);JS_SetPropertyUint32(c,r,0,JS_NewString(c,f.family));JS_SetPropertyUint32(c,r,1,JS_NewString(c,f.italic?"italic":"normal"));JS_SetPropertyUint32(c,r,2,JS_NewString(c,strcmp(w,"400")?w:"normal"));
    JS_SetPropertyUint32(c,r,3,JS_NewString(c,rule&&rule->range?rule->range:"U+0-10FFFF"));JS_SetPropertyUint32(c,r,4,JS_NewInt32(c,f.ready?2:f.failed?3:f.wanted));return r;
}
FN(font_local){ /* (name or bytes): can a FontFace use it */
    WEB_SCRIPT(c);if(JS_IsString(ARG(0))){char *n=web_js_dup(c,a[0]);int ok=n&&web_fonts_try(p->fonts,n,NULL,0);free(n);return JS_NewBool(c,ok);}
    size_t k=0;uint8_t *b=web_bytes(c,ARG(0),&k);return JS_NewBool(c,b&&web_fonts_try(p->fonts,NULL,b,k));
}
FN(font_want){WEB_SCRIPT(c);int i=-1;JS_ToInt32(c,&i,ARG(0));web_fonts_want(p->fonts,i);web_page_want_fonts(p);return JS_UNDEFINED;}
FN(font_check){WEB_SCRIPT(c);return JS_NewInt32(c,p->fonts_loading);}
static void ids(void){JS_NewClassID(&sheet_class);}
static const JSCFunctionListEntry own[]={
    JS_CFUNC_DEF("decls",1,decls),JS_CFUNC_DEF("decl",2,decl),JS_CFUNC_DEF("mediaText",1,media_text),JS_CFUNC_DEF("longhands",1,longhands),JS_CFUNC_DEF("canonical",1,canonical),JS_CFUNC_DEF("kept",0,kept_names),JS_CFUNC_DEF("declValue",2,decl_value),JS_CFUNC_DEF("properties",0,property_names),JS_CFUNC_DEF("supports",1,supports),JS_CFUNC_DEF("computed",3,computed),
    JS_CFUNC_DEF("rules",1,rules),JS_CFUNC_DEF("sheetNew",0,sheet_new),JS_CFUNC_DEF("sheetInfo",1,sheet_info),JS_CFUNC_DEF("sheetWrite",4,sheet_write),JS_CFUNC_DEF("sheetAdd",2,sheet_add),JS_CFUNC_DEF("selectorOk",1,selector_ok),JS_CFUNC_DEF("ease",2,ease),JS_CFUNC_DEF("mix",4,mix),JS_CFUNC_DEF("override",3,override),JS_CFUNC_DEF("sheetNodes",0,sheet_nodes),JS_CFUNC_DEF("adopt",1,adopt),
    JS_CFUNC_DEF("media",1,media),JS_CFUNC_DEF("color",1,color),JS_CFUNC_DEF("cssEscape",1,escape),JS_CFUNC_DEF("fontAdd",5,font_add),JS_CFUNC_DEF("fontFaces",2,font_faces),JS_CFUNC_DEF("fontFace",1,font_face),JS_CFUNC_DEF("fontLocal",1,font_local),JS_CFUNC_DEF("fontWant",1,font_want),JS_CFUNC_DEF("fontsLoading",0,font_check)};
void web_add_cssom(JSContext *c,JSValue to){static pthread_once_t once=PTHREAD_ONCE_INIT;pthread_once(&once,ids);WEB_LIST(c,to,own);}
