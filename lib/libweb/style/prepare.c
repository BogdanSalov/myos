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
/* A length of a media feature in pixels; em is the initial font size there. */
static int media_length(const char *s,double *out) {
    char *end;double v=strtod(s,&end);
    if(end==s)return 0;
    if(!strcmp(end,"em")||!strcmp(end,"rem"))v*=16;
    else if(strcmp(end,"px")&&(*end||v!=0))return 0;
    *out=v;return 1;
}
/* -1 is unknown. The feature is lower case and has no spaces. */
static int media_feature(const char *f,int width) {
    static const char *const yes[]={"hover","hover:hover","any-hover:hover","pointer","pointer:fine","any-pointer:fine",
        "prefers-color-scheme:light","prefers-reduced-motion:no-preference","prefers-contrast:no-preference","color","update:fast",
        "display-mode:browser","scripting:enabled","orientation:landscape"};
    static const char *const no[]={"hover:none","any-hover:none","pointer:none","pointer:coarse","any-pointer:coarse",
        "prefers-color-scheme:dark","prefers-reduced-motion","prefers-reduced-motion:reduce","prefers-contrast","prefers-contrast:more",
        "forced-colors","forced-colors:active","orientation:portrait","monochrome","display-mode:standalone"};
    for(size_t i=0;i<sizeof(yes)/sizeof(*yes);i++)if(!strcmp(f,yes[i]))return 1;
    for(size_t i=0;i<sizeof(no)/sizeof(*no);i++)if(!strcmp(f,no[i]))return 0;
    double v;
    if(!strncmp(f,"min-width:",10))return media_length(f+10,&v)?width>=v:-1;
    if(!strncmp(f,"max-width:",10))return media_length(f+10,&v)?width<=v:-1;
    if(!strncmp(f,"width:",6))return media_length(f+6,&v)?width==v:-1;
    if(!strncmp(f,"width>=",7))return media_length(f+7,&v)?width>=v:-1;
    if(!strncmp(f,"width<=",7))return media_length(f+7,&v)?width<=v:-1;
    if(!strncmp(f,"width>",6))return media_length(f+6,&v)?width>v:-1;
    if(!strncmp(f,"width<",6))return media_length(f+6,&v)?width<v:-1;
    /* 40rem<=width<60rem */
    const char *w=strstr(f,"width");
    if(w&&w>f&&w[-1]!='-'){
        char low[32];size_t n=(size_t)(w-f);int strict=w[-1]=='<';
        if(!strict){if(n<2||w[-2]!='<')return -1;n--;}
        n--;if(n>=sizeof(low))return -1;
        memcpy(low,f,n);low[n]=0;
        if(!media_length(low,&v))return -1;
        if(strict?width<=v:width<v)return 0;
        return w[5]?media_feature(w,width):1;
    }
    return -1;
}
static int clause(const char *s,size_t n,int width) {
    size_t i=ws(s,0,n);n=endws(s,i,n);int negate=0,ok=1,any=0;
    while(i<n) {
        i=ws(s,i,n);
        if(i<n && s[i]=='(') {
            char f[96];size_t k=0;
            for(i++;i<n && s[i]!=')';i++) {
                if(s[i]=='('||k==sizeof(f)-1)return 0;
                if(!isspace((unsigned char)s[i]))f[k++]=(char)tolower((unsigned char)s[i]);
            }
            if(i==n)return 0;
            f[k]=0;i++;
            int value=media_feature(f,width);
            if(value<0)return 0;
            if(any)ok=ok||value;else ok=ok&&value;
            any=0;continue;
        }
        size_t a=i;while(i<n && !isspace((unsigned char)s[i]) && s[i]!='(')i++;
        size_t len=i-a;
        if(eq(s+a,len,"not"))negate=!negate;
        else if(eq(s+a,len,"or"))any=1;
        else if(eq(s+a,len,"print")||eq(s+a,len,"speech"))ok=0;
        else if(!eq(s+a,len,"and")&&!eq(s+a,len,"only")&&!eq(s+a,len,"screen")&&!eq(s+a,len,"all"))return 0;
    }
    return negate?!ok:ok;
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
        /* Rules of a layer stay in source order; the order of layers is not kept. */
        if(s[i]=='@'&&n-i>=6&&!strncasecmp(s+i,"@layer",6)){
            size_t q=i+6;while(q<n && s[q]!='{' && s[q]!=';')q++;
            if(q==n)return;
            size_t e=s[q]=='{'?closing(s,q+1,n,'{','}'):q;
            if(s[q]=='{')flatten(b,s+q+1,e-q-1,width,depth+1);
            i=e<n?e+1:n;continue;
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
extern int web_css_keyframe_translation(const char *,size_t,int [2]);
/* Two-endpoint transform keyframes. Other declarations and intermediate
 * offsets are rejected rather than silently reported as animated. */
static int face_name(const char *s,size_t n,char out[64]){
    size_t a=ws(s,0,n);n=endws(s,a,n);
    if(n>a+1&&(s[a]=='"'||s[a]=='\'')&&s[n-1]==s[a]){a++;n--;}
    if(n<=a||n-a>=64)return 0;
    for(size_t i=a;i<n;i++)if(s[i]=='\\'||s[i]=='"'||s[i]=='\''||s[i]==','||(unsigned char)s[i]<32)return 0;
    memcpy(out,s+a,n-a);out[n-a]=0;return 1;
}
static void collect_local_faces(web_cascade_t *c,const char *s,size_t n){
    for(size_t i=0;i<n;){
        if(s[i]=='"'||s[i]=='\''){i=quoted(s,i,n);continue;}
        if(i+1<n&&s[i]=='/'&&s[i+1]=='*'){i=comment(s,i,n);continue;}
        if(s[i]=='{'){size_t e=closing(s,i+1,n,'{','}');i=e<n?e+1:n;continue;}
        if(n-i<10||strncasecmp(s+i,"@font-face",10)){i++;continue;}
        size_t brace=ws(s,i+10,n);if(brace>=n||s[brace]!='{'){i+=10;continue;}
        size_t stop=closing(s,brace+1,n,'{','}');if(stop==n)return;
        char family[64]={0},local[64]={0},remote[1024]={0};
        for(size_t j=brace+1;j<stop;){
            j=ws(s,j,stop);size_t a=j;
            while(j<stop&&s[j]!=':'&&s[j]!=';')j++;
            if(j==stop)break;
            if(s[j]==';'){j++;continue;}
            size_t key=endws(s,a,j)-a,val=ws(s,j+1,stop),end=val;
            while(end<stop&&s[end]!=';'){
                if(s[end]=='"'||s[end]=='\'')end=quoted(s,end,stop);
                else if(s[end]=='('){size_t e=closing(s,end+1,stop,'(',')');end=e<stop?e+1:stop;}
                else end++;
            }
            size_t last=endws(s,val,end);
            if(eq(s+a,key,"font-family"))face_name(s+val,last-val,family);
            else if(eq(s+a,key,"src")&&last-val>=7&&!strncasecmp(s+val,"local(",6)){
                size_t e=closing(s,val+6,last,'(',')');
                if(e<last)face_name(s+val+6,e-val-6,local);
            }else if(eq(s+a,key,"src")&&last-val>=5&&!strncasecmp(s+val,"url(",4)){
                size_t e=closing(s,val+4,last,'(',')'),a=ws(s,val+4,e),z=endws(s,a,e);
                if(z>a+1&&(s[a]=='"'||s[a]=='\'')&&s[z-1]==s[a]){a++;z--;}
                if(e<last&&z>a&&z-a<sizeof(remote)&&!memchr(s+a,'\\',z-a)&&!memchr(s+a,0,z-a)){memcpy(remote,s+a,z-a);remote[z-a]=0;}
            }
            j=end<stop?end+1:stop;
        }
        if(*family&&(*local||*remote)&&c->font_face_count<32){
            char *url=*remote?web_url(c->source_url?c->source_url:c->base,remote):NULL;
            if(url&&!web_same_origin(c->base,url)){free(url);url=NULL;}
            if(*local||url){unsigned k=c->font_face_count++;strcpy(c->font_faces[k].family,family);strcpy(c->font_faces[k].local,local);c->font_faces[k].url=url;}
        }
        i=stop+1;
    }
}
static void collect_keyframes(web_cascade_t *c,const char *s,size_t n){
    for(size_t i=0;i<n;){
        if(s[i]=='"'||s[i]=='\''){i=quoted(s,i,n);continue;}
        if(i+1<n&&s[i]=='/'&&s[i+1]=='*'){i=comment(s,i,n);continue;}
        if(s[i]=='{'){size_t e=closing(s,i+1,n,'{','}');i=e<n?e+1:n;continue;}
        if(n-i<10||strncasecmp(s+i,"@keyframes",10)){i++;continue;}
        size_t key=ws(s,i+10,n),end=key;while(end<n&&namechar((unsigned char)s[end]))end++;
        size_t brace=ws(s,end,n);if(end==key||end-key>=64||brace>=n||s[brace]!='{'){i+=10;continue;}
        size_t stop=closing(s,brace+1,n,'{','}');if(stop==n)return;
        int from[2]={0},to[2]={0},mask=0,valid=1;
        for(size_t j=brace+1;j<stop;){
            j=ws(s,j,stop);if(j==stop)break;
            size_t a=j;while(j<stop&&s[j]!='{')j++;
            if(j==stop){valid=0;break;}
            size_t z=endws(s,a,j),close=closing(s,j+1,stop,'{','}');
            if(close==stop){valid=0;break;}
            int endpoint=eq(s+a,z-a,"from")||eq(s+a,z-a,"0%")?1:eq(s+a,z-a,"to")||eq(s+a,z-a,"100%")?2:0;
            size_t prop=ws(s,j+1,close),colon=prop;while(colon<close&&s[colon]!=':')colon++;
            size_t val=colon<close?ws(s,colon+1,close):close,last=endws(s,val,close);
            if(last>val&&s[last-1]==';')last=endws(s,val,last-1);
            if(!endpoint||!eq(s+prop,endws(s,prop,colon)-prop,"transform")||!web_css_keyframe_translation(s+val,last-val,endpoint==1?from:to)){valid=0;break;}
            mask|=endpoint;j=close+1;
        }
        if(valid&&mask==3){
            unsigned k=0;while(k<c->keyframe_count&&(strlen(c->keyframes[k].name)!=end-key||memcmp(c->keyframes[k].name,s+key,end-key)))k++;
            if(k<32){
                if(k==c->keyframe_count)c->keyframe_count++;
                memcpy(c->keyframes[k].name,s+key,end-key);c->keyframes[k].name[end-key]=0;
                memcpy(c->keyframes[k].from,from,sizeof(from));memcpy(c->keyframes[k].to,to,sizeof(to));
            }
        }
        i=stop+1;
    }
}
/* Evaluate bounded scalar/absolute length arithmetic. Mixed percentages
 * and lengths require containing-block resolution and remain untouched.
 * em is deliberately excluded: its value depends on the styled element. */
typedef struct {double n;int unit;} calc_t;
typedef struct {const char *p,*end;int width;unsigned depth,budget;} math_t;
static void math_ws(math_t *m){while(m->p<m->end&&isspace((unsigned char)*m->p))m->p++;}
static int math_expr(math_t *,calc_t *);
static int math_char(math_t *m,char ch){math_ws(m);if(m->p<m->end&&*m->p==ch){m->p++;return 1;}return 0;}
static int math_name(math_t *m,const char *name){size_t n=strlen(name);if((size_t)(m->end-m->p)>=n&&!strncasecmp(m->p,name,n)){m->p+=n;return 1;}return 0;}
static int finite_value(calc_t v){return v.n>=-1000000&&v.n<=1000000;}
static int math_atom(math_t *m,calc_t *out){
    if(!m->budget||m->depth>=12)return 0;
    m->budget--;math_ws(m);m->depth++;
    int kind=0,ok=0;
    if(math_name(m,"calc("))kind=1;
    else if(math_name(m,"min("))kind=2;
    else if(math_name(m,"max("))kind=3;
    else if(math_name(m,"clamp("))kind=4;
    else if(math_char(m,'('))kind=1;
    if(kind){
        calc_t a,b,c;
        if(!math_expr(m,&a))goto done;
        if(kind==4){
            if(!math_char(m,',')||!math_expr(m,&b)||!math_char(m,',')||!math_expr(m,&c)||a.unit!=b.unit||a.unit!=c.unit)goto done;
            double preferred=b.n<c.n?b.n:c.n;
            if(preferred>a.n)a.n=preferred;
            if(!math_char(m,')'))goto done;
            *out=a;ok=1;goto done;
        }
        if(kind==2||kind==3){
            unsigned count=1;
            while(math_char(m,',')){if(++count>16||!math_expr(m,&b)||a.unit!=b.unit)goto done;if((kind==2&&b.n<a.n)||(kind==3&&b.n>a.n))a=b;}
        }
        if(!math_char(m,')'))goto done;
        *out=a;ok=1;goto done;
    }
    {
        const char *s=m->p;char num[48];size_t n=0;
        if(s<m->end&&(*s=='+'||*s=='-'))num[n++]=*s++;
        unsigned digits=0;
        while(s<m->end&&isdigit((unsigned char)*s)){if(n==47)goto done;num[n++]=*s++;digits++;}
        if(s<m->end&&*s=='.'){if(n==47)goto done;num[n++]=*s++;while(s<m->end&&isdigit((unsigned char)*s)){if(n==47)goto done;num[n++]=*s++;digits++;}}
        if(!digits)goto done;
        num[n]=0;m->p=s;calc_t v={strtod(num,NULL),0};
        if(math_name(m,"px"))v.unit=1;
        else if(math_name(m,"rem")){v.unit=1;v.n*=16;}
        else if(math_name(m,"vw")){v.unit=1;v.n*=m->width/100.0;}
        else if(math_name(m,"pt")){v.unit=1;v.n*=96.0/72.0;}
        else if(math_name(m,"%"))v.unit=2;
        if(!finite_value(v))goto done;
        *out=v;ok=1;
    }
done:m->depth--;return ok;
}
static int math_term(math_t *m,calc_t *out){
    if(!math_atom(m,out))return 0;
    for(;;){
        math_ws(m);if(m->p==m->end||(*m->p!='*'&&*m->p!='/'))return 1;
        char op=*m->p++;calc_t v;if(!math_atom(m,&v))return 0;
        if(op=='*'){if(out->unit&&v.unit)return 0;out->n*=v.n;if(v.unit)out->unit=v.unit;}
        else{if(v.unit||v.n==0)return 0;out->n/=v.n;}
        if(!finite_value(*out))return 0;
    }
}
static int math_expr(math_t *m,calc_t *out){
    if(!math_term(m,out))return 0;
    for(;;){
        math_ws(m);if(m->p==m->end||(*m->p!='+'&&*m->p!='-'))return 1;
        char op=*m->p++;calc_t v;if(!math_term(m,&v)||out->unit!=v.unit)return 0;
        out->n+=op=='+'?v.n:-v.n;if(!finite_value(*out))return 0;
    }
}
static int math_prefix(const char *s,size_t n){
    return (n>=5&&!strncasecmp(s,"calc(",5))||(n>=4&&(!strncasecmp(s,"min(",4)||!strncasecmp(s,"max(",4)))||(n>=6&&!strncasecmp(s,"clamp(",6));
}
static void math_expand(buf_t *b,const char *s,size_t n,int width){
    for(size_t i=0;i<n&&!b->fail;){
        size_t a=i;
        if(s[i]=='"'||s[i]=='\''){i=quoted(s,i,n);add(b,s+a,i-a);continue;}
        if(i+1<n&&s[i]=='/'&&s[i+1]=='*'){i=comment(s,i,n);add(b,s+a,i-a);continue;}
        if(n-i>=4&&!strncasecmp(s+i,"url(",4)){
            size_t e=closing(s,i+4,n,'(',')');i=e<n?e+1:n;add(b,s+a,i-a);continue;
        }
        if((!i||!namechar((unsigned char)s[i-1]))&&math_prefix(s+i,n-i)){
            size_t begin=i;while(begin<n&&s[begin]!='(')begin++;
            size_t e=closing(s,begin+1,n,'(',')');
            if(e<n){
                math_t m={.p=s+i,.end=s+e+1,.width=width,.budget=128};calc_t v;
                if(math_atom(&m,&v)&&m.p==m.end&&finite_value(v)){
                    char result[64];int len=snprintf(result,sizeof(result),"%.5f%s",v.n,v.unit==1?"px":v.unit==2?"%":"");
                    if(len>0&&(size_t)len<sizeof(result)){add(b,result,(size_t)len);i=e+1;continue;}
                }
                add(b,s+i,e+1-i);i=e+1;continue;
            }
        }
        add(b,s+i++,1);
    }
}
/* Scoped variables resolve recursively with cycle detection and fallback. */
static int resolve(const web_css_var_t *scope,buf_t *b,const char *s,size_t n,const web_css_var_t *chain[16],unsigned depth){
    if(depth>=16)return 0;
    for(size_t i=0;i<n&&!b->fail;){
        size_t a=i;
        if(s[i]=='"'||s[i]=='\''){i=quoted(s,i,n);add(b,s+a,i-a);continue;}
        if(i+1<n&&s[i]=='/'&&s[i+1]=='*'){i=comment(s,i,n);add(b," ",1);continue;}
        if(n-i>=4&&!memcmp(s+i,"var(",4)&&(!i||!namechar(s[i-1]))){
            size_t e=closing(s,i+4,n,'(',')');if(e==n)return 0;
            size_t k=ws(s,i+4,e),z=k;while(z<e&&namechar(s[z]))z++;
            size_t tail=ws(s,z,e);if(tail!=e&&s[tail]!=',')return 0;
            const web_css_var_t *v=scope;while(v&&(strlen(v->name)!=z-k||memcmp(v->name,s+k,z-k)))v=v->next;
            int cycle=0;for(unsigned j=0;j<depth;j++)if(chain[j]==v)cycle=1;
            size_t before=b->n;int ok=0;
            if(v&&!cycle){chain[depth]=v;ok=resolve(scope,b,v->value,strlen(v->value),chain,depth+1);}
            if(!ok){if(b->fail)return 0;b->n=before;if(tail==e||!resolve(scope,b,s+tail+1,e-tail-1,chain,depth+1))return 0;}
            i=e+1;continue;
        }
        add(b,s+i++,1);
    }
    return !b->fail;
}
char *web_css_resolve(const web_css_var_t *scope,const char *s,size_t n,int width){
    char expanded[2049];buf_t b={expanded,0,2048,0};const web_css_var_t *chain[16]={0};
    if(!resolve(scope,&b,s,n,chain,0))return NULL;
    char *out=malloc(2049);if(!out)return NULL;buf_t m={out,0,2048,0};math_expand(&m,expanded,b.n,width);
    if(m.fail){free(out);return NULL;}out[m.n]=0;return out;
}
char *web_css_prepare(web_cascade_t *c,const char *s,size_t n,size_t *length) {
    if(!s||n>WEB_CSS_BYTES_MAX)return NULL;
    char *flat=malloc(n+1);
    if(!flat)return NULL;
    buf_t f={flat,0,n,0};flatten(&f,s,n,c->viewport,0);
    if(f.fail){free(flat);return NULL;}
    collect_keyframes(c,flat,f.n);
    collect_local_faces(c,flat,f.n);
    flat[f.n]=0;
    int has_math=0;for(size_t i=0;i<f.n;i++)if(math_prefix(flat+i,f.n-i)){has_math=1;break;}
    if(!has_math){*length=f.n;return flat;}
    char *result=malloc(WEB_CSS_BYTES_MAX+1);if(!result){free(flat);return NULL;}
    buf_t m={result,0,WEB_CSS_BYTES_MAX,0};math_expand(&m,flat,f.n,c->viewport);free(flat);
    if(m.fail){free(result);return NULL;}result[m.n]=0;*length=m.n;return result;
}

char *web_css_math_value(const char *value,int width){
    if(!value||strlen(value)>512)return NULL;
    char *out=malloc(2049);if(!out)return NULL;
    buf_t b={out,0,2048,0};math_expand(&b,value,strlen(value),width);
    if(b.fail){free(out);return NULL;}out[b.n]=0;return out;
}
