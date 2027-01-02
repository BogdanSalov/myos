/* Fields for dates and times: what their values mean, and editing them part
 * by part (day, month, hour...), as the language of the browser writes them.
 * Interface: page.h. */
#include "page.h"
#include <ctype.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <time.h>

enum { YEAR, MONTH, DAY, HOUR, MINUTE, SECOND, WEEK, NOON, PARTS }; /* NOON: 0 AM, 1 PM; HOUR is then 1..12 */
#define MOST 8640000000000000.0 /* where the dates of JavaScript end */

/* ---- values ---- */
static double days(int y,int m,int d){ /* since 1970 */
    y-=m<3;int era=(y>=0?y:y-399)/400,of=y-era*400,day=(153*(m+(m>2?-3:9))+2)/5+d-1;
    return era*146097.0+of*365+of/4-of/100+day-719468;
}
static void civil(double n,int *y,int *m,int *d){
    double z=n+719468,era=floor(z/146097);int of=(int)(z-era*146097),yoe=(of-of/1460+of/36524-of/146096)/365,doy=of-(365*yoe+yoe/4-yoe/100),mp=(5*doy+2)/153;
    *d=doy-(153*mp+2)/5+1;*m=mp+(mp<10?3:-9);*y=(int)(yoe+era*400)+(*m<3);
}
static int month_days(int y,int m){static const int n[]={31,28,31,30,31,30,31,31,30,31,30,31};return m==2&&((y%4==0&&y%100)||y%400==0)?29:n[m-1];}
static double week_day(int y,int w){double d=days(y,1,4);int of=(int)fmod(fmod(d+3,7)+7,7);return d-of+(w-1)*7;} /* the Monday */
static int weeks(int y){return (int)((week_day(y+1,1)-week_day(y,1))/7);}
static int digits(const char **s,int least,int most){ /* -1: there are not enough */
    int v=0,n=0;while(isdigit((unsigned char)**s)&&n<most){v=v*10+*(*s)++-'0';n++;}
    return n<least||isdigit((unsigned char)**s)?-1:v;
}
static int time_of(const char **s,double *ms){
    int h=digits(s,2,2),m,sec=0,part=0;if(h<0||h>23||*(*s)++!=':')return 0;
    if((m=digits(s,2,2))<0||m>59)return 0;
    if(**s==':'){(*s)++;if((sec=digits(s,2,2))<0||sec>59)return 0;if(**s=='.'){const char *a=++*s;if((part=digits(s,1,3))<0)return 0;for(long n=*s-a;n<3;n++)part*=10;}}
    *ms=((h*60+m)*60.0+sec)*1000+part;return 1;
}
double web_date_read(int kind,const char *s){
    double r=0,t=0;int y,m,d;if(!s||!*s)return NAN;
    if(kind==WEB_DATE_TIME)return time_of(&s,&r)&&!*s?r:NAN;
    if((y=digits(&s,4,6))<1||*s++!='-')return NAN;
    if(kind==WEB_DATE_WEEK){if(*s++!='W'||(m=digits(&s,2,2))<1||m>weeks(y)||*s)return NAN;r=week_day(y,m)*864e5;return r<=MOST?r:NAN;}
    if((m=digits(&s,2,2))<1||m>12)return NAN;
    if(kind==WEB_DATE_MONTH)return *s||days(y,m,1)*864e5>MOST?NAN:(y-1970)*12.0+m-1;
    if(*s++!='-'||(d=digits(&s,2,2))<1||d>month_days(y,m))return NAN;
    r=days(y,m,d)*864e5;if(kind==WEB_DATE_LOCAL){if((*s!='T'&&*s!=' ')||!time_of((s++,&s),&t))return NAN;r+=t;}
    return *s||r>MOST?NAN:r;
}
static int print_time(char *o,size_t n,double ms){
    int t=(int)ms,k=snprintf(o,n,"%02d:%02d",t/3600000,t/60000%60);if(t%60000)k+=snprintf(o+k,n-(size_t)k,":%02d",t/1000%60);
    if(t%1000){k+=snprintf(o+k,n-(size_t)k,".%03d",t%1000);while(o[k-1]=='0')o[--k]=0;}
    return k;
}
char *web_date_write(int kind,double v){ /* "": there is no such date */
    char b[64]="";int y,m,d;if(!isfinite(v))return strdup("");
    if(kind==WEB_DATE_TIME){v=fmod(fmod(floor(v),864e5)+864e5,864e5);print_time(b,sizeof(b),v);return strdup(b);}
    if(kind==WEB_DATE_MONTH){double q=floor(v/12);y=(int)q+1970;m=(int)(v-q*12)+1;if(y>=1&&v<=3285488)snprintf(b,sizeof(b),"%04d-%02d",y,m);return strdup(b);}
    if(v>MOST||v<-62135596800000.0)return strdup("");
    double day=floor(v/864e5);civil(day,&y,&m,&d);
    if(kind==WEB_DATE_WEEK){int w=(int)fmod(fmod(day+3,7)+7,7);civil(day-w+3,&y,&m,&d);snprintf(b,sizeof(b),"%04d-W%02d",y,(int)((day-w-week_day(y,1))/7)+1);}
    else{int k=snprintf(b,sizeof(b),"%04d-%02d-%02d",y,m,d);if(kind==WEB_DATE_LOCAL){b[k++]='T';print_time(b+k,sizeof(b)-(size_t)k,v-day*864e5);}}
    return strdup(b);
}
double web_date_unit(int kind){return kind==WEB_DATE_DATE?864e5:kind==WEB_DATE_WEEK?6048e5:kind==WEB_DATE_MONTH?1:1000;} /* of the attribute `step` */

/* ---- what is shown ---- */
static const char *const month_names[]={"January","February","March","April","May","June","July","August","September","October","November","December"};
static int language(web_page_t *p){const char *l=p->engine->languages;return !l||(!strncasecmp(l,"en",2)&&strncasecmp(l,"en-GB",5))?0:!strncasecmp(l,"uk",2)?1:2;} /* 0: as in America */
static void fill(int *v,int kind,const char *text,int us){ /* the parts of a value */
    double t=web_date_read(kind,text);for(int i=0;i<PARTS;i++)v[i]=-1;
    if(isnan(t))return;
    if(kind==WEB_DATE_MONTH){v[YEAR]=(int)floor(t/12)+1970;v[MONTH]=(int)(t-floor(t/12)*12)+1;return;}
    double day=floor(t/864e5);int ms=(int)(t-day*864e5);
    if(kind==WEB_DATE_WEEK){v[YEAR]=atoi(text);v[WEEK]=atoi(strchr(text,'W')+1);return;}
    if(kind!=WEB_DATE_TIME)civil(day,&v[YEAR],&v[MONTH],&v[DAY]);
    if(kind!=WEB_DATE_DATE){int h=ms/3600000;v[MINUTE]=ms/60000%60;v[SECOND]=ms/1000%60;v[NOON]=h>=12;v[HOUR]=us?(h+11)%12+1:h;}
}
static const char *format(web_page_t *p,web_node_t *n,int kind,const int *v,char *room){ /* "%" and the number of a part */
    int l=language(p),seconds=v[SECOND]>0;char *step=web_attr(n,"step");if(step){double s=atof(step)/60;if(s>0&&s!=floor(s))seconds=1;free(step);}
    static const char *const dates[]={"%1/%2/%0","%2.%1.%0","%2.%1.%0"},*const months[]={"%1 %0","%1.%0","%1.%0"},*const in_weeks[]={"Week %6, %0","\u0422\u0438\u0436\u0434. %6, %0","W%6 %0"};
    if(kind==WEB_DATE_MONTH)return months[l];
    if(kind==WEB_DATE_WEEK)return in_weeks[l];
    snprintf(room,64,"%s%s%s%s%s",kind==WEB_DATE_TIME?"":dates[l],kind==WEB_DATE_LOCAL?", ":"",kind==WEB_DATE_DATE?"":"%3:%4",kind!=WEB_DATE_DATE&&seconds?":%5":"",kind!=WEB_DATE_DATE&&!l?" %7":"");return room;
}
static int *parts(web_page_t *p,web_node_t *n,int *room){ /* those being edited or those of the value */
    web_field_t *f=web_extra_of(n)?web_extra_of(n)->field:NULL;if(f&&f->parts)return f->parts;
    char *v=web_field_value(n);fill(room,web_date_kind(n),v?v:"",!language(p));free(v);return room;
}
char *web_date_shown(web_page_t *p,web_node_t *n){ /* \1 before and after each part: a pixel of room */
    int room[PARTS],*v=parts(p,n,room),kind=web_date_kind(n),l=language(p);char form[64],*o=NULL;size_t size=0;FILE *f=open_memstream(&o,&size);if(!f)return NULL;
    static const char *const empty[2][PARTS]={{"yyyy","mm","dd","--","--","--","--","--"},{"\u0440\u0440\u0440\u0440","\u043c\u043c","\u0434\u0434","--","--","--","--","--"}};
    for(const char *c=format(p,n,kind,v,form);*c;c++){
        if(*c!='%'){fputc(*c,f);continue;}
        int k=*++c-'0',x=v[k];fputc(1,f);
        if(x<0)fputs(k==MONTH&&kind==WEB_DATE_MONTH&&!l?"---------":k==YEAR&&kind!=WEB_DATE_DATE&&kind!=WEB_DATE_LOCAL?"----":empty[l==1][k],f);
        else if(k==NOON)fputs(x?"PM":"AM",f);
        else if(k==MONTH&&kind==WEB_DATE_MONTH&&!l)fputs(month_names[x-1],f);
        else fprintf(f,k==YEAR?"%04d":"%02d",x);
        fputc(1,f);
    }
    fclose(f);return o;
}
/* ---- editing ---- */
static int order(web_page_t *p,web_node_t *n,const int *v,int *o){char form[64];int k=0;for(const char *c=format(p,n,web_date_kind(n),v,form);*c;c++)if(*c=='%')o[k++]=*++c-'0';return k;}
static void limits(int k,int us,int *lo,int *hi){static const int a[]={1,1,1,0,0,0,1,0},z[]={275760,12,31,23,59,59,53,1};*lo=a[k];*hi=z[k];if(k==HOUR&&us){*lo=1;*hi=12;}}
static void store(web_page_t *p,web_node_t *n){ /* a whole date becomes the value */
    web_field_t *f=web_field(n);int kind=web_date_kind(n),us=!language(p),o[PARTS];if(!f||!f->parts)return;
    int *v=f->parts,many=order(p,n,v,o),whole=1;for(int i=0;i<many;i++)if(v[o[i]]<0)whole=0;
    char b[64]="";int h=us?v[HOUR]%12+(v[NOON]>0?12:0):v[HOUR];
    if(whole){
        int k=0;if(kind==WEB_DATE_DATE||kind==WEB_DATE_LOCAL)k=snprintf(b,sizeof(b),"%04d-%02d-%02d%s",v[YEAR],v[MONTH],v[DAY],kind==WEB_DATE_LOCAL?"T":"");
        if(kind==WEB_DATE_MONTH)snprintf(b,sizeof(b),"%04d-%02d",v[YEAR],v[MONTH]);
        if(kind==WEB_DATE_WEEK)snprintf(b,sizeof(b),"%04d-W%02d",v[YEAR],v[WEEK]);
        if(kind==WEB_DATE_TIME||kind==WEB_DATE_LOCAL)print_time(b+k,sizeof(b)-(size_t)k,((h*60+v[MINUTE])*60.0+(v[SECOND]>0?v[SECOND]:0))*1000);
        if(isnan(web_date_read(kind,b)))*b=0;
    }
    char *was=web_field_value(n);web_page_dirty(p,WEB_DIRTY_BOXES|WEB_DIRTY_CONTROLS);
    if(!was||strcmp(was,b)){free(f->value);f->value=strdup(b);web_event(p,n,"input",WEB_EVENT_BUBBLES);if(web_connected(p,n))web_event(p,n,"change",WEB_EVENT_BUBBLES);}
    free(was);
}
static int *edited(web_page_t *p,web_node_t *n){
    web_field_t *f=web_field(n);if(!f)return NULL;
    if(!f->parts){int room[PARTS];parts(p,n,room);f->parts=malloc(sizeof(room));if(f->parts)memcpy(f->parts,room,sizeof(room));}
    return f->parts;
}
static void step(web_page_t *p,web_node_t *n,int k,int by){
    int *v=edited(p,n),lo,hi;if(!v)return;
    limits(k,!language(p),&lo,&hi);
    if(v[k]<0){v[k]=by>0?lo:hi;if(k==YEAR){time_t t=time(NULL);struct tm m;v[k]=localtime_r(&t,&m)?m.tm_year+1900:2000;}}
    else{v[k]+=by;if(v[k]>hi)v[k]=lo;if(v[k]<lo)v[k]=hi;}
    store(p,n);
}
int web_date_key(web_page_t *p,web_node_t *n,const web_input_event_t *e){
    const char *k=e->key;web_field_t *f=web_field(n);int room[PARTS],o[PARTS];if(!f)return 0;
    int many=order(p,n,parts(p,n,room),o),at=f->part<many?f->part:many-1,part=o[at],lock=web_has(n,"readonly"),c=(unsigned char)e->text[0];
    if(!strcmp(k,"ArrowLeft")||!strcmp(k,"ArrowRight")){at+=k[5]=='L'?-1:1;if(at>=0&&at<many)f->part=(uint8_t)at;f->typed=0;web_page_dirty(p,WEB_DIRTY_PAINT);return 1;}
    if(!strcmp(k,"Enter")){web_node_t *form=web_form_of(p,n);if(form)web_form_submit(p,form,NULL,2);return 1;}
    if((!strcmp(k,"ArrowDown")&&e->mods&WEB_MOD_ALT)||!strcmp(k," ")||!strcmp(k,"F4")){web_date_pick(p,n);return 1;}
    if(!strcmp(k,"ArrowUp")||!strcmp(k,"ArrowDown")){f->typed=0;if(!lock)step(p,n,part,k[5]=='U'?1:-1);return 1;}
    if(!strcmp(k,"Backspace")||!strcmp(k,"Delete")){int *v=lock?NULL:edited(p,n);f->typed=0;if(v){v[part]=-1;store(p,n);}return 1;}
    if(!c||c<' '||e->mods&(WEB_MOD_CTRL|WEB_MOD_META|WEB_MOD_ALT))return 0;
    int *v=lock?NULL:edited(p,n);if(!v)return 1;
    if(part==NOON){if(tolower(c)=='a'||tolower(c)=='p'){v[NOON]=tolower(c)=='p';store(p,n);}return 1;}
    if(!isdigit(c)){if(strchr("/.:-, ",c)&&f->typed&&at+1<many){f->part++;f->typed=0;web_page_dirty(p,WEB_DIRTY_PAINT);}return 1;}
    int lo,hi,x=c-'0',us=!language(p);limits(part,us,&lo,&hi);int width=part==YEAR?6:2;if(f->typed&&v[part]>0)x+=v[part]*10;
    if(x>hi){x=c-'0';f->typed=0;}
    f->typed++;v[part]=x;
    int full=f->typed>=width||(part!=YEAR&&x*10>hi);if(x<lo){if(full)v[part]=lo;else{web_page_dirty(p,WEB_DIRTY_BOXES|WEB_DIRTY_CONTROLS);return 1;}}
    if(full){f->typed=0;if(at+1<many)f->part++;}
    store(p,n);return 1;
}
void web_date_focus(web_page_t *p,web_node_t *n,int back){web_field_t *f=web_field(n);int room[PARTS],o[PARTS];if(f){f->typed=0;f->part=back?(uint8_t)(order(p,n,parts(p,n,room),o)-1):0;}}
void web_date_mouse(web_page_t *p,web_node_t *n,const web_box_t *b,float x){
    web_field_t *f=web_field(n);if(!f||!b->text)return;
    if(x>=b->w-b->border[1]-b->padding[1]-web_date_button(n,b->style)){web_date_pick(p,n);return;}
    float at=x-content_x(b);int part=0,seen=0;const char *c=b->text;f->typed=0;
    for(;*c&&web_date_width(p->fonts,b->style,b->text,(uint32_t)(c-b->text))<=at;c++)if(*c==1&&++seen%2)part=seen/2;
    f->part=(uint8_t)part;web_page_dirty(p,WEB_DIRTY_PAINT);
}
/* ---- the calendar of the program ---- */
typedef struct { web_page_t *p; web_node_t *n; } about_t;
static void picked(void *ctx,int ok,const char *text){
    about_t *a=ctx;web_page_t *p=a->p;web_node_t *n=a->n;free(a);
    if(!ok||!text||!web_page_alive(p)||!p->document||!web_connected(p,n)||web_field_disabled(n))return;
    int kind=web_date_kind(n);web_field_t *f=web_field(n);double t=web_date_read(WEB_DATE_DATE,text);char *o=NULL,*was=web_field_value(n);if(!f||!kind||!was){free(was);return;}
    if(isnan(t))o=strdup("");
    else if(kind==WEB_DATE_MONTH){int y,m,d;civil(t/864e5,&y,&m,&d);o=web_date_write(kind,(y-1970)*12.0+m-1);}
    else if(kind==WEB_DATE_LOCAL){
        double now=web_date_read(kind,was),of=now-floor(now/864e5)*864e5;if(isnan(now)){time_t q=time(NULL);struct tm m;of=localtime_r(&q,&m)?(m.tm_hour*60+m.tm_min)*6e4:0;}
        o=web_date_write(kind,t+of);
    }else o=web_date_write(kind,t);
    if(o&&strcmp(o,was)){web_field_set(p,n,o);web_event(p,n,"input",WEB_EVENT_BUBBLES);if(web_connected(p,n))web_event(p,n,"change",WEB_EVENT_BUBBLES);}
    else if(o){free(f->parts);f->parts=NULL;web_page_dirty(p,WEB_DIRTY_BOXES|WEB_DIRTY_CONTROLS);}
    free(o);free(was);
}
static char *day_of(int kind,const char *v){ /* a value as a date */
    double t=web_date_read(kind,v);if(isnan(t))return strdup("");
    return web_date_write(WEB_DATE_DATE,kind==WEB_DATE_MONTH?days((int)floor(t/12)+1970,(int)(t-floor(t/12)*12)+1,1)*864e5:t);
}
void web_date_pick(web_page_t *p,web_node_t *n){
    int kind=web_date_kind(n);if(!kind||kind==WEB_DATE_TIME||web_field_disabled(n)||web_has(n,"readonly"))return;
    web_request_t r={.kind=WEB_ASK_DATE};char *v=web_field_value(n),*lo=web_attr(n,"min"),*hi=web_attr(n,"max"),*a=day_of(kind,lo),*z=day_of(kind,hi);about_t *about=malloc(sizeof(*about));
    r.value=day_of(kind,v);if(asprintf(&r.text,"%s\n%s\n%s",kind==WEB_DATE_MONTH?"month":kind==WEB_DATE_WEEK?"week":"date",a?a:"",z?z:"")<0)r.text=NULL;
    if(about&&r.text){*about=(about_t){p,n};web_field_window(p,n,&r);web_view_ask(p->view,&r,picked,about);}else free(about);
    free(r.text);free(r.value);free(v);free(lo);free(hi);free(a);free(z);
}
