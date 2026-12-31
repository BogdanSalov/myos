/* Bounded stylesheet preprocessing: screen width queries and document root
 * custom properties. Full per-element custom property cascade is not here. */
#include "cascade.h"
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <ctype.h>
#include <stdio.h>

static size_t ws(const char *s,size_t i,size_t n) {
    while(i<n && isspace((unsigned char)s[i]))i++;
    return i;
}
static size_t endws(const char *s,size_t a,size_t b) {
    while(b>a && isspace((unsigned char)s[b-1]))b--;
    return b;
}
static int eq(const char *s,size_t n,const char *v){return strlen(v)==n && !strncasecmp(s,v,n);}
static int clause(const char *s,size_t n,int width) {
    size_t i=ws(s,0,n);n=endws(s,i,n);
    if(i==n)return 1;
    if(n-i>=6 && !strncasecmp(s+i,"screen",6))i+=6;
    else if(n-i>=3 && !strncasecmp(s+i,"all",3))i+=3;
    else if(s[i]!='(')return 0;
    for(;;) {
        i=ws(s,i,n);if(i==n)return 1;
        if(n-i>=3 && !strncasecmp(s+i,"and",3))i=ws(s,i+3,n);
        if(i==n || s[i++]!='(')return 0;
        size_t a=ws(s,i,n);i=a;while(i<n && s[i]!=':' && s[i]!=')')i++;
        if(i==n || s[i]!=':')return 0;
        size_t e=endws(s,a,i);
        int min=eq(s+a,e-a,"min-width"),max=eq(s+a,e-a,"max-width"),exact=eq(s+a,e-a,"width");
        if(!min && !max && !exact)return 0;
        i=ws(s,i+1,n);double num=0;unsigned digits=0;
        while(i<n && isdigit((unsigned char)s[i])){if(++digits>5)return 0;num=num*10+s[i++]-'0';}
        if(i<n&&s[i]=='.'){
            i++;double place=0.1;unsigned frac=0;
            while(i<n&&isdigit((unsigned char)s[i])){if(++frac>6)return 0;num+=(s[i++]-'0')*place;place*=0.1;}
            if(!frac)return 0;digits+=frac;
        }
        if(!digits || i+2>n)return 0;
        if(!strncasecmp(s+i,"em",2))num*=16;
        else if(i+3<=n&&!strncasecmp(s+i,"rem",3)){num*=16;i++;}
        else if(strncasecmp(s+i,"px",2))return 0;
        i=ws(s,i+2,n);if(i==n || s[i++]!=')')return 0;
        if((min && width<num)||(max && width>num)||(exact && width!=num))return 0;
    }
}
int web_css_media(const char *s,size_t n,int width) {
    if(!s || n>512)return 0;
    size_t a=0;
    for(size_t i=0;i<=n;i++)if(i==n || s[i]==','){
        if(clause(s+a,i-a,width))return 1;
        a=i+1;
    }
    return 0;
}
typedef struct {char *s;size_t n,cap;int fail;} buf_t;
static void add(buf_t *b,const char *s,size_t n) {
    if(b->fail || n>b->cap-b->n){b->fail=1;return;}
    memcpy(b->s+b->n,s,n);b->n+=n;
}
static size_t quoted(const char *s,size_t i,size_t n) {
    char q=s[i++];
    while(i<n){if(s[i]=='\\' && i+1<n)i+=2;else if(s[i++]==q)break;}
    return i;
}
static size_t comment(const char *s,size_t i,size_t n) {
    i+=2;while(i+1<n && !(s[i]=='*'&&s[i+1]=='/'))i++;
    return i+1<n?i+2:n;
}
static size_t closing(const char *s,size_t i,size_t n,char open,char close) {
    unsigned depth=1;
    for(;i<n;){
        if(s[i]=='"' || s[i]=='\''){i=quoted(s,i,n);continue;}
        if(i+1<n && s[i]=='/' && s[i+1]=='*'){i=comment(s,i,n);continue;}
        if(s[i]==open)depth++;
        if(s[i]==close && !--depth)return i;
        i++;
    }
    return n;
}
/* Simple @supports (property:value), evaluated by the same cascade as CSS.supports. */
static int supports(const char *s,size_t n){
    size_t a=ws(s,0,n);n=endws(s,a,n);
    if(n-a<3||s[a]!='('||s[n-1]!=')')return 0;
    a=ws(s,a+1,n-1);size_t e=a;while(e<n-1&&s[e]!=':')e++;
    if(e>=n-1)return 0;
    size_t key=endws(s,a,e)-a,b=ws(s,e+1,n-1),len=endws(s,b,n-1)-b;
    if(!key||key>63||!len||len>512)return 0;
    char name[64],value[513];memcpy(name,s+a,key);name[key]=0;memcpy(value,s+b,len);value[len]=0;
    return web_css_supports(name,value);
}
/* Expand bounded media and single-declaration supports rules. */
static void flatten(buf_t *b,const char *s,size_t n,int width,unsigned depth) {
    if(depth>8){b->fail=1;return;}
    size_t i=0;
    while(i<n && !b->fail) {
        size_t a=i;
        if(s[i]=='"'||s[i]=='\''){i=quoted(s,i,n);add(b,s+a,i-a);continue;}
        if(i+1<n && s[i]=='/'&&s[i+1]=='*'){i=comment(s,i,n);add(b," ",1);continue;}
        if(s[i]=='{'){
            size_t e=closing(s,i+1,n,'{','}');i=e<n?e+1:n;add(b,s+a,i-a);continue;
        }
        size_t keyword=0;
        if(s[i]=='@'&&n-i>=6&&!strncasecmp(s+i,"@media",6))keyword=6;
        else if(s[i]=='@'&&n-i>=9&&!strncasecmp(s+i,"@supports",9))keyword=9;
        if(keyword && (n-i==keyword||isspace((unsigned char)s[i+keyword])||s[i+keyword]=='(')){
            size_t q=i+keyword;while(q<n && s[q]!='{' && s[q]!=';')q++;
            if(q<n && s[q]=='{'){
                size_t e=closing(s,q+1,n,'{','}');
                if(e==n){b->fail=1;return;}
                if(keyword==6?web_css_media(s+i+keyword,q-i-keyword,width):supports(s+i+keyword,q-i-keyword))flatten(b,s+q+1,e-q-1,width,depth+1);
                i=e+1;continue;
            }
        }
        add(b,s+i++,1);
    }
}
static int namechar(unsigned char c){return isalnum(c)||c=='-'||c=='_';}
static void collect(web_cascade_t *c,const char *s,size_t n) {
    size_t i=0;
    while(i<n){
        i=ws(s,i,n);size_t a=i;
        while(i<n && s[i]!='{' && s[i]!=';'){
            if(s[i]=='"'||s[i]=='\'')i=quoted(s,i,n);
            else if(i+1<n&&s[i]=='/'&&s[i+1]=='*')i=comment(s,i,n);
            else i++;
        }
        if(i==n)break;
        if(s[i]==';'){i++;continue;}
        size_t e=closing(s,i+1,n,'{','}');
        if(e==n)break;
        if(eq(s+a,endws(s,a,i)-a,":root")||eq(s+a,endws(s,a,i)-a,"html")){
            size_t k=i+1;
            while(k<e){
                k=ws(s,k,e);size_t key=k;
                while(k<e&&namechar(s[k]))k++;
                size_t kl=k-key;k=ws(s,k,e);
                if(k<e&&s[k]==':'&&kl>2&&kl<64&&s[key]=='-'&&s[key+1]=='-'){
                    size_t v=ws(s,k+1,e),z=v;
                    while(z<e&&s[z]!=';'){
                        if(s[z]=='"'||s[z]=='\'')z=quoted(s,z,e);
                        else if(s[z]=='('){size_t end=closing(s,z+1,e,'(',')');z=end<e?end+1:e;}
                        else z++;
                    }
                    size_t vl=endws(s,v,z)-v;
                    if(vl && vl<256){
                        unsigned j=0;
                        while(j<c->var_count&&(strlen(c->vars[j].name)!=kl||memcmp(c->vars[j].name,s+key,kl)))j++;
                        if(j<128){if(j==c->var_count)c->var_count++;
                            memcpy(c->vars[j].name,s+key,kl);c->vars[j].name[kl]=0;
                            memcpy(c->vars[j].value,s+v,vl);c->vars[j].value[vl]=0;}
                    }
                    k=z;
                }
                while(k<e&&s[k]!=';')k++;
                if(k<e)k++;
            }
        }
        i=e+1;
    }
}
static void expand(web_cascade_t *c,buf_t *b,const char *s,size_t n,unsigned depth) {
    if(depth>8){b->fail=1;return;}
    for(size_t i=0;i<n && !b->fail;){
        size_t a=i;
        if(s[i]=='"'||s[i]=='\''){i=quoted(s,i,n);add(b,s+a,i-a);continue;}
        if(i+1<n&&s[i]=='/'&&s[i+1]=='*'){i=comment(s,i,n);add(b," ",1);continue;}
        if(n-i>=4 && !memcmp(s+i,"var(",4) && (!i||!namechar(s[i-1]))){
            size_t e=closing(s,i+4,n,'(',')');
            if(e==n){add(b,s+i,n-i);return;}
            size_t k=ws(s,i+4,e),z=k;while(z<e&&namechar(s[z]))z++;
            size_t tail=ws(s,z,e);const char *v=NULL;
            if(tail==e||s[tail]==','){
                for(unsigned j=0;j<c->var_count;j++)if(strlen(c->vars[j].name)==z-k&&!memcmp(c->vars[j].name,s+k,z-k)){v=c->vars[j].value;break;}
            }
            if(v && depth<8)expand(c,b,v,strlen(v),depth+1);
            else if(tail<e&&s[tail]==','&&depth<8)expand(c,b,s+tail+1,e-tail-1,depth+1);
            else add(b,s+i,e+1-i);
            i=e+1;continue;
        }
        add(b,s+i++,1);
    }
}
char *web_css_prepare(web_cascade_t *c,const char *s,size_t n,size_t *length) {
    if(!s||n>WEB_CSS_BYTES_MAX)return NULL;
    char *flat=malloc(n+1);
    if(!flat)return NULL;
    buf_t f={flat,0,n,0};flatten(&f,s,n,c->viewport,0);
    if(f.fail){free(flat);return NULL;}
    collect(c,flat,f.n);
    int has_var=0;
    for(size_t i=0;i+4<=f.n;i++)if(!memcmp(flat+i,"var(",4)){has_var=1;break;}
    if(!has_var){flat[f.n]=0;*length=f.n;return flat;}
    char *out=malloc(WEB_CSS_BYTES_MAX+1);
    if(!out){free(flat);return NULL;}
    buf_t b={out,0,WEB_CSS_BYTES_MAX,0};expand(c,&b,flat,f.n,0);
    free(flat);
    if(f.fail||b.fail){free(out);return NULL;}
    out[b.n]=0;*length=b.n;return out;
}
