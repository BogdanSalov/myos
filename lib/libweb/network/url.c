/* Addresses: joining and taking apart. Interface: loader.h. */
#include "loader.h"
#include <curl/curl.h>
#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

int web_url_is(const char *u,const char *s){size_t n=strlen(s);return u&&!strncasecmp(u,s,n)&&u[n]==':';}
static int special(const char *u){return web_url_is(u,"http")||web_url_is(u,"https")||web_url_is(u,"ws")||web_url_is(u,"wss")||web_url_is(u,"ftp")||web_url_is(u,"file");}
static size_t scheme_length(const char *s){ /* of "name:", 0: relative */
    if(!isalpha((unsigned char)*s))return 0;
    size_t n=1;while(isalnum((unsigned char)s[n])||s[n]=='+'||s[n]=='-'||s[n]=='.')n++;
    return s[n]==':'?n+1:0;
}
/* Spaces at the ends and line breaks inside go away, other bytes that can't be in an address are escaped. */
static char *clean(const char *s,int backslash){
    while((unsigned char)*s<=' '&&*s)s++;
    size_t n=strlen(s);while(n&&(unsigned char)s[n-1]<=' ')n--;
    if(n>WEB_URL_MAX*4)return NULL;
    char *o=malloc(n*3+1);if(!o)return NULL;
    size_t k=0;int path=1;
    for(size_t i=0;i<n;i++){
        unsigned char c=(unsigned char)s[i];if(c=='\n'||c=='\r'||c=='\t')continue;
        if(c=='?'||c=='#')path=0;
        if(c=='\\'&&path&&backslash){o[k++]='/';continue;}
        if(c<=' '||c>=127||c=='"'||c=='<'||c=='>'||(path&&(c=='`'||c=='{'||c=='}'))){snprintf(o+k,4,"%%%02X",c);k+=3;}else o[k++]=(char)c;
    }
    o[k]=0;return o;
}
char *web_url_resolve(const char *base,const char *reference){
    if(!reference)return NULL;
    while(*reference&&(unsigned char)*reference<=' ')reference++;
    size_t own=scheme_length(reference);int sp=own?special(reference):special(base);
    char *r=clean(reference,sp);if(!r)return NULL;
    if(own&&!sp)return r; /* data:, blob:, about:, javascript: */
    if(own){ /* "https:path" is relative to an address of the same scheme, "https:/host" has too few slashes */
        char *p=r+own;size_t n=strspn(p,"/");
        if(n<2&&!web_url_is(r,"file")){
            if(base&&strlen(base)>=own&&!strncasecmp(base,r,own))memmove(r,p,strlen(p)+1);
            else{char *q=malloc(strlen(r)+3);if(!q){free(r);return NULL;}sprintf(q,"%.*s//%s",(int)own,r,p+n);free(r);r=q;}
        }else if(n>2&&!web_url_is(r,"file"))memmove(p+2,p+n,strlen(p+n)+1);
    }else if(!base){free(r);return NULL;}
    else if(!sp){ /* only a fragment can be added to those */
        if(*r!='#'){free(r);return NULL;}
        size_t n=strcspn(base,"#");char *q=malloc(n+strlen(r)+1);if(q){memcpy(q,base,n);strcpy(q+n,r);}free(r);return q;
    }
    CURLU *u=curl_url();char *v=NULL,*o=NULL;
    if(u){
        unsigned f=CURLU_NON_SUPPORT_SCHEME|CURLU_ALLOW_SPACE;
        int ok=1;if(!scheme_length(r)||(own&&!scheme_length(r)))ok=!curl_url_set(u,CURLUPART_URL,base,f);
        if(ok&&*r)ok=!curl_url_set(u,CURLUPART_URL,r,f);
        if(ok&&!*r)curl_url_set(u,CURLUPART_FRAGMENT,NULL,0);
        char *host=NULL;if(ok&&!curl_url_get(u,CURLUPART_HOST,&host,0)){for(char *p=host;*p;p++)if(isupper((unsigned char)*p)){for(p=host;*p;p++)*p=(char)tolower((unsigned char)*p);curl_url_set(u,CURLUPART_HOST,host,0);break;}curl_free(host);}
        if(ok&&!curl_url_get(u,CURLUPART_URL,&v,CURLU_NO_DEFAULT_PORT)&&strlen(v)<=WEB_URL_MAX)o=strdup(v);
        /* an empty ? or # is kept by curl only from version 8.8 on */
        curl_free(v);curl_url_cleanup(u);
    }
    free(r);return o;
}
int web_url_split(const char *s,web_url_parts_t *o){
    memset(o,0,sizeof(*o));size_t n=s?scheme_length(s):0;if(!n)return -1;
    o->href=strdup(s);o->protocol=strndup(s,n);for(char *p=o->protocol;p&&*p;p++)*p=(char)tolower((unsigned char)*p);
    const char *hash=strchr(s,'#'),*end=hash?hash:s+strlen(s),*q=memchr(s,'?',(size_t)(end-s)),*path_end=q?q:end,*at=s+n;
    o->hash=strdup(hash&&hash[1]?hash:"");o->search=strndup(q?q:"",q&&end-q>1?(size_t)(end-q):0);
    if(!strncmp(at,"//",2)){
        at+=2;const char *stop=at;while(stop<path_end&&*stop!='/')stop++;
        const char *user=NULL;for(const char *p=at;p<stop;p++)if(*p=='@')user=p;
        if(user){const char *c=memchr(at,':',(size_t)(user-at));o->username=strndup(at,(size_t)((c?c:user)-at));o->password=c?strndup(c+1,(size_t)(user-c-1)):NULL;at=user+1;}
        const char *port=NULL;for(const char *p=stop;p-->at;){if(*p==']')break;if(*p==':'){port=p;break;}}
        o->host=strndup(at,(size_t)(stop-at));o->hostname=strndup(at,(size_t)((port?port:stop)-at));o->port=port?strndup(port+1,(size_t)(stop-port-1)):NULL;at=stop;
    }
    o->pathname=at<path_end?strndup(at,(size_t)(path_end-at)):strdup(special(s)?"/":"");
    if(!o->username)o->username=strdup("");
    if(!o->password)o->password=strdup("");
    if(!o->port)o->port=strdup("");
    if(!o->host)o->host=strdup("");
    if(!o->hostname)o->hostname=strdup("");
    if(special(s)&&!web_url_is(s,"file")){if(asprintf(&o->origin,"%s//%s",o->protocol,o->host)<0)o->origin=NULL;}
    else if(web_url_is(s,"blob")){web_url_parts_t in;if(!web_url_split(s+5,&in)){o->origin=in.origin;in.origin=NULL;web_url_parts_free(&in);}}
    if(!o->origin)o->origin=strdup("null");
    return 0;
}
void web_url_parts_free(web_url_parts_t *o){char **v=(char **)o;for(size_t i=0;i<sizeof(*o)/sizeof(char *);i++)free(v[i]);memset(o,0,sizeof(*o));}
int web_url_same_origin(const char *a,const char *b){
    web_url_parts_t x={0},y={0};int ok=!web_url_split(a,&x)&&!web_url_split(b,&y)&&x.origin&&y.origin&&strcmp(x.origin,"null")&&!strcmp(x.origin,y.origin);
    web_url_parts_free(&x);web_url_parts_free(&y);return ok;
}
/* The last two names of a host, three under suffixes such as co.uk: there is no list of public suffixes here. */
static const char *site(const char *h){
    size_t n=strlen(h);if(!n||isdigit((unsigned char)h[n-1])||h[0]=='[')return h;
    const char *dot[3]={h,h,h};int k=0;
    for(const char *p=h+n;p-->h&&k<3;)if(*p=='.')dot[k++]=p+1;
    if(k<2)return h;
    size_t last=strlen(dot[0]),second=(size_t)(dot[0]-dot[1]-1);
    static const char *const shared[]={"co","com","org","net","gov","edu","ac","or","ne","go","github","gitlab","pages","web","blogspot"};
    for(size_t i=0;i<sizeof(shared)/sizeof(*shared);i++)if(strlen(shared[i])==second&&!strncasecmp(dot[1],shared[i],second)&&(last==2||i>=10)&&!(i>=10&&i<12&&last==3))return k>2?dot[2]:h;
    return dot[1];
}
int web_url_same_site(const char *a,const char *b){
    web_url_parts_t x={0},y={0};int ok=!web_url_split(a,&x)&&!web_url_split(b,&y)&&*x.hostname&&*y.hostname&&!strcasecmp(site(x.hostname),site(y.hostname));
    web_url_parts_free(&x);web_url_parts_free(&y);return ok;
}
