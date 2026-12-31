/* Bounded CSP source-list enforcement. Multiple policies intersect, and the
 * first occurrence of a directive wins within each policy. Unsupported
 * source expressions never grant permission. See W3C CSP Level 3. */
#include "csp.h"
#include <mbedtls/md.h>
#include <mbedtls/base64.h>
#include <string.h>
#include <strings.h>
#include <stdio.h>
#include <stdlib.h>
#include <curl/curl.h>

typedef struct {const char *p;size_t n;} span_t;
static int ws(char c){return c==' '||c=='\t'||c=='\r'||c=='\n'||c=='\f';}
static int eq(span_t a,const char *s){return a.n==strlen(s)&&!strncasecmp(a.p,s,a.n);}
static span_t token(span_t *s){
    while(s->n && ws(*s->p)){s->p++;s->n--;}
    size_t n=0;while(n<s->n&&!ws(s->p[n]))n++;
    span_t r={s->p,n};s->p+=n;s->n-=n;return r;
}
static span_t segment(span_t *s,char delim){
    size_t n=0;while(n<s->n&&s->p[n]!=delim)n++;
    span_t r={s->p,n};size_t step=n+(n<s->n);
    s->p+=step;s->n-=step;return r;
}
void web_csp_append(char *dst,int *state,const char *value,size_t n){
    if(*state==2)return;
    while(n&&ws(*value)){value++;n--;}
    while(n&&ws(value[n-1]))n--;
    size_t old=strlen(dst);
    if(n>WEB_CSP_MAX-old || (old && n==WEB_CSP_MAX-old)){*state=2;return;}
    for(size_t i=0;i<n;i++){
        unsigned char c=(unsigned char)value[i];
        if((c<32&&c!='\t')||c>=127){*state=2;return;}
    }
    if(old&&n)dst[old++]=',';
    memcpy(dst+old,value,n);dst[old+n]=0;*state=1;
}
/* A non-NULL span also represents an explicitly empty directive. */
static span_t directive(span_t policy,const char *name){
    while(policy.n){
        span_t d=segment(&policy,';'),key=token(&d);
        if(eq(key,name))return d;
    }
    return (span_t){0};
}
static int has(span_t list,const char *word){
    span_t t;while((t=token(&list)).n)if(eq(t,word))return 1;
    return 0;
}
int web_csp_has_directive(const web_csp_t *p,const char *name){
    if(!p||!p->state)return 0;
    if(p->state==2)return 1;
    span_t all={p->text,strlen(p->text)};
    while(all.n)if(directive(segment(&all,','),name).p)return 1;
    return 0;
}
int web_csp_runtime_allowed(const web_csp_t *p){
    return !p||(!p->state)||(p->state==1&&
        !web_csp_has_directive(p,"sandbox")&&
        !web_csp_has_directive(p,"require-trusted-types-for"));
}
static span_t effective(span_t p,web_csp_kind_t kind){
    const char *first=NULL,*second=NULL;
    switch(kind){
    case CSP_SCRIPT:first="script-src-elem";second="script-src";break;
    case CSP_EVAL:first="script-src";break;
    case CSP_STYLE:first="style-src-elem";second="style-src";break;
    case CSP_STYLE_ATTR:first="style-src-attr";second="style-src";break;
    case CSP_IMAGE:first="img-src";break;
    case CSP_FONT:first="font-src";break;
    case CSP_CONNECT:first="connect-src";break;
    case CSP_FORM:return directive(p,"form-action");
    }
    span_t s=directive(p,first);
    if(!s.p&&second)s=directive(p,second);
    return s.p?s:directive(p,"default-src");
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
/* CSP external hash authorization requires every supported integrity hash
 * to appear in this policy. SRI independently checks the strongest digest
 * against the downloaded bytes. Unknown algorithms never grant permission. */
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
    if(!integrity||!*integrity)return 0;
    span_t list={integrity,strlen(integrity)},t;int strongest=0,match=0;
    while((t=token(&list)).n){
        mbedtls_md_type_t alg;int rank=hash_alg(t,&alg);
        if(!rank||rank<strongest)continue;
        if(rank>strongest){strongest=rank;match=0;}
        if(digest_matches(t,src,n))match=1;
    }
    return strongest&&match;
}
static int scheme(const char *url,const char *s){
    size_t n=strlen(s);return url&&!strncasecmp(url,s,n)&&url[n]==':';
}
/* Match HTTP(S) scheme, host and port. Explicit paths are supported only
 * when literal (no percent escapes, query, fragment or dot traversal). */
static int source_url(span_t t,const char *base,const char *url){
    if(!url)return 0;
    int http=scheme(url,"http"),https=scheme(url,"https");
    if(eq(t,"'self'"))return web_same_origin(base,url);
    if(eq(t,"*"))return http||https;
    if(eq(t,"data:"))return scheme(url,"data");
    if(eq(t,"https:"))return https;
    if(eq(t,"http:"))return http||https;
    if((!http&&!https)||!t.n||t.n>WEB_URL_MAX||*t.p=='\'')return 0;
    char raw[WEB_URL_MAX+1],absolute[WEB_URL_MAX+16];
    memcpy(raw,t.p,t.n);raw[t.n]=0;
    if(strpbrk(raw,"?#%\\@"))return 0;
    if(strstr(raw,"://")){
        if(!scheme(raw,"http")&&!scheme(raw,"https"))return 0;
        memcpy(absolute,raw,t.n+1);
    }else{
        if(!base||(!scheme(base,"http")&&!scheme(base,"https")))return 0;
        snprintf(absolute,sizeof(absolute),"%s://%s",scheme(base,"https")?"https":"http",raw);
    }
    char *authority=strstr(absolute,"://")+3,*path=strchr(authority,'/');
    if(path&&(strstr(path,"/../")||strstr(path,"/./")||!strcmp(path,"/..")||!strcmp(path,"/.")))return 0;
    /* A wildcard port or subdomain is not passed through curl's URL parser. */
    int wildcard_host=!strncmp(authority,"*.",2);
    if(wildcard_host)memmove(authority,authority+2,strlen(authority+2)+1);
    if(strchr(authority,'*'))return 0;
    CURLU *a=curl_url(),*b=curl_url();char *as=NULL,*bs=NULL,*ah=NULL,*bh=NULL,*ap=NULL,*bp=NULL,*ax=NULL,*bx=NULL;
    int ok=0;
    if(!a||!b||curl_url_set(a,CURLUPART_URL,absolute,CURLU_DISALLOW_USER)||
       curl_url_set(b,CURLUPART_URL,url,CURLU_DISALLOW_USER)||
       curl_url_get(a,CURLUPART_SCHEME,&as,0)||curl_url_get(b,CURLUPART_SCHEME,&bs,0)||
       curl_url_get(a,CURLUPART_HOST,&ah,0)||curl_url_get(b,CURLUPART_HOST,&bh,0)||
       curl_url_get(a,CURLUPART_PORT,&ap,CURLU_DEFAULT_PORT)||curl_url_get(b,CURLUPART_PORT,&bp,CURLU_DEFAULT_PORT)||
       curl_url_get(a,CURLUPART_PATH,&ax,0)||curl_url_get(b,CURLUPART_PATH,&bx,0))goto done;
    if(strcasecmp(as,bs)||strcmp(ap,bp))goto done;
    size_t hn=strlen(ah),bn=strlen(bh),pn=strlen(ax);
    if(wildcard_host){
        if(bn<=hn+1||bh[bn-hn-1]!='.'||strcasecmp(bh+bn-hn,ah))goto done;
    }else if(strcasecmp(ah,bh))goto done;
    if(strcmp(ax,"/")){
        if(strchr(bx,'%'))goto done;
        if(ax[pn-1]=='/'){if(strncmp(ax,bx,pn))goto done;}
        else if(strcmp(ax,bx))goto done;
    }
    ok=1;
done:
    curl_free(as);curl_free(bs);curl_free(ah);curl_free(bh);curl_free(ap);curl_free(bp);curl_free(ax);curl_free(bx);
    if(a)curl_url_cleanup(a);if(b)curl_url_cleanup(b);return ok;
}
static int nonce_valid(span_t t){
    if(!t.n)return 0;
    int padding=0;
    for(size_t i=0;i<t.n;i++){
        unsigned char c=(unsigned char)t.p[i];
        if(c=='='){if(++padding>2)return 0;continue;}
        if(padding || !((c>='a'&&c<='z')||(c>='A'&&c<='Z')||(c>='0'&&c<='9')||c=='+'||c=='/'||c=='-'||c=='_'))return 0;
    }
    return t.n>(size_t)padding;
}
static int allows(span_t list,web_csp_kind_t kind,const char *base,const char *url,
                  const char *nonce,size_t nonce_len,const char *src,size_t n,int dynamic,const char *integrity,size_t il){
    if(!list.p)return 1;
    if(kind==CSP_EVAL)return has(list,"'unsafe-eval'");
    int element=kind==CSP_SCRIPT||kind==CSP_STYLE;
    int strict=kind==CSP_SCRIPT&&has(list,"'strict-dynamic'");
    int hashes=kind!=CSP_STYLE_ATTR||has(list,"'unsafe-hashes'");
    int strong=0,inline_match=0,remote_match=0;
    span_t rest=list,t;
    while((t=token(&rest)).n){
        if(element&&prefix(t,"'nonce-")&&t.n>8&&t.p[t.n-1]=='\''){
            strong=1;
            if(nonce&&nonce_len==t.n-8&&nonce_valid((span_t){t.p+7,t.n-8})&&!memcmp(nonce,t.p+7,nonce_len))inline_match=1;
            continue;
        }
        mbedtls_md_type_t alg;
        if(t.n>9&&t.p[0]=='\''&&t.p[t.n-1]=='\''&&hash_alg((span_t){t.p+1,t.n-2},&alg)){
            strong=1;
            if(!url&&src&&hashes&&digest_matches((span_t){t.p+1,t.n-2},src,n))inline_match=1;
            continue;
        }
        if(url&&!strict&&source_url(t,base,url))remote_match=1;
    }
    if(url)return remote_match||(element&&inline_match)||(strict&&dynamic)||
        (kind==CSP_SCRIPT&&integrity_allowed(list,integrity,il));
    return inline_match||(!strict&&!strong&&has(list,"'unsafe-inline'"));
}
static int allow_policy(const web_csp_t *p,web_csp_kind_t kind,const char *base,
                  const char *url,const char *nonce,size_t nonce_len,const char *source,size_t source_len,int dynamic,const char *integrity,size_t il){
    if(!p||!p->state)return 1;
    if(p->state!=1)return 0;
    span_t all={p->text,strlen(p->text)};
    while(all.n){
        span_t policy=segment(&all,',');
        if(directive(policy,"sandbox").p)return 0;
        if(url&&scheme(base,"https")&&scheme(url,"http")&&
           (directive(policy,"upgrade-insecure-requests").p||directive(policy,"block-all-mixed-content").p))return 0;
        if(!allows(effective(policy,kind),kind,base,url,nonce,nonce_len,source,source_len,dynamic,integrity,il))return 0;
    }
    return 1;
}

int web_csp_allow(const web_csp_t *p,web_csp_kind_t kind,const char *base,const char *url,const char *nonce,size_t nonce_len,const char *source,size_t source_len){
    return allow_policy(p,kind,base,url,nonce,nonce_len,source,source_len,0,NULL,0);
}
int web_csp_allow_script_url(const web_csp_t *p,const char *base,const char *url,const char *nonce,size_t nonce_len,const char *integrity,size_t integrity_len,int dynamic){
    if(!url)return 0;
    return allow_policy(p,CSP_SCRIPT,base,url,nonce,nonce_len,NULL,0,dynamic,integrity,integrity_len);
}
