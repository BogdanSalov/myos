/* Native form state and bounded application/x-www-form-urlencoded GET.
 * Passwords are editable but never serialized to a GET URL. */
#include "document.h"
#include <lexbor/dom/interfaces/element.h>
#include <lexbor/dom/interfaces/document.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <stdio.h>

static const char *attr(lxb_dom_node_t *n,const char *key,size_t *len) {
    *len=0;
    return (const char *)lxb_dom_element_get_attribute(lxb_dom_interface_element(n),
        (const lxb_char_t *)key,strlen(key),len);
}
static int has(lxb_dom_node_t *n,const char *key) {
    return lxb_dom_element_has_attribute(lxb_dom_interface_element(n),(const lxb_char_t *)key,strlen(key));
}
static int eq(const char *s,size_t n,const char *v) { return s && n==strlen(v) && !strncasecmp(s,v,n); }
static char *copy(const char *s,size_t n,size_t max) {
    if(!s)return strdup("");
    if(n>max) { n=max; while(n && ((unsigned char)s[n]&0xc0)==0x80)n--; }
    return strndup(s,n);
}
static char *attribute(lxb_dom_node_t *n,const char *key,size_t max) {
    size_t len=0;const char *s=attr(n,key,&len);return copy(s,len,max);
}
static int disabled(lxb_dom_node_t *n) {
    if(has(n,"disabled"))return 1;
    for(lxb_dom_node_t *p=n->parent;p;p=p->parent)
        if(p->type==LXB_DOM_NODE_TYPE_ELEMENT && p->local_name==LXB_TAG_FIELDSET && has(p,"disabled"))return 1;
    return 0; /* Conservatively also disables the first legend's controls. */
}
static unsigned kind(lxb_dom_node_t *n) {
    size_t len=0; const char *t=attr(n,"type",&len);
    if(n->local_name==LXB_TAG_TEXTAREA) return WEB_FORM_TEXT;
    if(n->local_name==LXB_TAG_SELECT)return has(n,"multiple")?WEB_FORM_UNSUPPORTED:WEB_FORM_SELECT;
    if(n->local_name==LXB_TAG_BUTTON)
        return eq(t,len,"button")?WEB_FORM_BUTTON:eq(t,len,"reset")?WEB_FORM_RESET:WEB_FORM_SUBMIT;
    if(n->local_name!=LXB_TAG_INPUT)return WEB_FORM_NONE;
    if(eq(t,len,"hidden"))return WEB_FORM_NONE;
    if(eq(t,len,"submit"))return WEB_FORM_SUBMIT;
    if(eq(t,len,"checkbox"))return WEB_FORM_CHECKBOX;
    if(eq(t,len,"radio"))return WEB_FORM_RADIO;
    if(eq(t,len,"password"))return WEB_FORM_PASSWORD;
    if(eq(t,len,"button"))return WEB_FORM_BUTTON;
    if(eq(t,len,"reset"))return WEB_FORM_RESET;
    if(!len || eq(t,len,"text") || eq(t,len,"search") || eq(t,len,"email") || eq(t,len,"url") || eq(t,len,"tel"))
        return WEB_FORM_TEXT;
    return WEB_FORM_UNSUPPORTED;
}
static web_control_t *find(web_document_t *d,lxb_dom_node_t *n) {
    for(unsigned i=0;i<d->control_count;i++)if(d->controls[i].node==n)return &d->controls[i];
    return NULL;
}
static size_t capacity(lxb_dom_node_t *n) {
    size_t len=0;const char *s=attr(n,"maxlength",&len);size_t v=0;
    if(!s || !len || len>5)return WEB_FORM_VALUE_MAX+1;
    for(size_t i=0;i<len;i++){
        if(s[i]<'0'||s[i]>'9')return WEB_FORM_VALUE_MAX+1;
        v=v*10+(unsigned)(s[i]-'0');
    }
    /* UTF-8 byte limit, intentionally more conservative than HTML UTF-16. */
    return (v>WEB_FORM_VALUE_MAX?WEB_FORM_VALUE_MAX:v)+1;
}
static char *node_text(lxb_dom_node_t *n,size_t max) {
    size_t len=0;lxb_char_t *s=lxb_dom_node_text_content(n,&len);
    char *r=copy((const char *)s,len,max);
    if(s)lxb_dom_document_destroy_text(n->owner_document,s);
    return r;
}
static int option_disabled(lxb_dom_node_t *n){
    return has(n,"disabled")||(n->parent&&n->parent->type==LXB_DOM_NODE_TYPE_ELEMENT&&n->parent->local_name==LXB_TAG_OPTGROUP&&has(n->parent,"disabled"));
}
static void free_options(web_control_t *c){
    for(unsigned i=0;i<c->option_count;i++){free(c->options[i]);free(c->option_values[i]);}
    c->option_count=0;c->selected=-1;
}
static int options_walk(web_control_t *c,lxb_dom_node_t *n,unsigned depth,unsigned *visited){
    if(depth>16)return -1;
    for(;n;n=n->next){
        if(++*visited>4096)return -1;
        if(n->type!=LXB_DOM_NODE_TYPE_ELEMENT)continue;
        if(n->local_name==LXB_TAG_OPTGROUP){
            if(options_walk(c,n->first_child,depth+1,visited))return -1;
        }else if(n->local_name==LXB_TAG_OPTION&&!option_disabled(n)){
            unsigned i=c->option_count;
            if(i>=WEB_FORM_OPTIONS_MAX)return -1;
            char *label=has(n,"label")?attribute(n,"label",255):node_text(n,255);
            char *value=has(n,"value")?attribute(n,"value",WEB_FORM_VALUE_MAX):node_text(n,WEB_FORM_VALUE_MAX);
            if(!label||!value){free(label);free(value);return -1;}
            c->options[i]=label;c->option_values[i]=value;c->option_count++;
            if(has(n,"selected"))c->selected=(int)i;
        }
    }
    return 0;
}
static void secure_free(char *s){if(s){explicit_bzero(s,strlen(s));free(s);}}
static int text_kind(unsigned k){return k==WEB_FORM_TEXT||k==WEB_FORM_PASSWORD;}
/* Programmatic values are not user keystrokes: maxlength restricts editing,
 * not assigning .value. Keep the DOM value separate from the GUI capacity. */
static int ascii_whitespace(unsigned char ch){
    return ch==' '||ch=='\t'||ch=='\n'||ch=='\r'||ch=='\f';
}
static char *normalize_value(lxb_dom_node_t *node,const char *value,size_t len){
    char *out=malloc(len+1);if(!out)return NULL;
    size_t at=0,tl=0;const char *type=attr(node,"type",&tl);
    int textarea=node->local_name==LXB_TAG_TEXTAREA;
    int trim=!textarea&&(eq(type,tl,"email")||eq(type,tl,"url"));
    for(size_t i=0;i<len;i++){
        char ch=value[i];
        if(ch=='\r'){
            if(textarea){out[at++]='\n';if(i+1<len&&value[i+1]=='\n')i++;}
        }else if(ch!='\n'||textarea)out[at++]=ch;
    }
    if(trim){
        size_t begin=0;while(begin<at&&ascii_whitespace((unsigned char)out[begin]))begin++;
        while(at>begin&&ascii_whitespace((unsigned char)out[at-1]))at--;
        memmove(out,out+begin,at-begin);at-=begin;
    }
    out[at]=0;return out;
}
/* Return 1 for a change, 0 for an identical value, -1 on allocation failure.
 * The caller validates storage and execution budgets before entering. */
int web_form_update_script_value(web_control_t *c,const char *value,size_t len){
    if(!c||!text_kind(c->kind)||kind(c->node)!=c->kind)return -1;
    char *s=normalize_value(c->node,value,len);if(!s)return -1;
    if(c->value&&!strcmp(c->value,s)){secure_free(s);return 0;}
    secure_free(c->value);c->value=s;return 1;
}
static lxb_dom_node_t *owner(lxb_dom_node_t *);
unsigned web_form_register(web_document_t *d,lxb_dom_node_t *n) {
    if(!d || !n)return 0;
    unsigned k=kind(n);
    if(k==WEB_FORM_NONE)return 0;
    web_control_t *c=find(d,n);
    if(c&&(k==c->kind||(text_kind(k)&&text_kind(c->kind)))){
        c->kind=k;c->capacity=capacity(n);
        c->disabled=disabled(n)||(k==WEB_FORM_SELECT&&!c->option_count);
        c->readonly=has(n,"readonly");
        return (unsigned)(c-d->controls)+1;
    }
    /* Reuse the stable slot when input.type changes value mode. Do not
     * leave the former control kind active after a type feature probe. */
    if(!c&&d->control_count>=WEB_FORM_MAX)return 0;
    size_t cap=capacity(n);
    char *value=k==WEB_FORM_TEXT && n->local_name==LXB_TAG_TEXTAREA?node_text(n,WEB_FORM_VALUE_MAX):
        k==WEB_FORM_UNSUPPORTED?strdup(""):attribute(n,"value",WEB_FORM_VALUE_MAX);
    char *label=k==WEB_FORM_UNSUPPORTED?strdup("Unsupported control"):
        n->local_name==LXB_TAG_BUTTON?node_text(n,255):
        (k==WEB_FORM_SUBMIT||k==WEB_FORM_BUTTON||k==WEB_FORM_RESET)?attribute(n,"value",255):strdup("");
    char *placeholder=attribute(n,"placeholder",255);
    if(label&&!*label&&(k==WEB_FORM_BUTTON||k==WEB_FORM_RESET||k==WEB_FORM_SUBMIT)){
        char *accessible=attribute(n,"aria-label",255);
        if(accessible&&*accessible){free(label);label=accessible;}else free(accessible);
    }
    if(label && !*label&&(k==WEB_FORM_SUBMIT||k==WEB_FORM_RESET||k==WEB_FORM_BUTTON)){free(label);label=strdup(k==WEB_FORM_SUBMIT?"Submit":k==WEB_FORM_RESET?"Reset":"Button");}
    if(!value || !label || !placeholder){free(value);free(label);free(placeholder);return 0;}
    if(text_kind(k)){
        char *normalized=normalize_value(n,value,strlen(value));
        secure_free(value);value=normalized;
        if(!value){free(label);free(placeholder);return 0;}
    }
    if(c){secure_free(c->value);free(c->label);free(c->placeholder);free_options(c);}
    else c=&d->controls[d->control_count++];
    *c=(web_control_t){.node=n,.kind=k,.disabled=disabled(n),.readonly=has(n,"readonly"),
        .checked=has(n,"checked"),.capacity=cap,.value=value,.label=label,.placeholder=placeholder};
    c->selected=-1;
    if(k==WEB_FORM_SELECT){
        unsigned visited=0;
        if(options_walk(c,n->first_child,0,&visited)){free_options(c);c->disabled=1;}
        else if(c->option_count){if(c->selected<0)c->selected=0;free(c->value);c->value=strdup(c->option_values[c->selected]);if(!c->value){c->value=strdup("");c->disabled=1;}}
    }
    return (unsigned)(c-d->controls)+1;
}
void web_forms_free(web_document_t *d) {
    for(unsigned i=0;i<d->control_count;i++){
        secure_free(d->controls[i].value);free(d->controls[i].label);free(d->controls[i].placeholder);free_options(&d->controls[i]);
    }
}
static web_control_t *control(const web_page_t *p,unsigned id) {
    return p && p->document && id && id<=p->document->control_count?&p->document->controls[id-1]:NULL;
}
int web_form_info(const web_page_t *p,unsigned id,web_form_info_t *out) {
    web_control_t *c=control(p,id);
    if(!c || !out)return -1;
    *out=(web_form_info_t){.id=id,.kind=c->kind,.disabled=c->disabled,.readonly=c->readonly,
        .checked=c->checked,.capacity=c->capacity,.value=c->value?c->value:"",.label=c->label,.placeholder=c->placeholder,
        .option_count=c->option_count,.selected=c->selected,.options=(const char *const *)c->options};
    return 0;
}
web_control_t *web_form_node(web_document_t *d,lxb_dom_node_t *n){
    if(!d||!n||n->type!=LXB_DOM_NODE_TYPE_ELEMENT||n->ns!=LXB_NS_HTML)return NULL;
    unsigned id=web_form_register(d,n);return id?&d->controls[id-1]:NULL;
}
int web_form_update_node(web_document_t *d,web_control_t *c,const char *value,int checked){
    if(!c||kind(c->node)!=c->kind)return -1;
    if(c->kind==WEB_FORM_CHECKBOX){c->checked=!!checked;return 0;}
    if(c->kind==WEB_FORM_RADIO){
        if(!checked){c->checked=0;return 0;}
        size_t len=0;const char *name=attr(c->node,"name",&len);
        if(len)for(unsigned i=0;i<d->control_count;i++){
            web_control_t *other=&d->controls[i];size_t n=0;
            if(other==c||other->kind!=WEB_FORM_RADIO||owner(other->node)!=owner(c->node))continue;
            const char *key=attr(other->node,"name",&n);
            if(n==len&&key&&!memcmp(name,key,n))other->checked=0;
        }
        c->checked=1;return 0;
    }
    if(!text_kind(c->kind) || !value || strlen(value)>WEB_FORM_VALUE_MAX ||
       (strlen(value)>=c->capacity&&(!c->value||strlen(value)>=strlen(c->value))) ||
       strpbrk(value,"\r\n"))return -1;
    if(c->value&&!strcmp(value,c->value))return 0;
    char *s=strdup(value);if(!s)return -1;
    secure_free(c->value);c->value=s;return 0;
}
static void edit_events(web_document_t *d,web_control_t *c,int change){
    if(!d->script)return;
    web_script_dispatch(d->script,c->node,"input");
    if(change)web_script_dispatch(d->script,c->node,"change");
}
int web_form_set(web_page_t *p,unsigned id,const char *value,int checked){
    web_control_t *c=control(p,id);
    if(!c||c->disabled||c->readonly||disabled(c->node))return -1;
    if(c->kind==WEB_FORM_RADIO&&!checked)return 0;
    if(web_form_update_node(p->document,c,value,checked))return -1;
    unsigned old=p->document->script?p->document->script->callback_errors:0;
    edit_events(p->document,c,!text_kind(c->kind));
    if(p->document->script)p->script_errors+=p->document->script->callback_errors-old;return 0;
}
int web_form_update_selection(web_control_t *c,int selected){
    if(!c||c->kind!=WEB_FORM_SELECT||selected<-1||(selected>=0&&(unsigned)selected>=c->option_count))return -1;
    char *value=strdup(selected<0?"":c->option_values[selected]);if(!value)return -1;
    secure_free(c->value);c->value=value;c->selected=selected;return 0;
}
int web_form_select(web_page_t *p,unsigned id,int selected){
    web_control_t *c=control(p,id);
    if(!c||c->disabled||disabled(c->node)||selected<0||web_form_update_selection(c,selected))return -1;
    unsigned old=p->document->script?p->document->script->callback_errors:0;
    edit_events(p->document,c,1);
    if(p->document->script)p->script_errors+=p->document->script->callback_errors-old;return 0;
}
static lxb_dom_node_t *owner(lxb_dom_node_t *n) {
    if(has(n,"form"))return NULL; /* External form association not yet supported. */
    for(lxb_dom_node_t *p=n->parent;p;p=p->parent)
        if(p->type==LXB_DOM_NODE_TYPE_ELEMENT && p->local_name==LXB_TAG_FORM)return p;
    return NULL;
}
static lxb_dom_node_t *next(lxb_dom_node_t *n,lxb_dom_node_t *root) {
    if(n->first_child && !(n->type==LXB_DOM_NODE_TYPE_ELEMENT &&
       (n->local_name==LXB_TAG_TEMPLATE || n->local_name==LXB_TAG_SCRIPT)))return n->first_child;
    while(n!=root && !n->next)n=n->parent;
    return n==root?NULL:n->next;
}
int web_form_activate(web_page_t *p,unsigned id){
    web_control_t *c=control(p,id);
    if(!c||c->disabled||disabled(c->node))return 1;
    web_document_t *d=p->document;
    if(d->script&&web_script_dispatch(d->script,c->node,"click"))return 1;
    if(c->kind==WEB_FORM_RESET){
        lxb_dom_node_t *form=owner(c->node);
        if(!form||(d->script&&web_script_dispatch(d->script,form,"reset")))return 1;
        for(unsigned i=0;i<d->control_count;i++){
            web_control_t *a=&d->controls[i];if(owner(a->node)!=form)continue;
            if(text_kind(a->kind)){
                char *val=a->node->local_name==LXB_TAG_TEXTAREA?node_text(a->node,WEB_FORM_VALUE_MAX):attribute(a->node,"value",WEB_FORM_VALUE_MAX);
                if(val){web_form_update_script_value(a,val,strlen(val));secure_free(val);}
            }else if(a->kind==WEB_FORM_CHECKBOX||a->kind==WEB_FORM_RADIO)a->checked=has(a->node,"checked");
            else if(a->kind==WEB_FORM_SELECT){
                free_options(a);unsigned visited=0;
                if(options_walk(a,a->node->first_child,0,&visited)){free_options(a);a->disabled=1;}
                else if(a->option_count){if(a->selected<0)a->selected=0;char *val=strdup(a->option_values[a->selected]);if(val){secure_free(a->value);a->value=val;}}
            }
        }
    }
    return 0;
}
typedef struct {char data[WEB_URL_MAX+1];size_t n;} query_t;
static void wipe_query(query_t *q){explicit_bzero(q,sizeof(*q));}
static int put(query_t *q,char c) {
    if(q->n==WEB_URL_MAX)return -1;
    q->data[q->n++]=c;q->data[q->n]=0;return 0;
}
static int encode(query_t *q,const char *s,size_t len) {
    const char hex[]="0123456789ABCDEF";
    for(size_t i=0;i<len;i++){
        unsigned char c=(unsigned char)s[i];
        if((c>='A'&&c<='Z')||(c>='a'&&c<='z')||(c>='0'&&c<='9')||c=='-'||c=='_'||c=='.'||c=='*'){
            if(put(q,(char)c))return -1;
        }else if(c==' '){if(put(q,'+'))return -1;}
        else if(put(q,'%')||put(q,hex[c>>4])||put(q,hex[c&15]))return -1;
    }
    return 0;
}
static int pair(query_t *q,const char *name,size_t n,const char *v,size_t len) {
    return (q->n && put(q,'&')) || encode(q,name,n) || put(q,'=') || encode(q,v,len);
}
static char *fail(char *error,size_t size,const char *msg) {
    if(error && size)snprintf(error,size,"%s",msg);
    return NULL;
}
static char *form_build(web_page_t *p,unsigned id,char *error,size_t size,char **post_body) {
    if(post_body)*post_body=NULL;
    if(error && size)*error=0;
    web_control_t *c=control(p,id);
    if(!c || c->disabled || disabled(c->node) || kind(c->node)!=c->kind ||
       (!text_kind(c->kind) && c->kind!=WEB_FORM_SUBMIT))
        return fail(error,size,"Not a submit control");
    web_document_t *d=p->document;
    lxb_dom_node_t *form=owner(c->node),*submitter=c->kind==WEB_FORM_SUBMIT?c->node:NULL;
    if(!form || !d->base)return fail(error,size,"No network form");
    /* Redirect navigation is not yet policy-aware. Fail closed for constrained
     * form submissions until redirect targets can also be checked. */
    if(!post_body&&(web_csp_has_directive(&d->csp,"form-action")||web_csp_has_directive(&d->csp,"sandbox")))return fail(error,size,"Form blocked by CSP (redirect enforcement unavailable)");
    /* Do not submit detached controls or forms. */
    lxb_dom_node_t *root=form;
    while(root->parent)root=root->parent;
    if(root!=lxb_dom_interface_node(d->dom))return fail(error,size,"Detached form");
    unsigned visited=0;
    if(!submitter)for(lxb_dom_node_t *n=form->first_child;n;n=next(n,form)){
        if(++visited>8192)return fail(error,size,"Form too large");
        if(n->type==LXB_DOM_NODE_TYPE_ELEMENT && kind(n)==WEB_FORM_SUBMIT && owner(n)==form && !disabled(n)){
            submitter=n;break;
        }
    }
    if(post_body&&d->script&&web_script_dispatch(d->script,form,"submit"))return fail(error,size,"Form submission canceled");
    if(owner(c->node)!=form||disabled(c->node))return fail(error,size,"Form changed during submission");
    root=form;while(root->parent)root=root->parent;
    if(root!=lxb_dom_interface_node(d->dom))return fail(error,size,"Detached form");
    size_t len=0;
    const char *method=submitter && has(submitter,"formmethod")?attr(submitter,"formmethod",&len):attr(form,"method",&len);
    int post=eq(method,len,"post");
    if((post&&!post_body)||(len&&!post&&!eq(method,len,"get")))return fail(error,size,"Unsupported form method");
    if(post){
        const char *encoding=submitter&&has(submitter,"formenctype")?attr(submitter,"formenctype",&len):attr(form,"enctype",&len);
        if(len&&!eq(encoding,len,"application/x-www-form-urlencoded"))return fail(error,size,"Unsupported POST encoding");
    }
    const char *action=submitter && has(submitter,"formaction")?attr(submitter,"formaction",&len):attr(form,"action",&len);
    if(len>WEB_URL_MAX || (len && memchr(action,0,len)))return fail(error,size,"Invalid form action");
    char *raw=len?strndup(action,len):strdup(d->base);
    char *url=raw?web_url(d->base,raw):NULL;free(raw);
    if(!url || !web_same_origin(d->base,url)){free(url);return fail(error,size,"Only same-origin HTTP(S) forms supported");}
    if(post&&(strncasecmp(d->base,"https://",8)||strncasecmp(url,"https://",8))){free(url);return fail(error,size,"POST requires HTTPS");}
    if(post_body&&!web_csp_allow(&d->csp,CSP_FORM,d->base,url,NULL,0,NULL,0)){free(url);return fail(error,size,"Form action blocked by CSP");}
    query_t q __attribute__((cleanup(wipe_query)))={0};visited=0;
    for(lxb_dom_node_t *n=form->first_child;n;n=next(n,form)){
        if(++visited>8192){free(url);return fail(error,size,"Form too large");}
        if(n->type!=LXB_DOM_NODE_TYPE_ELEMENT ||
           (n->local_name!=LXB_TAG_INPUT && n->local_name!=LXB_TAG_BUTTON &&
            n->local_name!=LXB_TAG_TEXTAREA && n->local_name!=LXB_TAG_SELECT) || owner(n)!=form || disabled(n))continue;
        size_t nl=0,vl=0,tl=0;
        const char *name=attr(n,"name",&nl),*type=attr(n,"type",&tl),*value=NULL;
        unsigned k=kind(n);
        web_control_t *state=find(d,n);
        if(k==WEB_FORM_UNSUPPORTED){
            if(eq(type,tl,"button") || eq(type,tl,"reset"))continue;
            /* Never silently submit a partial form containing sensitive or unsupported inputs. */
            if(nl || eq(type,tl,"password") || eq(type,tl,"file")){
                free(url);return fail(error,size,"Form contains an unsupported control");
            }
            continue;
        }
        if(k==WEB_FORM_BUTTON||k==WEB_FORM_RESET)continue;
        if(k==WEB_FORM_PASSWORD&&!post){free(url);return fail(error,size,"Password fields require HTTPS POST");}
        if(k==WEB_FORM_SUBMIT && n!=submitter)continue;
        if((k==WEB_FORM_CHECKBOX||k==WEB_FORM_RADIO) && !(state?state->checked:has(n,"checked"))){
            if(k==WEB_FORM_CHECKBOX&&has(n,"required")){free(url);return fail(error,size,"A required checkbox is unchecked");}
            if(k==WEB_FORM_RADIO&&has(n,"required")){
                int chosen=0;
                for(unsigned i=0;i<d->control_count;i++){
                    web_control_t *a=&d->controls[i];size_t an=0;
                    if(a->kind!=WEB_FORM_RADIO||!a->checked||disabled(a->node)||owner(a->node)!=form)continue;
                    const char *key=attr(a->node,"name",&an);
                    if(nl&&key&&nl==an&&!memcmp(name,key,nl)){chosen=1;break;}
                }
                if(!chosen){free(url);return fail(error,size,"A required radio group has no selection");}
            }
            continue;
        }
        char *temp=NULL;
        if(k==WEB_FORM_SELECT){
            if(!state||state->selected<0||state->disabled){free(url);return fail(error,size,"Select options unavailable");}
            value=state->value;vl=strlen(value);
        }else if(text_kind(k) && state){value=state->value;vl=strlen(value);}
        else if(k==WEB_FORM_TEXT && n->local_name==LXB_TAG_TEXTAREA){
            temp=node_text(n,WEB_FORM_VALUE_MAX);value=temp;vl=temp?strlen(temp):0;
            if(!temp){free(url);return fail(error,size,"Out of memory");}
        }else{
            value=attr(n,"value",&vl);
            if((k==WEB_FORM_CHECKBOX||k==WEB_FORM_RADIO) && !value){value="on";vl=2;}
        }
        if(text_kind(k) && has(n,"required") && !vl){free(temp);free(url);return fail(error,size,"A required field is empty");}
        int rc=nl && pair(&q,name,nl,value?value:"",vl);
        free(temp);
        if(rc){free(url);return fail(error,size,"Form URL too long");}
    }
    if(post){
        *post_body=strdup(q.data);
        if(!*post_body){free(url);return fail(error,size,"Out of memory");}
        return url;
    }
    /* GET submission replaces the action query, preserving any fragment. */
    char *hash=strchr(url,'#'),*old=strchr(url,'?');
    if(old && hash && old>hash)old=NULL;
    size_t prefix=(size_t)((old?old:hash?hash:url+strlen(url))-url);
    size_t suffix=hash?strlen(hash):0;
    if(prefix+1+q.n+suffix>WEB_URL_MAX){free(url);return fail(error,size,"Form URL too long");}
    char *result=malloc(prefix+1+q.n+suffix+1);
    if(!result){free(url);return fail(error,size,"Out of memory");}
    memcpy(result,url,prefix);result[prefix]='?';memcpy(result+prefix+1,q.data,q.n);
    if(suffix)memcpy(result+prefix+1+q.n,hash,suffix);
    result[prefix+1+q.n+suffix]=0;free(url);return result;
}

char *web_form_submit(web_page_t *p,unsigned id,char *error,size_t size){return form_build(p,id,error,size,NULL);}
void web_form_request_free(web_form_request_t *r){
    if(!r)return;free(r->url);secure_free(r->body);free(r->base);explicit_bzero(r,sizeof(*r));free(r);
}
web_form_request_t *web_form_prepare(web_page_t *p,unsigned id,char *error,size_t size){
    if(!p||!p->document)return NULL;
    web_form_request_t *r=calloc(1,sizeof(*r));if(!r){fail(error,size,"Out of memory");return NULL;}
    r->url=form_build(p,id,error,size,&r->body);
    if(!r->url){web_form_request_free(r);return NULL;}
    r->base=strdup(p->document->base);
    if(!r->base){web_form_request_free(r);fail(error,size,"Out of memory");return NULL;}
    r->csp_state=p->document->csp.state;memcpy(r->csp,p->document->csp.text,sizeof(r->csp));
    return r;
}
