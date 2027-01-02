/* Lists of sources of a Content-Security-Policy. Several policies all have to
 * agree; in each the first directive of a name counts. What is not understood
 * never permits anything. Interface: csp.h. */
#include "csp.h"
#include "../network/loader.h"
#include <mbedtls/md.h>
#include <mbedtls/base64.h>
#include <string.h>
#include <strings.h>
#include <stdlib.h>

typedef struct {const char *p;size_t n;} span_t;
static int ws(char c){return c==' '||c=='\t'||c=='\r'||c=='\n'||c=='\f';}
static int eq(span_t a,const char *s){return a.n==strlen(s)&&!strncasecmp(a.p,s,a.n);}
static span_t token(span_t *s){
    while(s->n&&ws(*s->p)){s->p++;s->n--;}
    size_t n=0;while(n<s->n&&!ws(s->p[n]))n++;
    span_t r={s->p,n};s->p+=n;s->n-=n;return r;
}
static span_t segment(span_t *s,char delim){
    size_t n=0;while(n<s->n&&s->p[n]!=delim)n++;
    span_t r={s->p,n};size_t step=n+(n<s->n);
    s->p+=step;s->n-=step;return r;
}
void web_csp_add(web_csp_t *c,const char *v,size_t n){
    char *q=realloc(c->text,c->length+n+2);if(!q){c->broken=1;return;}
    c->text=q;if(c->length)q[c->length++]=',';
    memcpy(q+c->length,v,n);c->length+=n;q[c->length]=0;
}
void web_csp_free(web_csp_t *c){free(c->text);memset(c,0,sizeof(*c));}
/* A pointer that is not NULL also stands for a directive without values. */
static span_t directive(span_t policy,const char *name){
    while(policy.n){span_t d=segment(&policy,';'),key=token(&d);if(eq(key,name))return d;}
    return (span_t){0};
}
static int has(span_t list,const char *word){span_t t;while((t=token(&list)).n)if(eq(t,word))return 1;return 0;}
int web_csp_has(const web_csp_t *c,const char *name){
    span_t all={c->text,c->length};while(all.n)if(directive(segment(&all,','),name).p)return 1;
    return 0;
}
int web_csp_sandboxed(const web_csp_t *c,const char *permission){
    span_t all={c->text,c->length};while(all.n){span_t d=directive(segment(&all,','),"sandbox");if(d.p&&!has(d,permission))return 1;}
    return 0;
}
static span_t effective(span_t p,web_csp_kind_t kind){
    static const char *const names[][3]={{"script-src-elem","script-src"},{"style-src-elem","style-src"},{"style-src-attr","style-src"},{"script-src-attr","script-src"},{"img-src"},{"connect-src"},{"script-src"},{"script-src"},{NULL},{"font-src"},{"frame-src","child-src"},{"media-src"},{"worker-src","child-src","script-src"},{NULL}};
    if(kind==CSP_FORM)return directive(p,"form-action");
    if(kind==CSP_BASE)return directive(p,"base-uri");
    for(int i=0;i<3&&names[kind][i];i++){span_t s=directive(p,names[kind][i]);if(s.p)return s;}
    return directive(p,"default-src");
}
static int prefix(span_t t,const char *p){size_t n=strlen(p);return t.n>=n&&!strncasecmp(t.p,p,n);}
static int hash_alg(span_t t,mbedtls_md_type_t *alg){
    if(prefix(t,"sha256-")){*alg=MBEDTLS_MD_SHA256;return 256;}
    if(prefix(t,"sha384-")){*alg=MBEDTLS_MD_SHA384;return 384;}
    if(prefix(t,"sha512-")){*alg=MBEDTLS_MD_SHA512;return 512;}
    return 0;
}
/* Compare digest bytes; accept the CSP base64url alphabet and omitted
 * padding, but reject invalid encodings and digest lengths. */
static int hash_bytes(span_t t,mbedtls_md_type_t *alg,unsigned char expected[64],size_t *out){
    if(!hash_alg(t,alg)||t.n<=7||t.n>96)return 0;
    unsigned char encoded[100];
    size_t len=t.n-7;
    for(size_t i=0;i<len;i++){
        unsigned char ch=(unsigned char)t.p[i+7];
        if(ch=='-')ch='+';else if(ch=='_')ch='/';
        if(!((ch>='a'&&ch<='z')||(ch>='A'&&ch<='Z')||(ch>='0'&&ch<='9')||ch=='+'||ch=='/'||ch=='='))return 0;
        encoded[i]=ch;
    }
    while(len%4)encoded[len++]='=';
    const mbedtls_md_info_t *info=mbedtls_md_info_from_type(*alg);
    return info&&!mbedtls_base64_decode(expected,64,out,encoded,len)&&*out==mbedtls_md_get_size(info);
}
static int digest_matches(span_t t,const void *src,size_t n){
    mbedtls_md_type_t alg;unsigned char expected[64],digest[64];size_t out=0;
    if(!hash_bytes(t,&alg,expected,&out))return 0;
    const mbedtls_md_info_t *info=mbedtls_md_info_from_type(alg);
    if(!info||mbedtls_md(info,src,n,digest))return 0;
    unsigned diff=0;for(size_t i=0;i<out;i++)diff|=expected[i]^digest[i];
    return !diff;
}
/* A script from elsewhere may be named by its hash: all hashes of integrity= must be in the policy. */
static int integrity_allowed(span_t list,const char *integrity,size_t n){
    if(!integrity||!n||n>2048||memchr(integrity,0,n))return 0;
    span_t metadata={integrity,n},m;unsigned valid=0;
    while((m=token(&metadata)).n){
        mbedtls_md_type_t alg;unsigned char digest[64];size_t len=0;
        if(!hash_alg(m,&alg))continue;
        if(!hash_bytes(m,&alg,digest,&len))return 0;
        valid++;
        span_t rest=list,t;int found=0;
        while((t=token(&rest)).n){
            if(t.n<3||t.p[0]!='\''||t.p[t.n-1]!='\'')continue;
            unsigned char other[64];size_t olen=0;mbedtls_md_type_t oa;
            if(hash_bytes((span_t){t.p+1,t.n-2},&oa,other,&olen)&&oa==alg&&olen==len&&!memcmp(digest,other,len)){found=1;break;}
        }
        if(!found)return 0;
    }
    return valid!=0;
}

int web_sri_verify(const char *integrity,const void *src,size_t n){
    if(!integrity)return 1;
    span_t list={integrity,strlen(integrity)},t;int strongest=0,match=0;
    while((t=token(&list)).n){
        mbedtls_md_type_t alg;int rank=hash_alg(t,&alg);
        if(!rank||rank<strongest)continue;
        if(rank>strongest){strongest=rank;match=0;}
        if(digest_matches(t,src,n))match=1;
    }
    return !strongest||match;
}
static int port_of(const web_url_parts_t *u){return *u->port?atoi(u->port):!strcmp(u->protocol,"https:")||!strcmp(u->protocol,"wss:")?443:80;}
static int source_url(span_t t,const char *page,const char *url){
    int web=web_url_is(url,"http")||web_url_is(url,"https")||web_url_is(url,"ws")||web_url_is(url,"wss");
    if(eq(t,"'self'")){
        if(web_url_same_origin(page,url))return 1;
        if(!web_url_is(url,"wss")&&!web_url_is(url,"ws"))return 0;
        web_url_parts_t a,b;int ok=!web_url_split(page,&a)&&!web_url_split(url,&b)&&!strcasecmp(a.hostname,b.hostname)&&port_of(&a)==port_of(&b);web_url_parts_free(&a);web_url_parts_free(&b);return ok;
    }
    if(eq(t,"*"))return web;
    if(!t.n||*t.p=='\'')return 0;
    if(t.p[t.n-1]==':'){ /* a scheme; the secure one is always as good */
        size_t n=strcspn(url,":");if(n==t.n-1&&!strncasecmp(url,t.p,n))return 1;
        return (eq(t,"http:")&&web_url_is(url,"https"))||(eq(t,"ws:")&&web_url_is(url,"wss"));
    }
    if(!web)return 0;
    char *s=strndup(t.p,t.n),*host=s,*name=NULL;web_url_parts_t u={0};int ok=0;if(!s||web_url_split(url,&u))goto out;
    char *mark=strstr(s,"://");
    if(mark){*mark=0;host=mark+3;name=s;size_t n=strlen(u.protocol)-1;if((strlen(name)!=n||strncasecmp(name,u.protocol,n))&&!(!strcasecmp(name,"http")&&!strcmp(u.protocol,"https:"))&&!(!strcasecmp(name,"ws")&&!strcmp(u.protocol,"wss:")))goto out;}
    else if(web_url_is(page,"https")&&(!strcmp(u.protocol,"http:")||!strcmp(u.protocol,"ws:")))goto out;
    char *path=strchr(host,'/'),*port;char *keep=NULL;if(path){keep=strdup(path);*path=0;}
    port=strrchr(host,':');if(port)*port++=0;
    size_t hn=strlen(host),un=strlen(u.hostname);
    ok=!strcmp(host,"*")||(!strncmp(host,"*.",2)?un>hn-1&&!strcasecmp(u.hostname+un-(hn-1),host+1):!strcasecmp(host,u.hostname));
    if(port?strcmp(port,"*")&&atoi(port)!=port_of(&u):*u.port!=0)ok=0;
    if(ok&&keep&&strcmp(keep,"/")){size_t n=strlen(keep);ok=keep[n-1]=='/'?!strncmp(u.pathname,keep,n):!strcmp(u.pathname,keep);}
    free(keep);
out:
    free(s);web_url_parts_free(&u);return ok;
}
static int allows(span_t list,web_csp_kind_t kind,const char *page,const web_csp_ask_t *a){
    if(!list.p)return 1;
    if(kind==CSP_EVAL)return has(list,"'unsafe-eval'");
    if(kind==CSP_WASM)return has(list,"'unsafe-eval'")||has(list,"'wasm-unsafe-eval'");
    int element=kind==CSP_SCRIPT||kind==CSP_STYLE||kind==CSP_WORKER,attribute=kind==CSP_STYLE_ATTR||kind==CSP_SCRIPT_ATTR,strict=(kind==CSP_SCRIPT||kind==CSP_WORKER)&&has(list,"'strict-dynamic'");
    int hashes=!attribute||has(list,"'unsafe-hashes'"),strong=0;span_t rest=list,t;
    while((t=token(&rest)).n){
        if(prefix(t,"'nonce-")&&t.n>8&&t.p[t.n-1]=='\''){strong=1;if(element&&a->nonce&&strlen(a->nonce)==t.n-8&&!memcmp(a->nonce,t.p+7,t.n-8))return 1;continue;}
        mbedtls_md_type_t alg;if(t.n>9&&t.p[0]=='\''&&t.p[t.n-1]=='\''&&hash_alg((span_t){t.p+1,t.n-2},&alg)){strong=1;if(!a->url&&a->source&&hashes&&digest_matches((span_t){t.p+1,t.n-2},a->source,a->length))return 1;continue;}
        if(a->url&&!strict&&source_url(t,page,a->url))return 1;
    }
    if(a->url)return (strict&&a->dynamic)||(kind==CSP_SCRIPT&&integrity_allowed(list,a->integrity,a->integrity?strlen(a->integrity):0));
    return (strict&&a->dynamic&&kind==CSP_SCRIPT)||(!strict&&!strong&&has(list,"'unsafe-inline'"));
}
int web_csp_allow(const web_csp_t *c,web_csp_kind_t kind,const char *page,const web_csp_ask_t *a){
    if(c->broken)return 0;
    span_t all={c->text,c->length};while(all.n)if(!allows(effective(segment(&all,','),kind),kind,page,a))return 0;
    return 1;
}
