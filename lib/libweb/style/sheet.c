/* A style sheet: rules, nesting, at-rules, and the media and container
 * queries their conditions ask. Interface: css.h. */
#include "values.h"
#include <lexbor/dom/interfaces/character_data.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

/* ---- queries ---- */
typedef struct {const css_media_t *media;float w,h,em;const css_vars_t *vars;int container;} query_t;
static const char *const unknown_words="-webkit-device-pixel-ratio|-webkit-min-device-pixel-ratio|-webkit-max-device-pixel-ratio";
static int compare(double a,char op,double b){ /* l is <=, g is >= */
    double e=1e-6*(fabs(b)+1);
    return op=='<'?a<b-e:op=='>'?a>b+e:op=='l'?a<=b+e:op=='g'?a>=b-e:fabs(a-b)<=e;
}
static int feature_value(const query_t *q,const char *name,size_t n,double *v){ /* 1 length, 2 ratio, 3 resolution, 4 number */
    css_tok_t t={.t=CSS_T_IDENT,.s=name,.n=n};
    const css_media_t *m=q->media;double w=q->container?q->w:m->width,h=q->container?q->h:m->height;
    switch(css_keyword(&t,"width|inline-size|device-width|height|block-size|device-height|aspect-ratio|device-aspect-ratio|resolution|-webkit-device-pixel-ratio|color|color-index|monochrome|grid|horizontal-viewport-segments|vertical-viewport-segments")){
    case 0:case 1:case 2:*v=w;return w<0?0:1;
    case 3:case 4:case 5:*v=h;return h<0?0:1;
    case 6:case 7:*v=h>0?w/h:0;return h<0?0:2;
    case 8:*v=m->dppx;return 3;
    case 9:*v=m->dppx;return 4;
    case 10:*v=8;return 4;
    case 14:case 15:*v=1;return 4;
    case 11:case 12:case 13:*v=0;return 4;
    default:return 0;
    }
}
static int query_number(const query_t *q,css_cur_t *c,int want,double *v){ /* want: what feature_value() said, 0 anything */
    css_env_t e={.em=q->container?q->em:16,.rem=16,.vw=q->media?q->media->width:0,.vh=q->media?q->media->height:0};web_arena_t a={0};e.arena=&a;
    css_value_t x;int kind,ok=css_read_number(c,&e,&kind,&x);
    if(ok){*v=x.n;if(kind==1){css_len_t l=css_compute_len(&x,&e);*v=l.px;}}
    web_arena_free(&a);
    if(ok&&kind==0&&css_delim(c,'/')){css_value_t d;if(!css_read_number(c,&e,&kind,&d)||d.n==0)return 0;*v/=d.n;}
    if(ok&&want&&!(*v==0&&kind==0))ok=want==1?kind==1:want==3?kind==5:kind==0;
    return ok;
}
static char comparison(css_cur_t *c){
    char op=css_delim(c,'<')?'<':css_delim(c,'>')?'>':css_delim(c,'=')?'=':0;
    if(op=='<'||op=='>'){if(c->p<c->end&&*c->p=='='){c->p++;op=op=='<'?'l':'g';}}
    return op;
}
static int condition(const query_t *,css_cur_t *,unsigned depth);
static int feature(const query_t *q,css_cur_t c){ /* 1 true, 0 false, -1 unknown */
    double v,a,b;css_skip_ws(&c);css_cur_t start=c;css_tok_t t=css_next_solid(&c);
    if(t.t==CSS_T_IDENT){
        size_t n=t.n;const char *s=t.s;int edge=0;
        if(n>4&&!strncasecmp(s,"min-",4)){s+=4;n-=4;edge='g';}
        else if(n>4&&!strncasecmp(s,"max-",4)){s+=4;n-=4;edge='l';}
        else if(css_keyword(&t,unknown_words)>=1){edge=css_keyword(&t,unknown_words)==1?'g':'l';s="-webkit-device-pixel-ratio";n=26;}
        int kind=feature_value(q,s,n,&v);
        if(css_end(c)){
            if(kind)return v!=0;
            static const char yes[]="hover|any-hover|pointer|any-pointer|scripting|prefers-reduced-motion|update|overflow-block|overflow-inline|dynamic-range|color-gamut|display-mode|prefers-color-scheme|orientation|device-posture|-webkit-transform-3d";
            int k=css_keyword(&t,yes);if(k==0||k==1)return !q->media->touch;
            return k==4?q->media->scripting:k==5?q->media->reduced_motion:k>=0?1:css_keyword(&t,"prefers-contrast|prefers-reduced-transparency|forced-colors")>=0?0:-1;
        }
        if(css_delim(&c,':')){
            if(kind){if(!query_number(q,&c,kind,&a)||!css_end(c))return -1;return compare(v,edge?(char)edge:'=',a);}
            css_tok_t w=css_next_solid(&c);if(w.t!=CSS_T_IDENT&&w.t!=CSS_T_NUM)return -1;
            const css_media_t *m=q->media;
            switch(css_keyword(&t,"orientation|hover|any-hover|pointer|any-pointer|prefers-color-scheme|prefers-reduced-motion|prefers-contrast|?|prefers-reduced-transparency|?|forced-colors|display-mode|scripting|update|overflow-block|overflow-inline|color-gamut|dynamic-range|?|device-posture|?|-webkit-transform-3d|environment-blending|nav-controls|prefers-color")){
            case 0:{double ow=q->container?q->w:m->width,oh=q->container?q->h:m->height;if(oh<0)return -1;return css_is(&w,"portrait")?oh>=ow:css_is(&w,"landscape")?ow>oh:-1;}
            case 1:case 2:return css_is(&w,"hover")?!m->touch:css_is(&w,"none")?m->touch:-1;
            case 3:case 4:return css_is(&w,"fine")?!m->touch:css_is(&w,"coarse")?m->touch:css_is(&w,"none")?0:-1;
            case 5:return css_is(&w,"dark")?m->dark:css_is(&w,"light")?!m->dark:-1;
            case 6:return css_is(&w,"reduce")?m->reduced_motion:css_is(&w,"no-preference")?!m->reduced_motion:-1;
            case 7:case 8:case 9:return css_is(&w,"no-preference");
            case 10:case 11:return css_is(&w,"none");
            case 12:return css_is(&w,"browser");
            case 13:return css_is(&w,"enabled")?m->scripting:css_is(&w,"none")?!m->scripting:0;
            case 14:return css_is(&w,"fast");
            case 15:case 16:return css_is(&w,"scroll");
            case 17:return css_is(&w,"srgb");
            case 18:case 19:return css_is(&w,"standard");
            case 20:return css_is(&w,"continuous");
            case 22:return w.t==CSS_T_NUM?w.v==1:-1;
            default:return -1;
            }
        }
        char op=comparison(&c);
        if(op&&kind){if(!query_number(q,&c,kind,&a)||!css_end(c))return -1;return compare(v,op,a);}
        if(!op||kind)return -1;
    }
    /* 400px <= width [<= 700px] */
    int kind;c=start;if(!query_number(q,&c,0,&a))return -1;
    char op=comparison(&c);t=css_next_solid(&c);if(!op||t.t!=CSS_T_IDENT||!(kind=feature_value(q,t.s,t.n,&v)))return -1;
    css_cur_t first=start;if(!query_number(q,&first,kind,&a))return -1;
    if(!compare(a,op,v))return 0;
    if(css_end(c))return 1;
    op=comparison(&c);if(!op||!query_number(q,&c,kind,&b)||!css_end(c))return -1;
    return compare(v,op,b);
}
static int style_query(const query_t *q,css_cur_t c){ /* style(--name: value) */
    css_tok_t t=css_next_solid(&c);if(t.t!=CSS_T_IDENT||t.n<3||t.s[0]!='-'||t.s[1]!='-')return -1;
    const css_var_t *v=css_var_find(q->vars,t.s,t.n);if(css_end(c))return v!=NULL;
    if(!css_delim(&c,':'))return -1;
    css_skip_ws(&c);size_t n=(size_t)(c.end-c.p);while(n&&c.p[n-1]<=' ')n--;
    if(!v)return 0;
    size_t m=strlen(v->value);while(m&&v->value[m-1]<=' ')m--;
    return m==n&&!memcmp(v->value,c.p,n);
}
static int in_parens(const query_t *q,css_cur_t *c,unsigned depth){
    css_tok_t t=css_next_solid(c);if(depth>16)return -1;
    if(t.t==CSS_T_FUNC){css_cur_t in=css_block(c,')');return css_is(&t,"style")?style_query(q,in):-1;}
    if(t.t!=CSS_T_DELIM||t.c!='(')return -2;
    css_cur_t in=css_block(c,')'),k=in;css_tok_t f=css_next_solid(&k);
    if((f.t==CSS_T_DELIM&&f.c=='(')||(f.t==CSS_T_IDENT&&css_is(&f,"not"))||(f.t==CSS_T_FUNC&&css_is(&f,"style"))){int v=condition(q,&in,depth+1);return css_end(in)?v:-1;}
    return feature(q,in);
}
static int condition(const query_t *q,css_cur_t *c,unsigned depth){ /* three-valued logic; -2: syntax */
    if(css_take(c,"not")){int v=in_parens(q,c,depth);return v<0?v:!v;}
    int v=in_parens(q,c,depth);if(v==-2)return v;
    for(;;){
        int and=css_take(c,"and"),or=!and&&css_take(c,"or");if(!and&&!or)return v;
        int w=in_parens(q,c,depth);if(w==-2)return w;
        if(and)v=v==0||w==0?0:v<0||w<0?-1:1;else v=v==1||w==1?1:v<0||w<0?-1:0;
    }
}
int css_media_match(const char *s,size_t n,const css_media_t *m){
    css_cur_t all={s,s+n};query_t q={.media=m};if(css_end(all))return 1;
    for(;;){
        css_cur_t c=all;int not=0,ok=1;
        for(;;){css_cur_t k=all;css_tok_t t=css_next_solid(&k);if(t.t==CSS_T_END||(t.t==CSS_T_DELIM&&t.c==','))break;if(t.t==CSS_T_FUNC||(t.t==CSS_T_DELIM&&t.c=='('))css_block(&k,')');all=k;}
        c.end=all.p;
        css_cur_t k=c;css_tok_t t=css_next_solid(&k);
        if(t.t==CSS_T_IDENT){
            if(css_is(&t,"not")||css_is(&t,"only")){css_cur_t z=k;css_tok_t u=css_next_solid(&z);if(u.t==CSS_T_IDENT){not=css_is(&t,"not");t=u;k=z;}else t=(css_tok_t){0};}
            if(t.t==CSS_T_IDENT){ /* a media type */
                ok=css_is(&t,"all")||css_is(&t,m->print?"print":"screen");c=k;
                if(css_take(&c,"and")){int v=condition(&q,&c,0);if(v==-2||!css_end(c))v=not;ok=v<0?not:ok&&v;}
                else if(!css_end(c))ok=not;
                if(not)ok=!ok;
                if(ok)return 1;
                goto next;
            }
        }
        {int v=condition(&q,&c,0);if(v==1&&css_end(c))return 1;}
    next:if(!css_delim(&all,','))return 0;
    }
}
/* ---- their text ---- */
typedef struct { char *s; size_t n,cap; } text_t;
static void put(text_t *o,const char *s,size_t n){if(o->n+n+1>o->cap){size_t k=(o->n+n)*2+64;char *p=realloc(o->s,k);if(!p)return;o->s=p;o->cap=k;}memcpy(o->s+o->n,s,n);o->n+=n;o->s[o->n]=0;}
static void low(text_t *o,const char *s,size_t n){size_t at=o->n;put(o,s,n);for(size_t i=at;i<o->n;i++)if(o->s[i]>='A'&&o->s[i]<='Z')o->s[i]=(char)(o->s[i]+32);}
static void condition_text(text_t *o,const query_t *q,css_cur_t c){
    for(int first=1;;first=0){
        css_skip_ws(&c);css_cur_t at=c;css_tok_t t=css_next(&c);if(t.t==CSS_T_END)return;
        if(!first)put(o," ",1);
        if(t.t==CSS_T_IDENT){low(o,t.s,t.n);continue;}
        if(t.t!=CSS_T_DELIM||t.c!='('){if(t.t==CSS_T_FUNC)css_block(&c,')');put(o,at.p,(size_t)(c.p-at.p));continue;}
        css_cur_t in=css_block(&c,')'),k=in;css_tok_t f=css_next_solid(&k);put(o,"(",1);
        if((f.t==CSS_T_DELIM&&f.c=='(')||(f.t==CSS_T_IDENT&&css_is(&f,"not")))condition_text(o,q,in);
        else if(feature(q,in)<0)put(o,in.p,(size_t)(in.end-in.p));
        else{
            k=in;int ratio=0;for(css_tok_t x=css_next(&k);x.t!=CSS_T_END;x=css_next(&k))if(x.t==CSS_T_IDENT&&x.n>=12&&!strncasecmp(x.s+x.n-12,"aspect-ratio",12))ratio=1;
            for(;;){
                css_skip_ws(&in);css_cur_t from=in;css_tok_t x=css_next(&in);if(x.t==CSS_T_END)break;
                if(x.t==CSS_T_IDENT)low(o,x.s,x.n);
                else if(x.t==CSS_T_DELIM&&x.c==':')put(o,": ",2);
                else if(x.t==CSS_T_DELIM&&(x.c=='<'||x.c=='>'||x.c=='=')){if(o->s[o->n-1]!=' ')put(o," ",1);put(o,&x.c,1);if(x.c!='='&&in.p<in.end&&*in.p=='='){in.p++;put(o,"=",1);}put(o," ",1);}
                else{
                    if(x.t==CSS_T_FUNC)css_block(&in,')');
                    char *v=css_tidy(from.p,(size_t)(in.p-from.p),CSS_TIDY_LOWER,NULL);if(v)put(o,v,strlen(v));free(v);
                    if(ratio){if(css_delim(&in,'/')){css_skip_ws(&in);from=in;css_next(&in);put(o," / ",3);put(o,from.p,(size_t)(in.p-from.p));}else put(o," / 1",4);}
                }
            }
        }
        put(o,")",1);
    }
}
char *css_media_text(const char *s,size_t n,const css_media_t *m){ /* as browsers write it; free() */
    css_cur_t all={s,s+n};query_t q={.media=m};text_t o={0};if(css_end(all))return strdup("");
    do{
        css_cur_t c=all;if(o.n)put(&o,", ",2);
        for(;;){css_cur_t k=all;css_tok_t t=css_next_solid(&k);if(t.t==CSS_T_END||(t.t==CSS_T_DELIM&&t.c==','))break;if(t.t==CSS_T_FUNC||(t.t==CSS_T_DELIM&&t.c=='('))css_block(&k,')');all=k;}
        c.end=all.p;size_t from=o.n;css_cur_t k=c;css_tok_t t=css_next_solid(&k);int ok=0;
        if(t.t==CSS_T_IDENT&&(css_is(&t,"not")||css_is(&t,"only"))){css_cur_t z=k;css_tok_t u=css_next_solid(&z);if(u.t==CSS_T_IDENT){low(&o,t.s,t.n);put(&o," ",1);t=u;k=z;}}
        if(t.t==CSS_T_IDENT&&!css_is(&t,"not")){
            static const char never[]="and|or|not|only|layer";ok=css_keyword(&t,never)<0;low(&o,t.s,t.n);
            if(ok&&!css_end(k)){ok=css_take(&k,"and");css_cur_t z=k;if(ok)ok=condition(&q,&z,0)!=-2&&css_end(z);if(ok){put(&o," and ",5);condition_text(&o,&q,k);}}
        }else{css_cur_t z=c;ok=condition(&q,&z,0)!=-2&&css_end(z);if(ok)condition_text(&o,&q,c);}
        if(!ok){o.n=from;put(&o,"not all",7);}
    }while(css_delim(&all,','));
    return o.s?o.s:strdup("");
}
int css_container_match(const char *s,size_t n,float w,float h,float em,const css_vars_t *vars){
    static const css_media_t none={.width=1024,.height=768,.dppx=1};
    query_t q={.media=&none,.w=w,.h=h,.em=em,.container=1,.vars=vars};css_cur_t c={s,s+n};
    return condition(&q,&c,0)==1&&css_end(c);
}
/* ---- @supports ---- */
static int supports(css_cur_t *,unsigned depth);
static int supports_one(css_cur_t *c,unsigned depth){
    css_tok_t t=css_next_solid(c);if(depth>16)return 0;
    if(t.t==CSS_T_FUNC){
        css_cur_t in=css_block(c,')');
        if(css_is(&t,"selector")){web_arena_t a={0};int ok=css_parse_selector(&a,in.p,(size_t)(in.end-in.p),NULL,0)!=NULL;web_arena_free(&a);return ok;}
        return css_is(&t,"font-format")?css_keyword(&(css_tok_t){.t=CSS_T_IDENT,.s=css_peek(in).s,.n=css_peek(in).n},"woff|woff2|truetype|opentype")>=0:0;
    }
    if(t.t!=CSS_T_DELIM||t.c!='(')return -2;
    css_cur_t in=css_block(c,')'),k=in;t=css_next_solid(&k);
    if(t.t==CSS_T_IDENT&&css_delim(&k,':'))return css_supports(t.s,t.n,k.p,(size_t)(k.end-k.p));
    int v=supports(&in,depth+1);return v<0?0:v;
}
static int supports(css_cur_t *c,unsigned depth){
    if(css_take(c,"not")){int v=supports_one(c,depth);return v<0?v:!v;}
    int v=supports_one(c,depth);
    while(v>=0){int and=css_take(c,"and"),or=!and&&css_take(c,"or");if(!and&&!or)break;int w=supports_one(c,depth);if(w<0)return w;v=and?v&&w:v||w;}
    return v;
}
int css_supports_condition(const char *t,size_t n){css_cur_t c={t,t+n};return supports(&c,0)==1;}
/* ---- rules ---- */
typedef struct {css_sheet_t *s;const char *base;css_decls_t decls;const css_import_t **imports;const css_keyframes_t **frames;const css_font_face_t **fonts;const css_registered_t **registered;unsigned anonymous,depth;int started;} parse_t;
typedef struct {const css_cond_t *cond;unsigned layer;const css_selector_t *parent;} scope_t;
static unsigned layer(parse_t *p,unsigned outer,const char *name,size_t n){ /* and its parents; the index + 1 */
    char full[256];size_t at=0;const char *prefix=outer?p->s->layers[outer-1]:"";unsigned id=outer;
    at=(size_t)snprintf(full,sizeof(full),"%s",prefix);if(at>=sizeof(full)-2)return outer;
    while(n){
        size_t k=0;while(k<n&&name[k]!='.')k++;
        if(at+k+2>=sizeof(full))return id;
        if(at)full[at++]='.';
        memcpy(full+at,name,k);at+=k;full[at]=0;
        size_t i=0;while(i<p->s->layer_count&&strcmp(p->s->layers[i],full))i++;
        if(i==p->s->layer_count){if(WEB_GROW(p->s->layers,p->s->layer_capacity,i+1))return id;p->s->layers[i]=web_arena_strndup(&p->s->arena,full,at);if(!p->s->layers[i])return id;p->s->layer_count++;}
        id=(unsigned)i+1;name+=k;n-=k;if(n){name++;n--;}
    }
    return id;
}
static unsigned anonymous_layer(parse_t *p,unsigned outer){char b[24];int n=snprintf(b,sizeof(b),"\1%u",p->anonymous++);return layer(p,outer,b,(size_t)n);}
static const css_cond_t *cond(parse_t *p,const css_cond_t *up,int kind,css_cur_t text){
    css_cond_t *c=WEB_NEW(&p->s->arena,css_cond_t);if(!c)return up;
    c->up=up;c->kind=(uint8_t)kind;
    if(kind==CSS_COND_CONTAINER){css_cur_t k=text;css_tok_t t=css_next_solid(&k);if(t.t==CSS_T_IDENT&&!css_is(&t,"not")){c->name=css_dup(&p->s->arena,t.s,t.n);text=k;}p->s->containers=1;}
    css_skip_ws(&text);c->text=text.p;c->length=(size_t)(text.end-text.p);c->index=p->s->cond_count++;return c;
}
/* Takes the declarations read since `from` off the stack into the arena. */
static const css_decl_t *keep(parse_t *p,size_t from,unsigned *count,uint8_t *normal,uint8_t *important){
    size_t n=p->decls.count-from;css_decl_t *d=n?WEB_NEW_N(&p->s->arena,css_decl_t,n):NULL;*count=d?(unsigned)n:0;
    for(size_t i=0;d&&i<n;i++){d[i]=p->decls.list[from+i];if(d[i].important){if(important)*important=1;}else if(normal)*normal=1;}
    p->decls.count=from;return d;
}
static void emit(parse_t *p,const css_selector_t *sel,size_t from,scope_t sc){
    unsigned count;uint8_t normal=0,important=0;const css_decl_t *d=keep(p,from,&count,&normal,&important);css_sheet_t *s=p->s;
    if(!count||!sel)return;
    for(const css_complex_t *c=sel->first;c;c=c->next){
        if(WEB_GROW(s->rules,s->rule_capacity,s->rule_count+1))return;
        s->rules[s->rule_count++]=(css_rule_t){.selector=c,.decls=d,.count=count,.normal=normal,.important=important,.cond=sc.cond,.layer=sc.layer};
        s->states|=c->stateful;
    }
}
static void rules(parse_t *,css_cur_t,scope_t);
static void body(parse_t *p,css_cur_t c,const css_selector_t *sel,scope_t sc);
static void frames(parse_t *p,css_tok_t name,css_cur_t c,const css_cond_t *cn){
    css_frame_t list[128];unsigned n=0;web_arena_t *a=&p->s->arena;
    while(!css_end(c)){
        float at[16];unsigned k=0;
        for(;;){
            css_tok_t t=css_next_solid(&c);
            if(t.t==CSS_T_PCT&&k<16)at[k++]=(float)(t.v/100);
            else if(css_is(&t,"from")&&k<16)at[k++]=0;
            else if(css_is(&t,"to")&&k<16)at[k++]=1;
            else if(t.t==CSS_T_END)goto done;
            else if(t.t==CSS_T_DELIM&&t.c=='{')break;
        }
        css_cur_t in=css_block(&c,'}');size_t from=p->decls.count;css_parse_declarations(&p->decls,in.p,(size_t)(in.end-in.p));
        css_frame_t f={0};f.decls=keep(p,from,&f.count,NULL,NULL);
        for(unsigned i=0;i<f.count;i++)if(css_property_name(f.decls[i].prop)==NULL&&f.decls[i].v.t==CSS_V_TEXT&&f.decls[i].v.p){css_cur_t z={f.decls[i].v.p,(const char *)f.decls[i].v.p+f.decls[i].v.len};if(css_read_timing(&z,&f.timing))f.timed=1;}
        for(unsigned i=0;i<k&&n<128;i++){f.at=at[i];unsigned j=n++;while(j&&list[j-1].at>f.at){list[j]=list[j-1];j--;}list[j]=f;}
    }
done:;
    css_keyframes_t *k=WEB_NEW(a,css_keyframes_t);css_frame_t *copy=n?WEB_NEW_N(a,css_frame_t,n):NULL;if(!k||(n&&!copy))return;
    if(n)memcpy(copy,list,n*sizeof(*list));
    k->frames=copy;k->count=n;k->cond=cn;k->name=css_dup(a,name.s,name.n);*p->frames=k;p->frames=&k->next;
}
static void font_face(parse_t *p,css_cur_t c,const css_cond_t *cn){
    web_arena_t *a=&p->s->arena;css_font_face_t *f=WEB_NEW(a,css_font_face_t);css_tok_t name;css_cur_t v;int important;const css_font_source_t **tail;if(!f)return;
    f->weight_min=f->weight_max=400;f->cond=cn;tail=&f->sources;
    while(!css_end(c)){
        if(!css_read_declaration(&c,&name,&v,&important)){css_next_solid(&c);continue;}
        css_tok_t t=css_peek(v);css_skip_ws(&v);t=css_peek(v);
        if(css_is(&name,"font-family")){
            if(t.t==CSS_T_STRING)f->family=css_dup(a,t.s,t.n);
            else{size_t n=(size_t)(v.end-v.p);while(n&&v.p[n-1]<=' ')n--;f->family=css_dup(a,v.p,n);}
        }else if(css_is(&name,"font-weight")){
            int i=0;short w[2]={400,0};
            while(i<2){t=css_next_solid(&v);if(t.t==CSS_T_NUM)w[i++]=(short)t.v;else if(css_is(&t,"bold"))w[i++]=700;else if(css_is(&t,"normal"))w[i++]=400;else break;}
            f->weight_min=w[0];f->weight_max=i>1?w[1]:w[0];
        }else if(css_is(&name,"font-style"))f->italic=css_is(&t,"italic")||css_is(&t,"oblique");
        else if(css_is(&name,"unicode-range"))f->range=web_arena_strndup(a,v.p,(size_t)(v.end-v.p));
        else if(css_is(&name,"src")){
            /* A later src replaces an earlier one. */
            f->sources=NULL;tail=&f->sources;
            do{
                css_font_source_t *s=WEB_NEW(a,css_font_source_t);if(!s)return;
                t=css_next_solid(&v);css_cur_t in={0};
                if(t.t==CSS_T_FUNC)in=css_block(&v,')');
                if(t.t==CSS_T_URL)s->url=css_dup(a,t.s,t.n);
                else if(css_is(&t,"url")){css_tok_t u=css_next_solid(&in);s->url=css_dup(a,u.s,u.n);}
                else if(css_is(&t,"local")){css_tok_t u=css_next_solid(&in);if(u.t==CSS_T_STRING)s->local=css_dup(a,u.s,u.n);else s->local=css_dup(a,u.s,(size_t)(in.end-u.s));}
                if(s->url&&p->base&&strncasecmp(s->url,"data:",5)){char *full=web_url_resolve(p->base,s->url);s->url=full?web_arena_strndup(a,full,strlen(full)):NULL;free(full);}
                for(;;){css_cur_t k=v;t=css_next_solid(&k);if(t.t!=CSS_T_FUNC)break;in=css_block(&k,')');v=k;if(css_is(&t,"format")){css_tok_t u=css_next_solid(&in);s->format=css_dup(a,u.s,u.n);}}
                if(s->url||s->local){*tail=s;tail=&s->next;}
            }while(css_delim(&v,','));
        }
    }
    if(f->family&&f->sources){*p->fonts=f;p->fonts=&f->next;}
}
static void property_rule(parse_t *p,css_tok_t name,css_cur_t c){
    web_arena_t *a=&p->s->arena;css_registered_t *r=WEB_NEW(a,css_registered_t);css_tok_t n;css_cur_t v;int important;if(!r||name.n<3)return;
    r->name=css_dup(a,name.s,name.n);r->length=(uint32_t)strlen(r->name);r->hash=web_hash(r->name,r->length);r->inherits=1;
    while(!css_end(c)){
        if(!css_read_declaration(&c,&n,&v,&important)){css_next_solid(&c);continue;}
        if(css_is(&n,"inherits"))r->inherits=!css_take(&v,"false");
        else if(css_is(&n,"initial-value")){css_var_t *x=WEB_NEW(a,css_var_t);if(!x)return;css_skip_ws(&v);x->name=r->name;x->hash=r->hash;x->length=r->length;x->value=web_arena_strndup(a,v.p,(size_t)(v.end-v.p));r->initial=x;}
    }
    *p->registered=r;p->registered=&r->next;
}
static void import(parse_t *p,css_cur_t c,scope_t sc){
    web_arena_t *a=&p->s->arena;css_tok_t t=css_next_solid(&c);css_cur_t in={0};const char *url=NULL;
    if(t.t==CSS_T_FUNC)in=css_block(&c,')');
    if(t.t==CSS_T_STRING||t.t==CSS_T_URL)url=css_dup(a,t.s,t.n);
    else if(css_is(&t,"url")){css_tok_t u=css_next_solid(&in);url=css_dup(a,u.s,u.n);}
    if(!url||p->depth)return;
    css_import_t *i=WEB_NEW(a,css_import_t);if(!i)return;
    char *full=web_url_resolve(p->base,url);if(!full)return;
    i->url=web_arena_strndup(a,full,strlen(full));free(full);
    for(;;){
        css_cur_t k=c;t=css_next_solid(&k);
        if(t.t==CSS_T_IDENT&&css_is(&t,"layer")){unsigned l=anonymous_layer(p,sc.layer);i->layer=l?p->s->layers[l-1]:NULL;c=k;continue;}
        if(t.t==CSS_T_FUNC&&css_is(&t,"layer")){in=css_block(&k,')');css_tok_t n=css_next_solid(&in);const char *s=n.s;size_t m=(size_t)(in.end-n.s);while(m&&s[m-1]<=' ')m--;unsigned l=layer(p,sc.layer,s,m);i->layer=l?p->s->layers[l-1]:NULL;c=k;continue;}
        if(t.t==CSS_T_FUNC&&css_is(&t,"supports")){in=css_block(&k,')');css_cur_t z=in;css_tok_t n=css_next_solid(&z);int ok=n.t==CSS_T_IDENT&&css_delim(&z,':')?css_supports(n.s,n.n,z.p,(size_t)(z.end-z.p)):supports(&in,0)==1;if(!ok)return;c=k;continue;}
        break;
    }
    i->cond=css_end(c)?sc.cond:cond(p,sc.cond,CSS_COND_MEDIA,c);
    *p->imports=i;p->imports=&i->next;
}
/* An at-rule whose name was read. `sel` is set inside of a style rule. */
static void at_rule(parse_t *p,css_tok_t at,css_cur_t *c,const css_selector_t *sel,scope_t sc){
    css_cur_t prelude={c->p,c->p},block={0};int has_block=0;
    for(;;){
        const char *here=c->p;css_tok_t t=css_next(c);
        if(t.t==CSS_T_END){prelude.end=c->end;break;}
        if(t.t==CSS_T_FUNC)css_block(c,')');
        else if(t.t==CSS_T_DELIM){
            if(t.c==';'){prelude.end=here;break;}
            if(t.c=='{'){prelude.end=here;block=css_block(c,'}');has_block=1;break;}
            if(t.c=='('||t.c=='[')css_block(c,t.c=='('?')':']');
        }
    }
    css_cur_t k=prelude;css_tok_t name=css_next_solid(&k);p->depth++;
    if(p->depth>24)goto out;
#define INSIDE(scope) do{scope_t in=scope;if(sel)body(p,block,sel,in);else rules(p,block,in);}while(0)
    if(css_is(&at,"import")){p->depth--;import(p,prelude,sc);p->depth++;}
    else if(css_is(&at,"layer")&&!has_block){
        css_cur_t n=prelude;do{css_skip_ws(&n);const char *s=n.p;css_tok_t t;do{css_cur_t z=n;t=css_next(&z);if(t.t==CSS_T_IDENT||(t.t==CSS_T_DELIM&&t.c=='.'))n=z;else break;}while(1);if(n.p>s)layer(p,sc.layer,s,(size_t)(n.p-s));}while(css_delim(&n,','));
    }else if(!has_block)goto out;
    else if(css_is(&at,"media")){scope_t x=sc;x.cond=cond(p,sc.cond,CSS_COND_MEDIA,prelude);INSIDE(x);}
    else if(css_is(&at,"container")){scope_t x=sc;x.cond=cond(p,sc.cond,CSS_COND_CONTAINER,prelude);INSIDE(x);}
    else if(css_is(&at,"supports")){if(supports(&prelude,0)==1)INSIDE(sc);}
    else if(css_is(&at,"layer")){
        scope_t x=sc;css_skip_ws(&prelude);size_t n=(size_t)(prelude.end-prelude.p);while(n&&prelude.p[n-1]<=' ')n--;
        x.layer=n?layer(p,sc.layer,prelude.p,n):anonymous_layer(p,sc.layer);INSIDE(x);
    }else if(css_is(&at,"keyframes")||css_is(&at,"-webkit-keyframes")||css_is(&at,"-moz-keyframes"))frames(p,name,block,sc.cond);
    else if(css_is(&at,"font-face"))font_face(p,block,sc.cond);
    else if(css_is(&at,"property"))property_rule(p,name,block);
    else if(css_is(&at,"scope")){
        /* @scope (root): the rules inside are below root. */
        css_tok_t t=css_next_solid(&prelude);scope_t x=sc;
        if(t.t==CSS_T_DELIM&&t.c=='('){css_cur_t in=css_block(&prelude,')');x.parent=css_parse_selector(&p->s->arena,in.p,(size_t)(in.end-in.p),sc.parent,0);if(!x.parent)goto out;}
        rules(p,block,x);
    }else if(css_is(&at,"starting-style")||css_is(&at,"page")||css_is(&at,"namespace")||css_is(&at,"view-transition")||css_is(&at,"font-feature-values")||css_is(&at,"counter-style"))goto out;
#undef INSIDE
out:p->depth--;
}
/* Declarations and nested rules of one style rule. */
static void body(parse_t *p,css_cur_t c,const css_selector_t *sel,scope_t sc){
    size_t from=p->decls.count;css_tok_t name;css_cur_t value;int important;
    while(!css_end(c)){
        css_cur_t k=c;css_tok_t t=css_next_solid(&k);
        if(t.t==CSS_T_DELIM&&t.c==';'){c=k;continue;}
        if(t.t==CSS_T_AT){if(p->decls.count>from)emit(p,sel,from,sc);c=k;at_rule(p,t,&c,sel,sc);continue;}
        if(css_read_declaration(&c,&name,&value,&important)){css_parse_declaration(&p->decls,name.s,name.n,value.p,(size_t)(value.end-value.p),important);continue;}
        /* A nested rule, or junk up to the semicolon. */
        const char *start=c.p,*end=NULL;
        for(;;){
            const char *here=c.p;t=css_next(&c);if(t.t==CSS_T_END)break;
            if(t.t==CSS_T_FUNC)css_block(&c,')');
            else if(t.t==CSS_T_DELIM){if(t.c==';')break;if(t.c=='{'){end=here;break;}if(t.c=='('||t.c=='[')css_block(&c,t.c=='('?')':']');}
        }
        if(!end)continue;
        css_cur_t in=css_block(&c,'}');if(p->depth>24)continue;
        if(p->decls.count>from)emit(p,sel,from,sc);
        css_selector_t *nested=css_parse_selector(&p->s->arena,start,(size_t)(end-start),sel,0);
        if(nested){p->depth++;body(p,in,nested,sc);p->depth--;}
    }
    if(p->decls.count>from)emit(p,sel,from,sc);
}
static void rules(parse_t *p,css_cur_t c,scope_t sc){
    while(!css_end(c)&&!p->s->arena.failed){
        css_cur_t k=c;css_tok_t t=css_next_solid(&k);
        if(t.t==CSS_T_AT){c=k;at_rule(p,t,&c,NULL,sc);continue;}
        if(t.t==CSS_T_DELIM&&(t.c==';'||t.c=='}')){c=k;continue;}
        css_skip_ws(&c);const char *start=c.p,*end=NULL;
        for(;;){
            const char *here=c.p;t=css_next(&c);if(t.t==CSS_T_END)return;
            if(t.t==CSS_T_FUNC)css_block(&c,')');
            else if(t.t==CSS_T_DELIM){if(t.c=='{'){end=here;break;}if(t.c=='('||t.c=='[')css_block(&c,t.c=='('?')':']');}
        }
        if(end-start>4&&!memcmp(start,"<!--",4))start+=4;
        css_cur_t in=css_block(&c,'}');css_selector_t *sel=css_parse_selector(&p->s->arena,start,(size_t)(end-start),sc.parent,0);
        if(sel)body(p,in,sel,sc);
    }
}
css_sheet_t *css_sheet_parse(const char *text,size_t n,const char *base,int quirks){
    static unsigned serial;
    css_sheet_t *s=calloc(1,sizeof(*s));if(!s)return NULL;
    s->serial=__atomic_add_fetch(&serial,1,__ATOMIC_RELAXED);
    if(n>=3&&!memcmp(text,"\xef\xbb\xbf",3)){text+=3;n-=3;}
    const char *copy=web_arena_strndup(&s->arena,text,n);if(!copy){free(s);return NULL;}
    parse_t p={.s=s,.base=base?web_arena_strndup(&s->arena,base,strlen(base)):NULL};
    p.decls.arena=&s->arena;p.decls.base=p.base;p.decls.quirks=quirks;p.imports=&s->imports;p.frames=&s->keyframes;p.fonts=&s->fonts;p.registered=&s->registered;
    rules(&p,(css_cur_t){copy,copy+n},(scope_t){0});
    free(p.decls.list);return s;
}
void css_sheet_free(css_sheet_t *s){if(!s)return;web_arena_free(&s->arena);free(s->rules);free(s->layers);free(s);}
/* ---- presentational attributes ---- */
static void hint(css_decls_t *d,const char *name,const char *value,size_t n){css_parse_declaration(d,name,strlen(name),value,n,0);}
static void hint_size(css_decls_t *d,const lxb_dom_node_t *n,const char *attr,const char *name){
    size_t k=0;const char *v=css_attr(n,attr,&k);char b[32];if(!v)return;
    while(k&&*v<=' '){v++;k--;}
    size_t i=0;while(i<k&&((v[i]>='0'&&v[i]<='9')||v[i]=='.'))i++;
    if(!i||i>12)return;
    snprintf(b,sizeof(b),"%.*s%s",(int)i,v,i<k&&v[i]=='%'?"%":"px");hint(d,name,b,strlen(b));
}
static void hint_color(css_decls_t *d,const lxb_dom_node_t *n,const char *attr,const char *name){
    size_t k=0;const char *v=css_attr(n,attr,&k);char b[16];if(!v||!k)return;
    if(*v!='#'&&(k==6||k==3)&&strspn(v,"0123456789abcdefABCDEF")>=k){snprintf(b,sizeof(b),"#%.*s",(int)k,v);hint(d,name,b,k+1);}
    else hint(d,name,v,k);
}
static void svg_hints(css_decls_t *d,const lxb_dom_node_t *n){ /* presentation attributes; lengths may have no unit there */
    static const struct {const char *name;int length;} list[]={{"fill",0},{"stroke",0},{"stroke-width",1},{"fill-opacity",0},{"stroke-opacity",0},{"opacity",0},{"fill-rule",0},{"clip-rule",0},{"stroke-linecap",0},{"stroke-linejoin",0},{"stroke-miterlimit",0},{"stroke-dasharray",0},{"stroke-dashoffset",1},
        {"stop-color",0},{"stop-opacity",0},{"color",0},{"display",0},{"visibility",0},{"font-size",1},{"font-family",0},{"font-weight",0},{"font-style",0},{"letter-spacing",1},{"word-spacing",1},{"text-anchor",0},{"dominant-baseline",0},{"text-decoration",0},{"marker-start",0},{"marker-mid",0},{"marker-end",0},{"vector-effect",0},{"overflow",0},{"pointer-events",0}};
    for(const lxb_dom_attr_t *a=lxb_dom_interface_element((lxb_dom_node_t *)(uintptr_t)n)->first_attr;a;a=a->next){
        size_t m,k;const char *name=(const char *)lxb_dom_attr_qualified_name((lxb_dom_attr_t *)(uintptr_t)a,&m),*v=(const char *)lxb_dom_attr_value((lxb_dom_attr_t *)(uintptr_t)a,&k);if(!name||!v||!k||m<4)continue;
        for(size_t i=0;i<sizeof(list)/sizeof(*list);i++){
            if(!css_word(name,m,list[i].name))continue;
            char t[64];if(list[i].length&&k<40){int plain=1;for(size_t q=0;q<k;q++)if(!strchr("0123456789.+-eE ",v[q]))plain=0;if(plain){memcpy(t,v,k);memcpy(t+k,"px",3);v=t;k+=2;}}
            hint(d,list[i].name,v,k);break;
        }
    }
}
static int text_rtl(const lxb_dom_node_t *n,const lxb_dom_node_t *top){ /* of the first letter; -1: there is none */
    if(n->type==LXB_DOM_NODE_TYPE_TEXT){
        size_t k=0;const lxb_dom_character_data_t *t=lxb_dom_interface_character_data((lxb_dom_node_t *)(uintptr_t)n);const unsigned char *s=t->data.data;k=t->data.length;
        for(size_t i=0;i<k;){
            unsigned c=s[i];int m=c<0x80?1:c<0xe0?2:c<0xf0?3:4;if(i+(size_t)m>k)break;
            if(m>1){c&=0xffu>>(m+1);for(int j=1;j<m;j++)c=c<<6|(s[i+(size_t)j]&63);}
            i+=(size_t)m;
            if((c>=0x5be&&c<0x660)||(c>=0x66d&&c<0x6f0)||(c>=0x6fa&&c<0x900)||(c>=0xfb1d&&c<0xfe00)||(c>=0xfe70&&c<0xfeff)||(c>=0x10800&&c<0x11000)||(c>=0x1e800&&c<0x1f000))return 1;
            if((c|32)-'a'<26||c==0xaa||c==0xb5||c==0xba||(c>=0xc0&&c<0x2b9&&c!=0xd7&&c!=0xf7)||(c>=0x370&&c<0x590)||(c>=0x900&&c<0x2000)||(c>=0x3041&&c<0xfb1d)||c>=0x10000)return 0;
        }
        return -1;
    }
    if(n->type==LXB_DOM_NODE_TYPE_ELEMENT&&n!=top&&(n->local_name==LXB_TAG_BDI||n->local_name==LXB_TAG_SCRIPT||n->local_name==LXB_TAG_STYLE||n->local_name==LXB_TAG_TEXTAREA||css_attr(n,"dir",NULL)))return -1;
    for(const lxb_dom_node_t *k=n->first_child;k;k=k->next){int r=text_rtl(k,top);if(r>=0)return r;}
    return -1;
}
int css_node_rtl(const lxb_dom_node_t *n){
    size_t k=0;const char *v=css_attr(n,"dir",&k);if(v&&css_word(v,k,"rtl"))return 1;
    if(v&&css_word(v,k,"ltr"))return 0;
    if(v?!css_word(v,k,"auto"):n->local_name!=LXB_TAG_BDI)return -1;
    return text_rtl(n,n)==1;
}
void css_hints(css_decls_t *d,const lxb_dom_node_t *n){
    size_t k=0;const char *v;uintptr_t tag=n->local_name;
    if(n->ns==LXB_NS_SVG)svg_hints(d,n);
    int rtl=css_node_rtl(n);if(rtl>=0)hint(d,"direction",rtl?"rtl":"ltr",3);
    if(css_attr(n,"hidden",NULL)&&!((v=css_attr(n,"hidden",&k))&&css_word(v,k,"until-found")))hint(d,"display","none",4);
    switch(tag){
    case LXB_TAG_IMG:case LXB_TAG_VIDEO:case LXB_TAG_IFRAME:case LXB_TAG_CANVAS:case LXB_TAG_EMBED:case LXB_TAG_OBJECT:case LXB_TAG_INPUT:case LXB_TAG_SVG:{
        if(tag==LXB_TAG_INPUT){v=css_attr(n,"type",&k);if(!v||!css_word(v,k,"image"))return;}
        if(tag==LXB_TAG_SVG){if((v=css_attr(n,"width",&k)))hint(d,"width",v,k);if((v=css_attr(n,"height",&k)))hint(d,"height",v,k);}
        else if(tag!=LXB_TAG_CANVAS){hint_size(d,n,"width","width");hint_size(d,n,"height","height");}
        if(tag!=LXB_TAG_SVG){
            /* The shape is known before the picture is there. */
            size_t kw=0,kh=0;const char *w=css_attr(n,"width",&kw),*h=css_attr(n,"height",&kh);
            double a=w?strtod(w,NULL):0,b=h?strtod(h,NULL):0;
            if(a>0&&b>0&&!memchr(w,'%',kw)&&!memchr(h,'%',kh)&&(tag==LXB_TAG_IMG||tag==LXB_TAG_VIDEO||tag==LXB_TAG_INPUT)){char t[64];snprintf(t,sizeof(t),"auto %.4f/%.4f",a,b);hint(d,"aspect-ratio",t,strlen(t));}
            hint_size(d,n,"hspace","margin-left");hint_size(d,n,"hspace","margin-right");hint_size(d,n,"vspace","margin-top");hint_size(d,n,"vspace","margin-bottom");
            if(tag==LXB_TAG_IMG&&css_attr(n,"border",NULL)){hint_size(d,n,"border","border-width");hint(d,"border-style","solid",5);}
            if(tag==LXB_TAG_IFRAME&&(v=css_attr(n,"frameborder",&k))&&*v=='0')hint(d,"border","0",1);
            if((v=css_attr(n,"align",&k))){if(css_word(v,k,"left")||css_word(v,k,"right"))hint(d,"float",v,k);else if(css_word(v,k,"middle")||css_word(v,k,"absmiddle")||css_word(v,k,"center"))hint(d,"vertical-align","middle",6);else if(css_word(v,k,"top"))hint(d,"vertical-align","top",3);}
        }
        break;
    }
    case LXB_TAG_TABLE:
        hint_size(d,n,"width","width");hint_size(d,n,"height","height");hint_color(d,n,"bgcolor","background-color");hint_size(d,n,"cellspacing","border-spacing");hint_color(d,n,"bordercolor","border-color");
        if((v=css_attr(n,"border",&k))&&strcmp(v,"0")){hint(d,"border-style","outset",6);if(*v>='0'&&*v<='9')hint_size(d,n,"border","border-width");else hint(d,"border-width","1px",3);}
        if((v=css_attr(n,"align",&k))){if(css_word(v,k,"center")){hint(d,"margin-left","auto",4);hint(d,"margin-right","auto",4);}else if(css_word(v,k,"left")||css_word(v,k,"right"))hint(d,"float",v,k);}
        if((v=css_attr(n,"rules",&k))&&!css_word(v,k,"none"))hint(d,"border-collapse","collapse",8);
        break;
    case LXB_TAG_TD:case LXB_TAG_TH:case LXB_TAG_TR:case LXB_TAG_TBODY:case LXB_TAG_THEAD:case LXB_TAG_TFOOT:case LXB_TAG_COL:case LXB_TAG_COLGROUP:{
        hint_color(d,n,"bgcolor","background-color");hint_size(d,n,"height","height");
        if(tag==LXB_TAG_TD||tag==LXB_TAG_TH||tag==LXB_TAG_COL||tag==LXB_TAG_COLGROUP)hint_size(d,n,"width","width");
        if((v=css_attr(n,"valign",&k)))hint(d,"vertical-align",v,k);
        if((v=css_attr(n,"align",&k)))hint(d,"text-align",css_word(v,k,"center")||css_word(v,k,"middle")?"-webkit-center":css_word(v,k,"right")?"-webkit-right":css_word(v,k,"justify")?"justify":"-webkit-left",css_word(v,k,"center")||css_word(v,k,"middle")?14:css_word(v,k,"right")?13:css_word(v,k,"justify")?7:12);
        if(css_attr(n,"nowrap",NULL))hint(d,"white-space","nowrap",6);
        if(tag!=LXB_TAG_TD&&tag!=LXB_TAG_TH)break;
        /* cellpadding and border of the table are for its cells. */
        const lxb_dom_node_t *t=n->parent;while(t&&t->local_name!=LXB_TAG_TABLE)t=t->parent;
        if(!t)break;
        hint_size(d,t,"cellpadding","padding");
        if((v=css_attr(t,"border",&k))&&strcmp(v,"0")){hint(d,"border-width","1px",3);hint(d,"border-style","inset",5);}
        break;
    }
    case LXB_TAG_BODY:
        hint_color(d,n,"bgcolor","background-color");hint_color(d,n,"text","color");
        hint_size(d,n,"marginwidth","margin-left");hint_size(d,n,"marginwidth","margin-right");hint_size(d,n,"marginheight","margin-top");hint_size(d,n,"marginheight","margin-bottom");
        hint_size(d,n,"leftmargin","margin-left");hint_size(d,n,"topmargin","margin-top");break;
    case LXB_TAG_FONT:
        hint_color(d,n,"color","color");
        if((v=css_attr(n,"face",&k)))hint(d,"font-family",v,k);
        if((v=css_attr(n,"size",&k))&&k){
            static const char *const sizes[]={"x-small","small","medium","large","x-large","xx-large","xxx-large"};int s=atoi(v+(*v=='+'||*v=='-'));if(*v=='+')s+=3;else if(*v=='-')s=3-s;
            s=s<1?1:s>7?7:s;hint(d,"font-size",sizes[s-1],strlen(sizes[s-1]));
        }
        break;
    case LXB_TAG_HR:
        hint_size(d,n,"width","width");hint_size(d,n,"size","height");hint_color(d,n,"color","border-color");
        if((v=css_attr(n,"align",&k))){if(css_word(v,k,"left"))hint(d,"margin-left","0",1);else if(css_word(v,k,"right"))hint(d,"margin-right","0",1);}
        if(css_attr(n,"noshade",NULL))hint(d,"border-style","solid",5);
        break;
    case LXB_TAG_P:case LXB_TAG_DIV:case LXB_TAG_H1:case LXB_TAG_H2:case LXB_TAG_H3:case LXB_TAG_H4:case LXB_TAG_H5:case LXB_TAG_H6:
        if((v=css_attr(n,"align",&k)))hint(d,"text-align",css_word(v,k,"center")?"-webkit-center":css_word(v,k,"right")?"-webkit-right":v,css_word(v,k,"center")?14:css_word(v,k,"right")?13:k);
        break;
    case LXB_TAG_CAPTION:if((v=css_attr(n,"align",&k))&&css_word(v,k,"bottom"))hint(d,"caption-side","bottom",6);break;
    case LXB_TAG_BR:if((v=css_attr(n,"clear",&k)))hint(d,"clear",css_word(v,k,"all")?"both":v,css_word(v,k,"all")?4:k);break;
    case LXB_TAG_OL:case LXB_TAG_UL:case LXB_TAG_LI:
        if((v=css_attr(n,"type",&k))&&k){const char *t=k==1?(*v=='a'?"lower-alpha":*v=='A'?"upper-alpha":*v=='i'?"lower-roman":*v=='I'?"upper-roman":"decimal"):NULL;if(t)hint(d,"list-style-type",t,strlen(t));else hint(d,"list-style-type",v,k);}
        break;
    case LXB_TAG_TEXTAREA:
        if((v=css_attr(n,"wrap",&k))&&css_word(v,k,"off"))hint(d,"white-space","pre",3);
        break;
    default:break;
    }
}
