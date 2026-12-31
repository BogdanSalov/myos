/* Native form state and bounded application/x-www-form-urlencoded GET.
 * No GUI dependency, no file uploads or password submission. */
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
    if(n->local_name==LXB_TAG_SELECT)return WEB_FORM_UNSUPPORTED;
    if(n->local_name==LXB_TAG_BUTTON)
        return (!len || eq(t,len,"submit"))?WEB_FORM_SUBMIT:WEB_FORM_UNSUPPORTED;
    if(n->local_name!=LXB_TAG_INPUT)return WEB_FORM_NONE;
    if(eq(t,len,"hidden"))return WEB_FORM_NONE;
    if(eq(t,len,"submit"))return WEB_FORM_SUBMIT;
    if(eq(t,len,"checkbox"))return WEB_FORM_CHECKBOX;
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
unsigned web_form_register(web_document_t *d,lxb_dom_node_t *n) {
    if(!d || !n)return 0;
    unsigned k=kind(n);
    if(k==WEB_FORM_NONE)return 0;
    web_control_t *c=find(d,n);
    if(c){
        c->disabled=disabled(n) || k!=c->kind;
        c->readonly=has(n,"readonly");
        return (unsigned)(c-d->controls)+1;
    }
    if(d->control_count>=WEB_FORM_MAX)return 0;
    size_t cap=capacity(n);
    char *value=k==WEB_FORM_TEXT && n->local_name==LXB_TAG_TEXTAREA?node_text(n,cap-1):
        k==WEB_FORM_UNSUPPORTED?strdup(""):attribute(n,"value",cap-1);
    char *label=k==WEB_FORM_UNSUPPORTED?strdup("Unsupported control"):
        n->local_name==LXB_TAG_BUTTON?node_text(n,255):
        k==WEB_FORM_SUBMIT?attribute(n,"value",255):strdup("");
    char *placeholder=attribute(n,"placeholder",255);
    if(label && k==WEB_FORM_SUBMIT && !*label){free(label);label=strdup("Submit");}
    if(!value || !label || !placeholder){free(value);free(label);free(placeholder);return 0;}
    /* Search textareas are deliberately a single-line entry in this version. */
    for(char *s=value;*s;s++)if(*s=='\n'||*s=='\r'||*s=='\t')*s=' ';
    c=&d->controls[d->control_count++];
    *c=(web_control_t){.node=n,.kind=k,.disabled=disabled(n),.readonly=has(n,"readonly"),
        .checked=has(n,"checked"),.capacity=cap,.value=value,.label=label,.placeholder=placeholder};
    return d->control_count;
}
void web_forms_free(web_document_t *d) {
    for(unsigned i=0;i<d->control_count;i++){
        free(d->controls[i].value);free(d->controls[i].label);free(d->controls[i].placeholder);
    }
}
static web_control_t *control(const web_page_t *p,unsigned id) {
    return p && p->document && id && id<=p->document->control_count?&p->document->controls[id-1]:NULL;
}
int web_form_info(const web_page_t *p,unsigned id,web_form_info_t *out) {
    web_control_t *c=control(p,id);
    if(!c || !out)return -1;
    *out=(web_form_info_t){.id=id,.kind=c->kind,.disabled=c->disabled,.readonly=c->readonly,
        .checked=c->checked,.capacity=c->capacity,.value=c->value,.label=c->label,.placeholder=c->placeholder};
    return 0;
}
int web_form_set(web_page_t *p,unsigned id,const char *value,int checked) {
    web_control_t *c=control(p,id);
    if(!c || c->disabled || c->readonly || disabled(c->node) || kind(c->node)!=c->kind)return -1;
    if(c->kind==WEB_FORM_CHECKBOX){c->checked=!!checked;return 0;}
    if(c->kind!=WEB_FORM_TEXT || !value || strlen(value)>=c->capacity ||
       strpbrk(value,"\r\n"))return -1;
    if(!strcmp(value,c->value))return 0;
    char *s=strdup(value);if(!s)return -1;
    free(c->value);c->value=s;return 0;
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
typedef struct {char data[WEB_URL_MAX+1];size_t n;} query_t;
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
char *web_form_submit(web_page_t *p,unsigned id,char *error,size_t size) {
    if(error && size)*error=0;
    web_control_t *c=control(p,id);
    if(!c || c->disabled || disabled(c->node) || kind(c->node)!=c->kind ||
       (c->kind!=WEB_FORM_TEXT && c->kind!=WEB_FORM_SUBMIT))
        return fail(error,size,"Not a submit control");
    web_document_t *d=p->document;
    lxb_dom_node_t *form=owner(c->node),*submitter=c->kind==WEB_FORM_SUBMIT?c->node:NULL;
    if(!form || !d->base)return fail(error,size,"No network form");
    /* Redirect navigation is not yet policy-aware. Fail closed for constrained
     * form submissions until redirect targets can also be checked. */
    if(web_csp_has_directive(&d->csp,"form-action")||web_csp_has_directive(&d->csp,"sandbox"))return fail(error,size,"Form blocked by CSP (redirect enforcement unavailable)");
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
    size_t len=0;
    const char *method=submitter && has(submitter,"formmethod")?attr(submitter,"formmethod",&len):attr(form,"method",&len);
    if(len && !eq(method,len,"get"))return fail(error,size,"Only GET forms supported");
    const char *action=submitter && has(submitter,"formaction")?attr(submitter,"formaction",&len):attr(form,"action",&len);
    if(len>WEB_URL_MAX || (len && memchr(action,0,len)))return fail(error,size,"Invalid form action");
    char *raw=len?strndup(action,len):strdup(d->base);
    char *url=raw?web_url(d->base,raw):NULL;free(raw);
    if(!url || !web_same_origin(d->base,url)){free(url);return fail(error,size,"Only same-origin HTTP(S) forms supported");}
    query_t q={0};visited=0;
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
        if(k==WEB_FORM_SUBMIT && n!=submitter)continue;
        if(k==WEB_FORM_CHECKBOX && !(state?state->checked:has(n,"checked"))){
            if(has(n,"required")){free(url);return fail(error,size,"A required checkbox is unchecked");}
            continue;
        }
        char *temp=NULL;
        if(k==WEB_FORM_TEXT && state){value=state->value;vl=strlen(value);}
        else if(k==WEB_FORM_TEXT && n->local_name==LXB_TAG_TEXTAREA){
            temp=node_text(n,WEB_FORM_VALUE_MAX);value=temp;vl=temp?strlen(temp):0;
            if(!temp){free(url);return fail(error,size,"Out of memory");}
        }else{
            value=attr(n,"value",&vl);
            if(k==WEB_FORM_CHECKBOX && !value){value="on";vl=2;}
        }
        if(k==WEB_FORM_TEXT && has(n,"required") && !vl){free(temp);free(url);return fail(error,size,"A required field is empty");}
        int rc=nl && pair(&q,name,nl,value?value:"",vl);
        free(temp);
        if(rc){free(url);return fail(error,size,"Form URL too long");}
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
