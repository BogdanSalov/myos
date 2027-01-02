/* Controls of forms: their live values, editing by keys and mouse, rules
 * they have to keep, sending a form. Interface: page.h. */
#include "page.h"
#include <ctype.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

/* ---- values ---- */
int web_field_kind(const web_node_t *n){
    if(!n||n->type!=LXB_DOM_NODE_TYPE_ELEMENT||n->ns!=LXB_NS_HTML)return 0;
    switch(n->local_name){
    case LXB_TAG_INPUT:{
        size_t k;const char *t=css_attr(n,"type",&k);if(!t)return CONTROL_TEXT;
        static const struct {const char *name;int kind;} types[]={{"checkbox",CONTROL_CHECKBOX},{"radio",CONTROL_RADIO},{"range",CONTROL_RANGE},{"color",CONTROL_COLOR},{"file",CONTROL_FILE},{"submit",CONTROL_BUTTON},{"button",CONTROL_BUTTON},{"reset",CONTROL_BUTTON},{"image",CONTROL_NONE},{"hidden",CONTROL_NONE}};
        if(web_date_kind(n))return CONTROL_DATE;
        for(size_t i=0;i<sizeof(types)/sizeof(*types);i++)if(css_word(t,k,types[i].name))return types[i].kind;
        return CONTROL_TEXT;
    }
    case LXB_TAG_TEXTAREA:return CONTROL_TEXTAREA;
    case LXB_TAG_BUTTON:return CONTROL_BUTTON;
    case LXB_TAG_SELECT:{size_t k;const char *v=css_attr(n,"size",&k);return web_has(n,"multiple")||(v&&atoi(v)>1)?CONTROL_LIST:CONTROL_SELECT;}
    case LXB_TAG_PROGRESS:return CONTROL_PROGRESS;
    case LXB_TAG_METER:return CONTROL_METER;
    default:return CONTROL_NONE;
    }
}
web_field_t *web_field(web_node_t *n){web_extra_t *e=web_extra(n);if(!e)return NULL;if(!e->field)e->field=calloc(1,sizeof(*e->field));return e->field;}
static web_field_t *known(const web_node_t *n){web_extra_t *e=web_extra_of(n);return e?e->field:NULL;}
int web_field_editable(const web_node_t *n){int k=web_field_kind(n);return (k==CONTROL_TEXT||k==CONTROL_TEXTAREA)&&!web_field_disabled(n);}
int web_field_disabled(const web_node_t *n){
    if(web_has(n,"disabled"))return 1;
    if(web_is(n,LXB_TAG_OPTION))return web_is(n->parent,LXB_TAG_OPTGROUP)&&web_has(n->parent,"disabled");
    for(const web_node_t *k=n->parent,*last=n;k;last=k,k=k->parent)if(web_is(k,LXB_TAG_FIELDSET)&&web_has(k,"disabled")&&!web_is(last,LXB_TAG_LEGEND))return 1;
    return 0;
}
web_node_t *web_option_next(const web_node_t *s,const web_node_t *o){
    for(web_node_t *n=web_next(o?o:s,s);n;n=web_next(n,s))if(web_is(n,LXB_TAG_OPTION))return n;
    return NULL;
}
int web_option_on(const web_node_t *o){const web_field_t *f=known(o);return f&&f->checked_set?f->checked:web_has(o,"selected");}
web_node_t *web_select_option(const web_node_t *s){
    web_node_t *found=NULL,*first=NULL;for(web_node_t *o=NULL;(o=web_option_next(s,o));){if(web_option_on(o))found=o;if(!first&&!web_field_disabled(o))first=o;}
    return found?found:web_field_kind(s)==CONTROL_SELECT?first:NULL;
}
static char *squeeze(char *s){if(!s)return NULL;char *o=s;int space=1;for(const char *c=s;*c;c++){if((unsigned char)*c<=' '){if(!space)*o++=' ';space=1;}else{*o++=*c;space=0;}}if(o>s&&o[-1]==' ')o--;*o=0;return s;}
static char *option_value(const web_node_t *o){char *v=web_attr(o,"value");return v?v:squeeze(web_text(o,NULL));}
static double number_of(const char *s,double other){if(!s||!*s)return other;char *e;double v=strtod(s,&e);return e==s||*e||!isfinite(v)?other:v;}
static double number_attr(const web_node_t *n,const char *name,double other){char *v=web_attr(n,name);double d=number_of(v,other);free(v);return d;}
static char *print(double v){char b[64];snprintf(b,sizeof(b),"%.15g",v);return strdup(b);}
static char *clean(const web_node_t *n,char *v){ /* what the type allows */
    if(!v||!web_is(n,LXB_TAG_INPUT))return v;
    char *o=v;for(const char *c=v;*c;c++)if(*c!='\n'&&*c!='\r')*o++=*c;
    *o=0;int kind=web_field_kind(n);
    if(kind==CONTROL_RANGE){double lo=number_attr(n,"min",0),hi=number_attr(n,"max",100),step=number_attr(n,"step",1),x=number_of(v,NAN);if(hi<lo)hi=lo;if(isnan(x))x=lo+(hi-lo)/2;if(x<lo)x=lo;if(x>hi)x=hi;if(step>0&&!web_attr_is(n,"step","any")){x=lo+round((x-lo)/step)*step;if(x>hi+1e-9)x-=step;}free(v);return print(x);}
    if(kind==CONTROL_COLOR){css_color_t c;int ok=css_parse_color(v,strlen(v),NULL,&c);free(v);if(asprintf(&v,"#%06x",ok?c&0xffffff:0)<0)v=NULL;return v;}
    if(kind==CONTROL_DATE){int d=web_date_kind(n);double t=web_date_read(d,v);if(isnan(t))*v=0;if(d!=WEB_DATE_LOCAL)return v;char *k=web_date_write(d,t);free(v);return k;}
    if(web_attr_is(n,"type","number")&&isnan(number_of(v,NAN)))*v=0;
    else if(web_attr_is(n,"type","email")||web_attr_is(n,"type","url")){size_t i=strspn(v," ");memmove(v,v+i,strlen(v+i)+1);i=strlen(v);while(i&&v[i-1]==' ')v[--i]=0;}
    return v;
}
char *web_field_value(web_node_t *n){
    web_field_t *f=known(n);char *v;
    switch(n->local_name){
    case LXB_TAG_SELECT:{web_node_t *o=web_select_option(n);v=o?option_value(o):NULL;break;}
    case LXB_TAG_OPTION:v=option_value(n);break;
    case LXB_TAG_TEXTAREA:v=f&&f->value?strdup(f->value):web_text(n,NULL);break;
    case LXB_TAG_INPUT:{
        int k=web_field_kind(n);if(k==CONTROL_FILE){v=NULL;if(f&&f->files){const char *a=f->files,*s=a;for(const char *c=a;*c&&*c!='\n';c++)if(*c=='/')s=c+1;if(asprintf(&v,"C:\\fakepath\\%.*s",(int)strcspn(s,"\n"),s)<0)v=NULL;}break;}
        if(f&&f->value)v=strdup(f->value);
        else if((v=web_attr(n,"value")))v=clean(n,v);
        else if(k==CONTROL_CHECKBOX||k==CONTROL_RADIO)v=strdup("on");
        else if(k==CONTROL_RANGE||k==CONTROL_COLOR)v=clean(n,calloc(1,1));
        break;
    }
    default:v=web_attr(n,"value");
    }
    return v?v:calloc(1,1);
}
static void touched(web_page_t *p){web_page_dirty(p,WEB_DIRTY_PAINT|WEB_DIRTY_CONTROLS);}
static void edits_free(web_edit_t **e){while(*e){web_edit_t *n=(*e)->next;free((*e)->text);free(*e);*e=n;}}
void web_field_set(web_page_t *p,web_node_t *n,const char *value){
    web_field_t *f=web_field(n);if(!f)return;
    if(web_is(n,LXB_TAG_SELECT)){web_node_t *hit=NULL;for(web_node_t *o=NULL;!hit&&(o=web_option_next(n,o));){char *v=option_value(o);if(v&&!strcmp(v,value))hit=o;free(v);}for(web_node_t *o=NULL;(o=web_option_next(n,o));){web_field_t *k=web_field(o);if(k){k->checked_set=1;k->checked=o==hit;}}f->select_set=1;web_page_dirty(p,WEB_DIRTY_BOXES|WEB_DIRTY_CONTROLS);return;}
    int kind=web_field_kind(n);if(kind==CONTROL_FILE){if(!*value){free(f->files);f->files=NULL;touched(p);}return;}
    if(web_is(n,LXB_TAG_INPUT)&&(kind==CONTROL_CHECKBOX||kind==CONTROL_RADIO||kind==CONTROL_BUTTON||kind==CONTROL_NONE)){web_attr_set(p,n,"value",value,strlen(value));return;}
    char *v=clean(n,strdup(value));if(!v)return;
    if(f->value&&!strcmp(f->value,v)){free(v);return;}
    if(f->parts){free(f->parts);f->parts=NULL;}
    if(kind==CONTROL_DATE)web_page_dirty(p,WEB_DIRTY_BOXES|WEB_DIRTY_CONTROLS);
    free(f->value);f->value=v;f->anchor=f->caret=(uint32_t)strlen(v);f->scroll_x=f->scroll_y=0;edits_free(&f->undo);edits_free(&f->redo);f->typing=0;touched(p);
}
int web_field_checked(const web_node_t *n){const web_field_t *f=known(n);return f&&f->checked_set?f->checked:web_has(n,"checked");}
void web_field_check(web_page_t *p,web_node_t *n,int on){
    web_field_t *f=web_field(n);if(!f)return;
    f->checked_set=1;f->checked=(uint8_t)(on!=0);touched(p);if(!on||web_field_kind(n)!=CONTROL_RADIO)return;
    char *name=web_attr(n,"name");web_node_t *root=n,*form=web_form_of(p,n);while(root->parent)root=root->parent;
    if(name&&*name)for(web_node_t *r=root;r;r=web_next(r,root))if(r!=n&&web_field_kind(r)==CONTROL_RADIO&&web_field_checked(r)&&web_form_of(p,r)==form){char *m=web_attr(r,"name");if(m&&!strcmp(m,name)){web_field_t *k=web_field(r);if(k){k->checked_set=1;k->checked=0;}}free(m);}
    free(name);
}
/* ---- for layout, style and painting ---- */
char *web_field_shown(void *page,const web_node_t *n){
    if(web_date_kind(n))return web_date_shown(page,(web_node_t *)(uintptr_t)n);
    if(!web_is(n,LXB_TAG_SELECT))return NULL;
    web_node_t *o=web_select_option(n);if(!o)return calloc(1,1);
    char *l=web_attr(o,"label");if(l&&*l)return l;
    free(l);return squeeze(web_text(o,NULL));
}
int web_field_state(void *page,const web_node_t *n,int what){
    web_page_t *p=page;web_node_t *m=(web_node_t *)(uintptr_t)n;
    if(what==CSS_CONTROL_CHECKED){if(web_is(n,LXB_TAG_OPTION)){web_node_t *s=m->parent;while(s&&!web_is(s,LXB_TAG_SELECT))s=s->parent;return s&&web_field_kind(s)==CONTROL_SELECT?web_select_option(s)==m:web_option_on(n);}int k=web_field_kind(n);return k==CONTROL_CHECKBOX||k==CONTROL_RADIO?web_field_checked(n):0;}
    if(what==CSS_CONTROL_EMPTY){if(!known(n)||!known(n)->value)return -1;return !*known(n)->value;}
    if(what==CSS_CONTROL_INDETERMINATE)return known(n)&&known(n)->mixed;
    if(what==CSS_CONTROL_FULLSCREEN){const web_extra_t *e=web_extra_of(n);return e&&e->full;}
    if(what==CSS_CONTROL_POPOVER||what==CSS_CONTROL_MODAL){const web_extra_t *e=web_extra_of(n);return e&&e->top==(what==CSS_CONTROL_MODAL?WEB_TOP_MODAL:WEB_TOP_POPOVER);}
    if(what==CSS_CONTROL_VALID){char b[200];return web_field_problem(p,m,b,sizeof(b))==NULL;}
    return -1;
}
static uint32_t shown_at(const char *v,uint32_t at){uint32_t n=0;for(uint32_t i=0;i<at&&v[i];i++)if(((unsigned char)v[i]&0xc0)!=0x80)n++;return n*3;}
static uint32_t value_at(const char *v,uint32_t at){uint32_t n=at/3,i=0;while(n&&v[i]){i++;while(((unsigned char)v[i]&0xc0)==0x80)i++;n--;}return i;}
void web_field_control(void *page,const web_node_t *n,int kind,web_control_t *c){
    web_page_t *p=page;web_node_t *m=(web_node_t *)(uintptr_t)n;web_field_t *f=known(n);c->disabled=(uint8_t)web_field_disabled(n);
    if(kind==CONTROL_LIST){c->checked=(uint8_t)web_field_state(page,n,CSS_CONTROL_CHECKED);return;}
    if(kind==CONTROL_CHECKBOX||kind==CONTROL_RADIO){c->checked=(uint8_t)web_field_checked(n);c->mixed=f?f->mixed:0;return;}
    if(kind==CONTROL_DATE){if(p->focus==n&&f){c->focused=1;c->selected=p->window_focus;c->from=f->part;}return;}
    if(kind==CONTROL_TEXT||kind==CONTROL_TEXTAREA){
        free(c->text);c->text=web_field_value(m);if(p->focus!=n||!f)return;
        uint32_t k=(uint32_t)(c->text?strlen(c->text):0);if(f->anchor>k)f->anchor=k;if(f->caret>k)f->caret=k;
        c->from=f->anchor;c->to=f->caret;if(c->hide_text&&c->text){c->from=shown_at(c->text,c->from);c->to=shown_at(c->text,c->to);}
        c->scroll_x=f->scroll_x;c->scroll_y=f->scroll_y;c->focused=1;c->selected=p->window_focus;c->caret=p->window_focus&&!web_has(n,"readonly")&&((uint64_t)(web_clock()-p->blink)/500)%2==0;
        if(p->window_focus)p->next_picture=p->blink+(floor((web_clock()-p->blink)/500)+1)*500;
        return;
    }
    if(kind==CONTROL_RANGE){char *v=web_field_value(m);double lo=number_attr(n,"min",0),hi=number_attr(n,"max",100);c->value=hi>lo?(float)((number_of(v,lo)-lo)/(hi-lo)):0;free(v);}
    else if(kind==CONTROL_COLOR){char *v=web_field_value(m);css_color_t q;if(v&&css_parse_color(v,strlen(v),NULL,&q))c->color=q;free(v);}
    else if(kind==CONTROL_FILE&&f&&f->files){const char *s=f->files,*e=strchr(s,'\n');free(c->text);c->text=NULL;if(e&&e[1]){int k=1;for(const char *q=s;*q;q++)k+=*q=='\n'&&q[1];if(asprintf(&c->text,"%d files",k)<0)c->text=NULL;}else{const char *b=s;for(const char *q=s;*q&&*q!='\n';q++)if(*q=='/')b=q+1;c->text=strndup(b,strcspn(b,"\n"));}}
}
/* ---- editing ---- */
typedef struct { web_field_text_t l; web_control_t c; const web_box_t *b; char *value; int hidden; } lay_t;
static int lay(web_page_t *p,web_node_t *n,lay_t *o){
    memset(o,0,sizeof(*o));web_page_update(p);o->b=p->tree?web_tree_box(p->tree,n):NULL;if(!o->b)return 0;
    o->value=web_field_value(n);o->hidden=web_attr_is(n,"type","password");o->c.text=o->value;o->c.hide_text=(uint8_t)o->hidden;web_field_layout(p->fonts,o->b,&o->c,&o->l);return 1;
}
static void unlay(lay_t *o){web_field_text_free(&o->l);free(o->value);}
void web_field_reveal(web_page_t *p,web_node_t *n){ /* the caret stays in sight */
    web_field_t *f=web_field(n);lay_t o;if(!f||!lay(p,n,&o))return;
    float x,y,w=o.b->w-box_hpad(o.b),h=o.b->h-box_vpad(o.b);web_field_place(p->fonts,&o.l,o.hidden?shown_at(o.value,f->caret):f->caret,&x,&y,NULL);
    if(x-f->scroll_x<0)f->scroll_x=x;
    if(x-f->scroll_x>w-1)f->scroll_x=x-w+1;
    if(o.l.width<=w-1)f->scroll_x=0;
    if(o.b->control==CONTROL_TEXTAREA){float lh=o.l.height,full=lh*(float)o.l.count;f->scroll_x=0;if(y-f->scroll_y<0)f->scroll_y=y;if(y+lh-f->scroll_y>h)f->scroll_y=y+lh-h;if(f->scroll_y>full-h)f->scroll_y=max_f(full-h,0);}
    unlay(&o);p->blink=web_clock();web_page_dirty(p,WEB_DIRTY_PAINT);
}
int web_field_scroll(web_page_t *p,web_node_t *n,float dy){
    web_field_t *f=web_field(n);lay_t o;if(!f||!lay(p,n,&o))return 0;
    float h=o.b->h-box_vpad(o.b),most=max_f(o.l.height*(float)o.l.count-h,0),to=max_f(0,min_f(f->scroll_y+dy,most));unlay(&o);if(to==f->scroll_y)return 0;
    f->scroll_y=to;web_page_dirty(p,WEB_DIRTY_PAINT);return 1;
}
static int word(unsigned char c){return c>=0x80||c=='_'||isalnum(c);}
static uint32_t left(const char *v,uint32_t i,int whole){
    if(!i)return 0;
    if(whole){while(i&&!word((unsigned char)v[i-1]))i--;while(i&&word((unsigned char)v[i-1]))i--;return i;}
    i--;while(i&&((unsigned char)v[i]&0xc0)==0x80)i--;
    return i;
}
static uint32_t right(const char *v,uint32_t i,int whole){
    if(!v[i])return i;
    if(whole){while(v[i]&&word((unsigned char)v[i]))i++;while(v[i]&&!word((unsigned char)v[i]))i++;return i;}
    i++;while(((unsigned char)v[i]&0xc0)==0x80)i++;
    return i;
}
void web_field_mouse(web_page_t *p,web_node_t *n,const web_box_t *b,float x,float y,int extend,int clicks){
    web_field_t *f=web_field(n);if(!f)return;
    if(web_field_kind(n)==CONTROL_RANGE){
        float knob=min_f(16,b->h),v=(x-knob/2)/max_f(b->w-knob,1);if(b->style->direction)v=1-v;
        double lo=number_attr(n,"min",0),hi=number_attr(n,"max",100);char *now=web_field_value(n),*to=print(lo+(hi-lo)*(v<0?0:v>1?1:v));if(to){web_field_set(p,n,to);free(to);}
        to=web_field_value(n);if(now&&to&&strcmp(now,to))web_event(p,n,"input",WEB_EVENT_BUBBLES);
        free(now);free(to);return;
    }
    lay_t o;if(!lay(p,n,&o))return;
    uint32_t at=web_field_at(p->fonts,&o.l,x-content_x(o.b)+f->scroll_x,y-content_y(o.b)+f->scroll_y);if(o.hidden)at=value_at(o.value,at);
    if(!extend&&clicks==2&&!o.hidden){uint32_t a=at,z=at;while(a&&word((unsigned char)o.value[a-1]))a--;while(o.value[z]&&word((unsigned char)o.value[z]))z++;f->anchor=a;f->caret=z;}
    else if(!extend&&clicks>=2){f->anchor=0;f->caret=(uint32_t)strlen(o.value);}
    else{f->caret=at;if(!extend)f->anchor=at;}
    f->typing=0;unlay(&o);web_field_reveal(p,n);web_event(p,n,"select",WEB_EVENT_BUBBLES);
}
static void remember(web_edit_t **list,const char *v,uint32_t from,uint32_t to){web_edit_t *e=calloc(1,sizeof(*e));if(!e)return;e->text=strdup(v);e->from=from;e->to=to;e->next=*list;*list=e;int k=0;for(web_edit_t *q=e;q;q=q->next)if(++k>100&&q->next){edits_free(&q->next);break;}}
void web_field_edit(web_page_t *p,web_node_t *n,uint32_t from,uint32_t to,const char *text,const char *type){
    web_field_t *f=web_field(n);if(!f)return;
    if(web_event_input(p,n,"beforeinput",type,text)||!web_connected(p,n))return;
    char *v=web_field_value(n);if(!v)return;
    size_t k=strlen(v),t=strlen(text);if(from>to){uint32_t q=from;from=to;to=q;}if(to>k)to=(uint32_t)k;if(from>to)from=to;
    char *add=strdup(text);if(!add){free(v);return;}
    if(web_is(n,LXB_TAG_INPUT)){char *o=add;int num=web_attr_is(n,"type","number");for(const char *c=add;*c;c++)if(*c!='\n'&&*c!='\r'&&(!num||isdigit((unsigned char)*c)||strchr("+-.eE",*c)))*o++=*c;*o=0;}
    else{char *o=add;for(const char *c=add;*c;c++)if(*c!='\r')*o++=*c;*o=0;}
    t=strlen(add);double most=number_attr(n,"maxlength",-1);
    if(most>=0){size_t have=0;for(size_t i=0;i<k;i++)if((i<from||i>=to)&&((unsigned char)v[i]&0xc0)!=0x80)have++;size_t i=0;while(add[i]&&(double)have<most){i=right(add,(uint32_t)i,0);have++;}add[i]=0;t=i;}
    char *o=malloc(k-(to-from)+t+1);if(!o){free(v);free(add);return;}
    memcpy(o,v,from);memcpy(o+from,add,t);memcpy(o+from+t,v+to,k-to+1);
    if(strcmp(o,v)){
        int letter=!strcmp(type,"insertText")&&from==to&&t<=4&&*add!=' ';if(!f->typing||!letter)remember(&f->undo,v,f->anchor,f->caret);
        f->typing=(uint8_t)letter;edits_free(&f->redo);free(f->value);f->value=o;o=NULL;f->anchor=f->caret=from+(uint32_t)t;f->changed=1;touched(p);web_event_input(p,n,"input",type,add);
        if(web_connected(p,n))web_field_reveal(p,n);
    }
    free(o);free(v);free(add);
}
void web_field_undo(web_page_t *p,web_node_t *n,int redo){
    web_field_t *f=web_field(n);web_edit_t **from=redo?&f->redo:&f->undo,**to=redo?&f->undo:&f->redo,*e=*from;if(!e)return;
    *from=e->next;char *v=web_field_value(n);remember(to,v,f->anchor,f->caret);free(v);free(f->value);f->value=e->text;f->anchor=e->from;f->caret=e->to;free(e);f->typing=0;f->changed=1;
    touched(p);web_event_input(p,n,"input",redo?"historyRedo":"historyUndo",NULL);web_field_reveal(p,n);
}
void web_field_command(web_page_t *p,web_node_t *n,int what,const char *text){ /* of document.execCommand() */
    web_field_t *f=web_field(n);char *v=f?web_field_value(n):NULL;if(!v)return;
    uint32_t a=f->anchor<f->caret?f->anchor:f->caret,z=f->anchor<f->caret?f->caret:f->anchor,k=(uint32_t)strlen(v);if(z>k)z=k;if(a>z)a=z;
    if(what==0){f->anchor=0;f->caret=k;touched(p);}
    else if(what==1)web_field_edit(p,n,a,z,text,"insertText");
    else if(what==2||what==3){if(a==z){if(what==2)a=left(v,a,0);else z=right(v,z,0);}if(a<z)web_field_edit(p,n,a,z,"",what==2?"deleteContentBackward":"deleteContentForward");}
    else web_field_undo(p,n,what==5);
    free(v);
}
static void step_number(web_page_t *p,web_node_t *n,int dir){
    char *v=web_field_value(n);double s=number_attr(n,"step",1),x=number_of(v,0),lo=number_attr(n,"min",web_field_kind(n)==CONTROL_RANGE?0:-INFINITY),hi=number_attr(n,"max",web_field_kind(n)==CONTROL_RANGE?100:INFINITY);if(s<=0)s=1;
    double base=isfinite(lo)?lo:0;x=base+round((x-base)/s)*s+dir*s;if(x<lo)x=lo;if(x>hi)x=hi;char *o=print(x);
    if(o&&v&&strcmp(o,v)){web_field_set(p,n,o);web_event(p,n,"input",WEB_EVENT_BUBBLES);web_event(p,n,"change",WEB_EVENT_BUBBLES);}free(o);free(v);
}
static void choose_by(web_page_t *p,web_node_t *s,int d){
    web_node_t *now=web_select_option(s),*best=NULL,*prev=NULL;int seen=!now;
    for(web_node_t *o=NULL;(o=web_option_next(s,o));){if(web_field_disabled(o))continue;if(o==now){seen=1;if(d<0){best=prev;break;}continue;}if(seen&&d>0){best=o;break;}prev=o;}
    if(best)web_select_choose(p,s,best,0);
}
static void radio_by(web_page_t *p,web_node_t *n,int d){
    char *name=web_attr(n,"name");web_node_t *root=web_page_root(p),*form=web_form_of(p,n),*prev=NULL,*first=NULL,*last=NULL,*next=NULL;int seen=0;
    for(web_node_t *r=root;name&&r;r=web_next(r,root)){if(web_field_kind(r)!=CONTROL_RADIO||web_field_disabled(r)||web_form_of(p,r)!=form)continue;char *m=web_attr(r,"name");if(m&&!strcmp(m,name)){if(!first)first=r;if(r==n){seen=1;prev=last;}else if(seen&&!next)next=r;last=r;}free(m);}
    web_node_t *to=d>0?(next?next:first):(prev?prev:last);free(name);if(to&&to!=n){web_page_focus(p,to,1);web_click(p,to,1);}
}
static void pasted(void *ctx,int ok,const char *text){web_page_t *p=ctx;if(web_page_alive(p)&&ok&&text)web_input_text(p,text);}
int web_field_key(web_page_t *p,web_node_t *n,const web_input_event_t *e){
    int kind=web_field_kind(n),ctrl=(e->mods&(WEB_MOD_CTRL|WEB_MOD_META))!=0,shift=(e->mods&WEB_MOD_SHIFT)!=0;const char *k=e->key;
    int up=!strcmp(k,"ArrowUp"),down=!strcmp(k,"ArrowDown"),l=!strcmp(k,"ArrowLeft"),r=!strcmp(k,"ArrowRight"),enter=!strcmp(k,"Enter");if(web_field_disabled(n))return 0;
    if(kind==CONTROL_SELECT||kind==CONTROL_LIST){
        if(up||down||l||r){choose_by(p,n,up||l?-1:1);return 1;}
        if(kind==CONTROL_SELECT&&(enter||!strcmp(k," "))){web_control_activate(p,n);return 1;}
        if(e->text[0]&&!ctrl){web_node_t *now=web_select_option(n),*hit=NULL;int seen=0;for(web_node_t *o=NULL;(o=web_option_next(n,o));){char *t=squeeze(web_text(o,NULL));if(o==now)seen=1;else if(t&&!strncasecmp(t,e->text,strlen(e->text))&&(!hit||seen)){hit=o;if(seen)seen=2;}free(t);if(seen==2)break;}if(hit)web_select_choose(p,n,hit,0);return 1;}
        return 0;
    }
    if(kind==CONTROL_DATE)return web_date_key(p,n,e);
    if(kind==CONTROL_RADIO&&(up||down||l||r)){radio_by(p,n,up||l?-1:1);return 1;}
    if(kind==CONTROL_RANGE&&(up||down||l||r)){step_number(p,n,up||r?1:-1);return 1;}
    if(kind==CONTROL_CHECKBOX||kind==CONTROL_RADIO||kind==CONTROL_BUTTON){if(enter&&kind!=CONTROL_BUTTON){web_node_t *f=web_form_of(p,n);if(f)web_form_submit(p,f,NULL,1);return 1;}return !strcmp(k," ");}
    if(!web_field_editable(n))return 0;
    web_field_t *f=web_field(n);if(!f)return 0;
    int area=kind==CONTROL_TEXTAREA,lock=web_has(n,"readonly"),move=0;char *v=web_field_value(n);if(!v)return 0;
    uint32_t size=(uint32_t)strlen(v),at=f->caret>size?size:f->caret,a=f->anchor<at?f->anchor:at,z=f->anchor<at?at:f->anchor,to=at;int used=1;
    if(ctrl&&!strcmp(e->code,"KeyC"))web_input_do(p,WEB_DO_COPY);
    else if(ctrl&&!strcmp(e->code,"KeyX"))web_input_do(p,lock?WEB_DO_COPY:WEB_DO_CUT);
    else if(ctrl&&!strcmp(e->code,"KeyV")){web_request_t q={.kind=WEB_ASK_PASTE};web_view_ask(p->view,&q,pasted,p);}
    else if(ctrl&&!strcmp(e->code,"KeyA"))web_input_do(p,WEB_DO_SELECT_ALL);
    else if(ctrl&&!strcmp(e->code,"KeyZ"))web_field_undo(p,n,shift);
    else if(ctrl&&!strcmp(e->code,"KeyY"))web_field_undo(p,n,1);
    else if(l){to=!shift&&a<z?a:left(v,at,ctrl);move=1;}
    else if(r){to=!shift&&a<z?z:right(v,at,ctrl);move=1;}
    else if(!strcmp(k,"Backspace")){if(!lock)web_field_edit(p,n,a<z?a:left(v,at,ctrl),z,"","deleteContentBackward");}
    else if(!strcmp(k,"Delete")){if(!lock)web_field_edit(p,n,a,a<z?z:right(v,at,ctrl),"","deleteContentForward");}
    else if(enter){
        if(area){if(!lock)web_field_edit(p,n,a,z,"\n","insertLineBreak");}
        else{if(f->changed){char *now=web_field_value(n);int differs=!f->at_focus||strcmp(f->at_focus,now);free(f->at_focus);f->at_focus=now;f->changed=0;if(differs)web_event(p,n,"change",WEB_EVENT_BUBBLES);}if(web_attr_is(n,"type","search"))web_event(p,n,"search",WEB_EVENT_BUBBLES);web_node_t *form=web_form_of(p,n);if(form)web_form_submit(p,form,NULL,2);}
    }
    else if(!strcmp(k,"Home")||!strcmp(k,"End")||(area&&(up||down||!strcmp(k,"PageUp")||!strcmp(k,"PageDown")))){
        lay_t o;if(lay(p,n,&o)){
            float x,y;unsigned line;web_field_place(p->fonts,&o.l,at,&x,&y,&line);move=1;
            if(!area||ctrl)to=*k=='H'?0:*k=='E'?size:at;
            else if(*k=='H')to=o.l.lines[line].start;
            else if(*k=='E')to=web_field_in_line(p->fonts,&o.l,line,1e9f);
            else{int by=up?-1:down?1:(int)((o.b->h-box_vpad(o.b))/o.l.height)*(k[4]=='U'?-1:1),q=(int)line+by;to=q<0?0:q>=(int)o.l.count?size:web_field_in_line(p->fonts,&o.l,(unsigned)q,x);}
            unlay(&o);
        }
    }
    else if((up||down)&&web_attr_is(n,"type","number")){if(!lock)step_number(p,n,up?1:-1);}
    else if(e->text[0]&&!ctrl&&(unsigned char)e->text[0]>=' '){if(!lock)web_field_edit(p,n,a,z,e->text,"insertText");}
    else used=0;
    if(move){f->caret=to;if(!shift)f->anchor=to;f->typing=0;web_field_reveal(p,n);}
    free(v);return used;
}
/* ---- what a click does ---- */
typedef struct { web_page_t *p; web_node_t *n; } about_t;
static about_t *about(web_page_t *p,web_node_t *n){about_t *a=malloc(sizeof(*a));if(a)*a=(about_t){p,n};return a;}
static int still(about_t *a){return web_page_alive(a->p)&&a->p->document&&web_connected(a->p,a->n);}
void web_select_choose(web_page_t *p,web_node_t *s,web_node_t *o,int add){
    int many=web_has(s,"multiple"),change=0;
    for(web_node_t *k=NULL;(k=web_option_next(s,k));){web_field_t *f=web_field(k);if(!f)continue;int was=web_option_on(k)||(!many&&web_select_option(s)==k),now=k==o?(many&&add?!was:1):many&&add?was:0;if(was!=now)change=1;f->checked_set=1;f->checked=(uint8_t)now;}
    web_page_dirty(p,WEB_DIRTY_BOXES|WEB_DIRTY_CONTROLS);if(change){web_event(p,s,"input",WEB_EVENT_BUBBLES);web_event(p,s,"change",WEB_EVENT_BUBBLES);}
}
static void selected(void *ctx,int ok,const char *text){
    about_t *a=ctx;if(still(a)&&ok&&text){int line=atoi(text);web_node_t *s=a->n;for(web_node_t *k=web_next(s,s);k;k=web_next(k,s))if((web_is(k,LXB_TAG_OPTION)||web_is(k,LXB_TAG_OPTGROUP))&&line--==0){if(web_is(k,LXB_TAG_OPTION)&&!web_field_disabled(k))web_select_choose(a->p,s,k,0);break;}}
    free(a);
}
void web_field_window(web_page_t *p,const web_node_t *n,web_request_t *r){
    web_rect_t q={0};web_page_update(p);web_page_rect(p,n,&q);for(web_page_t *k=p;k->up&&k->frame_node;k=k->up){web_rect_t f;if(web_page_rect(k->up,k->frame_node,&f)){q.x+=f.x;q.y+=f.y;}}
    r->x=(int)(q.x*p->scale);r->y=(int)(q.y*p->scale);r->w=(int)(q.w*p->scale);r->h=(int)(q.h*p->scale);
}
static void files_chosen(void *ctx,int ok,const char *text){
    about_t *a=ctx;if(still(a)&&ok&&text&&*text){web_field_t *f=web_field(a->n);if(f){free(f->files);f->files=strdup(text);web_page_dirty(a->p,WEB_DIRTY_PAINT);web_event(a->p,a->n,"input",WEB_EVENT_BUBBLES);web_event(a->p,a->n,"change",WEB_EVENT_BUBBLES);}}
    free(a);
}
static void color_chosen(void *ctx,int ok,const char *text){about_t *a=ctx;if(still(a)&&ok&&text){web_field_set(a->p,a->n,text);web_event(a->p,a->n,"input",WEB_EVENT_BUBBLES);web_event(a->p,a->n,"change",WEB_EVENT_BUBBLES);}free(a);}
void web_control_activate(web_page_t *p,web_node_t *n){
    int kind=web_field_kind(n);if(web_field_disabled(n))return;
    web_request_t r={0};web_node_t *form;
    switch(kind){
    case CONTROL_SELECT:{
        char *s=NULL;size_t k=0;FILE *f=open_memstream(&s,&k);if(!f)return;
        web_node_t *now=web_select_option(n);
        for(web_node_t *o=web_next(n,n);o;o=web_next(o,n)){
            int group=web_is(o,LXB_TAG_OPTGROUP);if(!group&&!web_is(o,LXB_TAG_OPTION))continue;
            char *t=web_attr(o,"label");if(!t||!*t){free(t);t=group?strdup(""):squeeze(web_text(o,NULL));}fprintf(f,"%c%s%s\n",group?'-':web_field_disabled(o)?'!':o==now?'*':' ',!group&&web_is(o->parent,LXB_TAG_OPTGROUP)?"  ":"",t?t:"");free(t);
        }
        fclose(f);r.kind=WEB_ASK_SELECT;r.text=s;web_field_window(p,n,&r);web_view_ask(p->view,&r,selected,about(p,n));free(s);return;
    }
    case CONTROL_FILE:r.kind=WEB_ASK_FILES;r.value=web_attr(n,"accept");r.flag=web_has(n,"multiple");web_view_ask(p->view,&r,files_chosen,about(p,n));free(r.value);return;
    case CONTROL_COLOR:r.kind=WEB_ASK_PROMPT;r.text=(char *)(uintptr_t)"Color, such as #3366cc";r.value=web_field_value(n);web_view_ask(p->view,&r,color_chosen,about(p,n));free(r.value);return;
    case CONTROL_BUTTON:
        if(web_attr_is(n,"type","button"))return;
        form=web_form_of(p,n);if(!form)return;
        if(web_attr_is(n,"type","reset")){web_form_reset(p,form);return;}
        web_form_submit(p,form,n,1);return;
    default:if(web_attr_is(n,"type","image")&&(form=web_form_of(p,n)))web_form_submit(p,form,n,1);
    }
}
/* ---- rules ---- */
const char *web_field_problem(web_page_t *p,web_node_t *n,char *out,size_t size){
    int kind=web_field_kind(n);web_field_t *f=known(n);*out=0;if(!kind||kind==CONTROL_PROGRESS||kind==CONTROL_METER||web_field_disabled(n))return NULL;
    if(f&&f->custom_error&&*f->custom_error){snprintf(out,size,"%s",f->custom_error);return "customError";}
    if(kind==CONTROL_BUTTON||web_has(n,"readonly"))return NULL;
    char *v=web_field_value(n);const char *bad=NULL;if(!v)return NULL;
    if(f&&f->parts&&!*v)for(const char *c=web_date_shown(p,n),*q=c;q&&!bad;q++){if(!*q){free((char *)(uintptr_t)c);break;}if(isdigit((unsigned char)*q)){snprintf(out,size,"Enter the whole date or time.");bad="badInput";free((char *)(uintptr_t)c);}}
    if(!bad&&web_has(n,"required")){
        int missing=kind==CONTROL_CHECKBOX?!web_field_checked(n):!*v;
        if(kind==CONTROL_RADIO){char *name=web_attr(n,"name");web_node_t *root=web_page_root(p),*form=web_form_of(p,n);missing=!web_field_checked(n);for(web_node_t *r=root;name&&missing&&r;r=web_next(r,root))if(web_field_kind(r)==CONTROL_RADIO&&web_field_checked(r)&&web_form_of(p,r)==form){char *m=web_attr(r,"name");if(m&&!strcmp(m,name))missing=0;free(m);}free(name);}
        if(missing){snprintf(out,size,kind==CONTROL_CHECKBOX?"Check this box to go on.":kind==CONTROL_RADIO||kind==CONTROL_SELECT?"Choose one of these.":"Fill in this field.");bad="valueMissing";}
    }
    if(!bad&&*v){
        size_t chars=0;for(const char *c=v;*c;c++)if(((unsigned char)*c&0xc0)!=0x80)chars++;
        double least=number_attr(n,"minlength",-1);if(least>=0&&(double)chars<least&&f&&f->value){snprintf(out,size,"Use at least %.0f characters.",least);bad="tooShort";}
        else if(web_attr_is(n,"type","email")){const char *at=strchr(v,'@');if(!at||at==v||!at[1]||strchr(at+1,'@')||strchr(v,' ')||at[1]=='.'){snprintf(out,size,"Enter an email address.");bad="typeMismatch";}}
        else if(web_attr_is(n,"type","url")){char *u=web_url_resolve(NULL,v);if(!u){snprintf(out,size,"Enter a web address.");bad="typeMismatch";}free(u);}
        else if(web_attr_is(n,"type","number")||web_date_kind(n)){
            int d=web_date_kind(n);char *a=web_attr(n,"min"),*z=web_attr(n,"max");double x=d?web_date_read(d,v):number_of(v,NAN),lo=d?web_date_read(d,a):number_of(a,NAN),hi=d?web_date_read(d,z):number_of(z,NAN);
            double unit=d?web_date_unit(d):1,s=number_attr(n,"step",d>=WEB_DATE_TIME?60:1)*unit;if(s<=0)s=d>=WEB_DATE_TIME?60*unit:unit;
            if(d==WEB_DATE_TIME&&lo>hi){if(x>hi&&x<lo){snprintf(out,size,"The time must be %s or later, or %s or earlier.",a,z);bad="rangeUnderflow";}} /* over midnight */
            else if(x<lo){snprintf(out,size,"The value must be %s or %s.",a,d?"later":"more");bad="rangeUnderflow";}else if(x>hi){snprintf(out,size,"The value must be %s or %s.",z,d?"earlier":"less");bad="rangeOverflow";}
            if(!bad&&!web_attr_is(n,"step","any")){double b=lo,q;if(isnan(b)){char *first=web_attr(n,"value");b=d?web_date_read(d,first):number_of(first,NAN);free(first);}if(isnan(b))b=d==WEB_DATE_WEEK?-259200000:0;q=(x-b)/s;if(fabs(q-round(q))>1e-6){snprintf(out,size,"Enter a valid value.");bad="stepMismatch";}}
            free(a);free(z);
        }
        char *pattern=!bad&&kind==CONTROL_TEXT?web_attr(n,"pattern"):NULL;
        if(pattern&&p->script&&!web_script_matches(p->script,pattern,v)){char *t=web_attr(n,"title");snprintf(out,size,"Match the requested format.%s%.100s",t?" ":"",t?t:"");free(t);bad="patternMismatch";}
        free(pattern);
    }
    free(v);return bad;
}
/* ---- forms ---- */
web_node_t *web_form_of(web_page_t *p,const web_node_t *n){
    size_t k;const char *id=css_attr(n,"form",&k);if(id&&!web_is(n,LXB_TAG_FORM)){web_node_t *f=web_by_id(p,id,k);return web_is(f,LXB_TAG_FORM)?f:NULL;}
    for(n=n->parent;n;n=n->parent)if(web_is(n,LXB_TAG_FORM))return (web_node_t *)(uintptr_t)n;
    return NULL;
}
typedef struct { web_entry_t *v; size_t n,cap; } list_t;
static void entry(list_t *l,const char *name,char *value,const char *file){if(!value||WEB_GROW(l->v,l->cap,l->n+1)){free(value);return;}l->v[l->n++]=(web_entry_t){strdup(name),value,file?strdup(file):NULL,NULL,NULL,0};}
web_entry_t *web_form_data(web_page_t *p,web_node_t *form,web_node_t *button,size_t *count){
    list_t l={0};web_node_t *root=form;while(root->parent)root=root->parent;
    for(web_node_t *n=root;n;n=web_next(n,root)){
        int kind=web_field_kind(n),hidden=web_is(n,LXB_TAG_INPUT)&&web_attr_is(n,"type","hidden"),picture=web_is(n,LXB_TAG_INPUT)&&web_attr_is(n,"type","image");
        if((!kind&&!hidden&&!picture)||kind==CONTROL_PROGRESS||kind==CONTROL_METER||web_form_of(p,n)!=form||web_field_disabled(n))continue;
        if((kind==CONTROL_BUTTON||picture)&&n!=button)continue;
        char *name=web_attr(n,"name");if(picture){char b[200];snprintf(b,sizeof(b),"%.180s%sx",name?name:"",name&&*name?".":"");entry(&l,b,strdup("0"),NULL);b[strlen(b)-1]='y';entry(&l,b,strdup("0"),NULL);free(name);continue;}
        if(!name||!*name){free(name);continue;}
        if(kind==CONTROL_SELECT||kind==CONTROL_LIST){for(web_node_t *o=NULL;(o=web_option_next(n,o));)if((kind==CONTROL_SELECT?web_select_option(n)==o:web_option_on(o))&&!web_field_disabled(o))entry(&l,name,option_value(o),NULL);}
        else if(kind==CONTROL_CHECKBOX||kind==CONTROL_RADIO){if(web_field_checked(n))entry(&l,name,web_field_value(n),NULL);}
        else if(kind==CONTROL_FILE){web_field_t *f=known(n);const char *s=f?f->files:NULL;if(!s||!*s)entry(&l,name,calloc(1,1),"");else while(*s){size_t k=strcspn(s,"\n");char *path=strndup(s,k);if(path){const char *b=strrchr(path,'/');entry(&l,name,strdup(path),b?b+1:path);free(path);}s+=k;if(*s)s++;}}
        else entry(&l,name,web_field_value(n),NULL);
        free(name);
    }
    *count=l.n;return l.v?l.v:calloc(1,sizeof(*l.v));
}
void web_entries_free(web_entry_t *e,size_t n){for(size_t i=0;e&&i<n;i++){free(e[i].name);free(e[i].value);free(e[i].file);free(e[i].type);}free(e);}
static void escaped(FILE *f,const char *s,int plain){for(;*s;s++){unsigned char c=(unsigned char)*s;if(plain){if(c=='"')fputs("%22",f);else if(c=='\n')fputs("%0A",f);else if(c=='\r')fputs("%0D",f);else fputc(c,f);}else if(isalnum(c)||strchr("*-._",c))fputc(c,f);else if(c==' ')fputc('+',f);else if(c=='\n')fputs("%0D%0A",f);else if(c!='\r')fprintf(f,"%%%02X",c);}}
char *web_form_encode(const web_entry_t *e,size_t n,const char *enctype,char **type,size_t *size){
    char *o=NULL;size_t k=0;FILE *f=open_memstream(&o,&k);if(!f)return NULL;
    if(enctype&&!strcasecmp(enctype,"multipart/form-data")){
        char mark[64];snprintf(mark,sizeof(mark),"----MyOSFormBoundary%08x%08x",(unsigned)web_hash((const char *)&e,sizeof(e)),(unsigned)(uint32_t)web_now());
        for(size_t i=0;i<n;i++){
            fprintf(f,"--%s\r\nContent-Disposition: form-data; name=\"",mark);escaped(f,e[i].name,1);fputc('"',f);
            if(e[i].file){
                fputs("; filename=\"",f);escaped(f,e[i].file,1);fprintf(f,"\"\r\nContent-Type: %s\r\n\r\n",e[i].type&&*e[i].type?e[i].type:"application/octet-stream");
                if(e[i].data)fwrite(e[i].data,1,e[i].size,f);
                else if(*e[i].value){FILE *in=fopen(e[i].value,"rb");if(in){char b[8192];size_t m;while((m=fread(b,1,sizeof(b),in)))fwrite(b,1,m,f);fclose(in);}}
            }else{fputs("\r\n\r\n",f);for(const char *c=e[i].value;*c;c++){if(*c=='\n'&&(c==e[i].value||c[-1]!='\r'))fputc('\r',f);fputc(*c,f);}}
            fputs("\r\n",f);
        }
        fprintf(f,"--%s--\r\n",mark);if(type&&asprintf(type,"multipart/form-data; boundary=%s",mark)<0)*type=NULL;
    }else if(enctype&&!strcasecmp(enctype,"text/plain")){for(size_t i=0;i<n;i++)fprintf(f,"%s=%s\r\n",e[i].name,e[i].file?e[i].file:e[i].value);if(type)*type=strdup("text/plain");}
    else{for(size_t i=0;i<n;i++){if(i)fputc('&',f);escaped(f,e[i].name,0);fputc('=',f);escaped(f,e[i].file?e[i].file:e[i].value,0);}if(type)*type=strdup("application/x-www-form-urlencoded");}
    fclose(f);*size=k;return o;
}
static char *option(const web_node_t *b,const web_node_t *f,const char *own,const char *name){char *v=b?web_attr(b,own):NULL;return v?v:web_attr(f,name);}
void web_form_submit(web_page_t *p,web_node_t *form,web_node_t *button,int checked){
    if(checked==2){ /* Enter in a field: the first button that submits is pressed; without one there may be only one field */
        int fields=0;web_node_t *root=web_page_root(p),*first=NULL;
        for(web_node_t *n=root;n&&!first;n=web_next(n,root)){int k=web_field_kind(n);if(!k&&!web_attr_is(n,"type","image"))continue;if(web_form_of(p,n)!=form)continue;if((k==CONTROL_BUTTON&&!web_attr_is(n,"type","button")&&!web_attr_is(n,"type","reset"))||(web_is(n,LXB_TAG_INPUT)&&web_attr_is(n,"type","image")))first=n;if(k==CONTROL_TEXT)fields++;}
        if(first){if(!web_field_disabled(first))web_click(p,first,1);return;}
        if(fields>1)return;
    }
    if(!web_connected(p,form))return;
    if(checked){
        if(!web_has(form,"novalidate")&&!(button&&web_has(button,"formnovalidate"))){
            web_node_t *root=web_page_root(p),*first=NULL;char b[256],message[256]="";
            for(web_node_t *n=root;n;n=web_next(n,root))if(web_field_kind(n)&&web_form_of(p,n)==form&&web_field_problem(p,n,b,sizeof(b))){int quiet=web_event(p,n,"invalid",WEB_EVENT_CANCELABLE);if(!first){first=n;if(!quiet)snprintf(message,sizeof(message),"%s",b);}}
            if(first){web_page_update(p);if(web_focusable(p,first,0))web_page_focus(p,first,1);if(*message){web_request_t r={.kind=WEB_ASK_ALERT,.text=message};web_view_ask(p->view,&r,NULL,NULL);}return;}
        }
        if(web_event_submit(p,form,button)||!web_connected(p,form))return;
    }
    char *action=option(button,form,"formaction","action"),*method=option(button,form,"formmethod","method"),*enc=option(button,form,"formenctype","enctype"),*target=option(button,form,"formtarget","target"),*url=action&&*action?web_url_resolve(p->base,action):strdup(p->url),*type=NULL,*body=NULL;
    size_t n=0,size=0;int post=method&&!strcasecmp(method,"post"),dialog=method&&!strcasecmp(method,"dialog");web_csp_ask_t a={.url=url};
    if(dialog){web_node_t *d=form;while(d&&!web_is(d,LXB_TAG_DIALOG))d=d->parent;if(d){char *v=button?web_attr(button,"value"):NULL;web_event_named(p,d,"-close",v,NULL,NULL);web_attr_set(p,d,"open",NULL,0);free(v);}goto out;}
    if(!url||(!web_url_is(url,"javascript")&&!web_csp_allow(&p->csp,CSP_FORM,p->url,&a))){web_page_log(p,"error","The policy of the page blocks sending this form");goto out;}
    web_entry_t *e=web_form_data(p,form,button,&n);body=web_form_encode(e,n,post?enc:NULL,&type,&size);web_entries_free(e,n);if(!body)goto out;
    if(post){char *h=NULL,*origin=NULL;web_url_parts_t u;if(!web_url_split(p->url,&u)){origin=strdup(u.origin);web_url_parts_free(&u);}if(asprintf(&h,"Content-Type: %s\nOrigin: %s\n",type,origin?origin:"null")>0){web_load_request_t r={.url=url,.method="POST",.headers=h,.body=body,.body_size=size};web_page_navigate(p,url,target,0,&r);free(h);}free(origin);}
    else{char *full=NULL;size_t k=strcspn(url,"?#");if(asprintf(&full,"%.*s?%s",(int)k,url,body)>0)web_page_navigate(p,full,target,0,NULL);free(full);}
out:
    free(action);free(method);free(enc);free(target);free(url);free(type);free(body);
}
void web_form_reset(web_page_t *p,web_node_t *form){
    if(web_event(p,form,"reset",WEB_EVENT_BUBBLES|WEB_EVENT_CANCELABLE))return;
    web_node_t *root=web_page_root(p);
    for(web_node_t *n=root;n;n=web_next(n,root)){
        if(!web_field_kind(n)||web_form_of(p,n)!=form)continue;
        web_field_t *f=known(n);if(f){free(f->value);f->value=NULL;free(f->files);f->files=NULL;f->checked_set=f->mixed=0;f->anchor=f->caret=0;}
        if(web_is(n,LXB_TAG_SELECT))for(web_node_t *o=NULL;(o=web_option_next(n,o));){web_field_t *k=known(o);if(k)k->checked_set=0;}
    }
    web_page_dirty(p,WEB_DIRTY_BOXES|WEB_DIRTY_CONTROLS);
}
/* ---- contenteditable: plain text only ---- */
static web_node_t *text_here(web_page_t *p,web_node_t *host,uint32_t *at){
    web_node_t *n=(web_node_t *)(uintptr_t)p->caret.node;int in=0;for(web_node_t *k=n;k;k=k->parent)if(k==host)in=1;
    if(in&&n->type==LXB_DOM_NODE_TYPE_TEXT){*at=p->caret.at;return n;}
    web_node_t *last=NULL;for(web_node_t *k=web_next(host,host);k;k=web_next(k,host))if(k->type==LXB_DOM_NODE_TYPE_TEXT)last=k;
    if(!last){last=(web_node_t *)lxb_dom_document_create_text_node(&p->document->dom_document,(const lxb_char_t *)"",0);if(last)web_insert(p,host,last,NULL);}
    if(last)*at=(uint32_t)((lxb_dom_character_data_t *)last)->data.length;
    return last;
}
static void replace(web_page_t *p,web_node_t *n,uint32_t from,uint32_t to,const char *s){
    lxb_dom_character_data_t *d=(lxb_dom_character_data_t *)n;size_t k=d->data.length,t=strlen(s);if(to>k)to=(uint32_t)k;if(from>to)from=to;
    char *o=malloc(k-(to-from)+t+1);if(!o)return;
    memcpy(o,d->data.data,from);memcpy(o+from,s,t);memcpy(o+from+t,d->data.data+to,k-to);lxb_dom_character_data_replace(d,(const lxb_char_t *)o,k-(to-from)+t,0,k);free(o);
    p->anchor=p->caret=(web_point_t){n,from+(uint32_t)t};web_page_text_changed(p,n);
}
void web_edit_text(web_page_t *p,web_node_t *n,const char *s){
    uint32_t at;web_node_t *host=n;while(host->parent&&!web_has(host,"contenteditable"))host=host->parent;
    if(web_event_input(p,n,"beforeinput","insertText",s))return;
    web_node_t *t=text_here(p,host,&at);if(!t)return;
    uint32_t from=at;if(p->anchor.node==t&&p->caret.node==t)from=p->anchor.at<at?p->anchor.at:at,at=p->anchor.at<at?at:p->anchor.at;
    replace(p,t,from,at,s);web_event_input(p,n,"input","insertText",s);
}
int web_edit_key(web_page_t *p,web_node_t *n,const web_input_event_t *e){
    int ctrl=(e->mods&(WEB_MOD_CTRL|WEB_MOD_META))!=0;uint32_t at;web_node_t *host=n;while(host->parent&&!web_has(host,"contenteditable"))host=host->parent;
    if(ctrl&&!strcmp(e->code,"KeyV")){web_request_t q={.kind=WEB_ASK_PASTE};web_view_ask(p->view,&q,pasted,p);return 1;}
    if(ctrl&&!strcmp(e->code,"KeyC")){web_input_do(p,WEB_DO_COPY);return 1;}
    if(!strcmp(e->key,"Enter")){web_edit_text(p,n,"\n");return 1;}
    if(!strcmp(e->key,"Backspace")){web_node_t *t=text_here(p,host,&at);if(t&&!web_event_input(p,n,"beforeinput","deleteContentBackward",NULL)){const char *v=(const char *)((lxb_dom_character_data_t *)t)->data.data;uint32_t a=p->anchor.node==t?p->anchor.at:at;if(a==at)a=left(v,at,ctrl);replace(p,t,a<at?a:at,a<at?at:a,"");web_event_input(p,n,"input","deleteContentBackward",NULL);}return 1;}
    if(!strcmp(e->key,"ArrowLeft")||!strcmp(e->key,"ArrowRight")){web_node_t *t=text_here(p,host,&at);if(t){lxb_dom_character_data_t *d=(lxb_dom_character_data_t *)t;if(*(e->key+5)=='L')at=left((const char *)d->data.data,at,ctrl);else if(at<d->data.length)at=right((const char *)d->data.data,at,ctrl);p->anchor=p->caret=(web_point_t){t,at};web_page_dirty(p,WEB_DIRTY_PAINT);}return 1;}
    if(e->text[0]&&!ctrl&&(unsigned char)e->text[0]>=' '){web_edit_text(p,n,e->text);return 1;}
    return 0;
}
