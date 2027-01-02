/* What IndexedDB and the Cache API keep: for each origin one file with
 * numbered tables of sorted keys, shared by all tabs and workers. Objects,
 * indexes and requests are js/db.js. Interface: core.h.
 *
 * Keys are bytes that compare like the keys of IndexedDB. All keys are in
 * memory, big values stay in the file. The file is a log: records, then a
 * commit record with their checksum; what has no commit is cut off. */
#include "core.h"
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <unistd.h>
#include <zlib.h>

#define FN(name) static WEB_FN(name)
#define BIG 2048u /* bytes of a value that stays in the file */
#define MOST_BYTES ((uint64_t)1<<30)
enum { PUT=1, DELETE, DROP, COMMIT };
typedef struct { uint8_t *key,*data; uint32_t key_size,size; uint64_t at; } row_t; /* data NULL: in the file at `at` */
typedef struct { uint32_t id; row_t *v; size_t count,capacity; } table_t;
typedef struct undo { struct undo *next; uint32_t table; row_t row; int had; } undo_t;
typedef struct tx { struct tx *next; web_script_t *s; uint32_t id; int granted; struct { uint32_t id; int alone; } *locks; size_t lock_count; undo_t *undo; uint8_t *log; size_t log_size,log_capacity; } tx_t;
typedef struct link { struct link *next; web_script_t *s; uint32_t id,base; } link_t; /* an open connection */
struct web_db { struct web_db *next; char *origin,*path; int fd; uint64_t size,live; table_t *v; size_t count,capacity; tx_t *txs; link_t *links; uint32_t last; };

/* ---- tables ---- */
static table_t *table_of(struct web_db *d,uint32_t id,int make){
    for(size_t i=0;i<d->count;i++)if(d->v[i].id==id)return &d->v[i];
    if(!make||WEB_GROW(d->v,d->capacity,d->count+1))return NULL;
    d->v[d->count]=(table_t){.id=id};if(id>d->last&&id<0x80000000u)d->last=id;return &d->v[d->count++];
}
static int compare(const row_t *r,const uint8_t *k,size_t n){int c=memcmp(r->key,k,r->key_size<n?r->key_size:n);return c?c:r->key_size<n?-1:r->key_size>n;}
static size_t place(const table_t *t,const uint8_t *k,size_t n){size_t a=0,b=t->count;while(a<b){size_t m=(a+b)/2;if(compare(&t->v[m],k,n)<0)a=m+1;else b=m;}return a;} /* the first that isn't smaller */
static uint64_t cost(const row_t *r){return 17u+r->key_size+r->size;}
static void row_free(row_t *r){free(r->key);free(r->data);}
static int row_set(struct web_db *d,uint32_t id,row_t r,row_t *old){ /* takes r; old: what was there, else it is freed; 1: something was */
    table_t *t=table_of(d,id,1);if(!t){row_free(&r);return 0;}
    size_t i=place(t,r.key,r.key_size);d->live+=cost(&r);
    if(i<t->count&&!compare(&t->v[i],r.key,r.key_size)){d->live-=cost(&t->v[i]);if(old)*old=t->v[i];else row_free(&t->v[i]);t->v[i]=r;return 1;}
    if(WEB_GROW(t->v,t->capacity,t->count+1)){row_free(&r);return 0;}
    memmove(t->v+i+1,t->v+i,(t->count-i)*sizeof(row_t));t->v[i]=r;t->count++;return 0;
}
static int row_take(struct web_db *d,uint32_t id,const uint8_t *k,size_t n,row_t *old){
    table_t *t=table_of(d,id,0);size_t i=t?place(t,k,n):0;if(!t||i>=t->count||compare(&t->v[i],k,n))return 0;
    *old=t->v[i];d->live-=cost(old);memmove(t->v+i,t->v+i+1,(--t->count-i)*sizeof(row_t));return 1;
}
/* ---- the file ---- */
static void record(uint8_t h[17],int op,uint32_t table,uint32_t k,uint32_t n){memset(h,0,17);h[0]=(uint8_t)op;memcpy(h+1,&table,4);memcpy(h+5,&k,4);memcpy(h+9,&n,4);}
static int get(int fd,uint64_t at,void *b,size_t n){for(size_t k=0;k<n;){ssize_t r=pread(fd,(char *)b+k,n-k,(off_t)(at+k));if(r<1)return 1;k+=(size_t)r;}return 0;}
static int put(int fd,uint64_t at,const void *b,size_t n){for(size_t k=0;k<n;){ssize_t r=pwrite(fd,(const char *)b+k,n-k,(off_t)(at+k));if(r<1)return 1;k+=(size_t)r;}return 0;}
static void apply(struct web_db *d,const uint8_t *b,size_t n,uint64_t at){ /* the records of one commit */
    for(size_t i=0;i+17<=n;){
        uint32_t t,k,z;memcpy(&t,b+i+1,4);memcpy(&k,b+i+5,4);memcpy(&z,b+i+9,4);const uint8_t *key=b+i+17;row_t r={0},old;
        if(b[i]==PUT&&(r.key=malloc(k+1u))){memcpy(r.key,key,k);r.key_size=k;r.size=z;r.at=at+i+17+k;if(z<BIG&&(r.data=malloc(z+1u)))memcpy(r.data,key+k,z);row_set(d,t,r,NULL);}
        else if(b[i]==DELETE&&row_take(d,t,key,k,&old))row_free(&old);
        else if(b[i]==DROP){table_t *o=table_of(d,t,0);if(o){for(size_t j=0;j<o->count;j++){d->live-=cost(&o->v[j]);row_free(&o->v[j]);}free(o->v);*o=d->v[--d->count];}}
        i+=17u+k+z;
    }
}
static void load(struct web_db *d){
    struct stat st;if(fstat(d->fd,&st))return;
    uint64_t at=0,start=0;uint8_t *b=NULL;size_t used=0,cap=0;
    while(at+17<=(uint64_t)st.st_size){
        uint8_t h[17];uint32_t k,z;if(get(d->fd,at,h,17))break;
        memcpy(&k,h+5,4);memcpy(&z,h+9,4);if(h[0]<PUT||h[0]>COMMIT||(h[0]!=COMMIT&&(uint64_t)k+z>(uint64_t)st.st_size-at-17))break;
        if(h[0]==COMMIT){if(crc32(0,b,(uInt)used)!=z)break;apply(d,b,used,start);used=0;at+=17;start=d->size=at;continue;}
        size_t n=17u+(size_t)k+z;if(WEB_GROW(b,cap,used+n)||get(d->fd,at,b+used,n))break;
        used+=n;at+=n;
    }
    free(b);if((uint64_t)st.st_size>d->size&&ftruncate(d->fd,(off_t)d->size)){}
}
static int row_data(struct web_db *d,const row_t *r,uint8_t *b){if(r->data){memcpy(b,r->data,r->size);return 0;}return d->fd<0||get(d->fd,r->at,b,r->size);}
static int commit(struct web_db *d,uint8_t *b,size_t n){ /* 0: it is on the disk */
    if(!n||d->fd<0)return 0;
    uint8_t h[17];record(h,COMMIT,0,0,0);uint32_t c=(uint32_t)crc32(0,b,(uInt)n);memcpy(h+9,&c,4);
    if(put(d->fd,d->size,b,n)||put(d->fd,d->size+n,h,17)){if(ftruncate(d->fd,(off_t)d->size)){}return 1;}
    for(size_t i=0;i+17<=n;){ /* big values leave the memory */
        uint32_t t,k,z;memcpy(&t,b+i+1,4);memcpy(&k,b+i+5,4);memcpy(&z,b+i+9,4);
        if(b[i]==PUT&&z>=BIG){table_t *o=table_of(d,t,0);size_t j=o?place(o,b+i+17,k):0;if(o&&j<o->count&&!compare(&o->v[j],b+i+17,k)&&o->v[j].size==z){free(o->v[j].data);o->v[j].data=NULL;o->v[j].at=d->size+i+17+k;}}
        i+=17u+k+z;
    }
    d->size+=n+17;return 0;
}
static void pack(struct web_db *d){ /* a new file without what was overwritten takes the place of the old one */
    if(!d->path||d->fd<0||d->size<(1u<<20)||d->size<d->live*2)return;
    char *t=NULL;if(asprintf(&t,"%s.new",d->path)<0)return;
    int fd=open(t,O_RDWR|O_CREAT|O_TRUNC|O_CLOEXEC,0600),bad=fd<0||flock(fd,LOCK_EX|LOCK_NB);uint64_t at=0;uint8_t *b=NULL;size_t cap=0;
    for(size_t i=0;!bad&&i<d->count;i++)for(size_t j=0;!bad&&j<d->v[i].count;j++){
        row_t *r=&d->v[i].v[j];size_t n=17u+r->key_size+r->size;if(WEB_GROW(b,cap,n+17)){bad=1;break;}
        record(b,PUT,d->v[i].id,r->key_size,r->size);memcpy(b+17,r->key,r->key_size);bad=row_data(d,r,b+17+r->key_size);uint32_t c=(uint32_t)crc32(0,b,(uInt)n);record(b+n,COMMIT,0,0,c);bad=bad||put(fd,at,b,n+17);at+=n+17;
    }
    free(b);if(bad||fsync(fd)||rename(t,d->path)){if(fd>=0)close(fd);unlink(t);free(t);return;}
    close(d->fd);d->fd=fd;free(t);at=0;for(size_t i=0;i<d->count;i++)for(size_t j=0;j<d->v[i].count;j++){row_t *r=&d->v[i].v[j];r->at=at+17+r->key_size;at+=34u+r->key_size+r->size;}
    d->size=at;
}
static struct web_db *db_of(web_page_t *p){ /* with the lock */
    web_engine_t *e=p->engine;char *o=web_page_origin(p);if(!o||!strcmp(o,"null")||p->opaque){free(o);return NULL;}
    for(struct web_db *d=e->dbs;d;d=d->next)if(!strcmp(d->origin,o)){free(o);return d;}
    struct web_db *d=calloc(1,sizeof(*d));if(!d){free(o);return NULL;}
    d->origin=o;d->fd=-1;d->next=e->dbs;e->dbs=d;if(!e->storage)return d;
    mkdir(e->storage,0700);char name[160];size_t k=0;for(const char *q=o;*q&&k<sizeof(name)-12;q++)name[k++]=(*q>='a'&&*q<='z')||(*q>='0'&&*q<='9')||*q=='.'||*q=='-'?*q:'_';
    name[k]=0;if(asprintf(&d->path,"%s/%s_%08x.db",e->storage,name,(unsigned)web_hash(o,strlen(o)))<0){d->path=NULL;return d;}
    d->fd=open(d->path,O_RDWR|O_CREAT|O_CLOEXEC,0600);if(d->fd>=0&&flock(d->fd,LOCK_EX|LOCK_NB)){close(d->fd);d->fd=-1;web_page_log(p,"warning","Another browser uses the databases of %s: they start empty and are not kept",o);}
    if(d->fd>=0){load(d);pack(d);}
    return d;
}
void web_dbs_free(web_engine_t *e){
    while(e->dbs){struct web_db *d=e->dbs;e->dbs=d->next;for(size_t i=0;i<d->count;i++){for(size_t j=0;j<d->v[i].count;j++)row_free(&d->v[i].v[j]);free(d->v[i].v);}free(d->v);if(d->fd>=0)close(d->fd);free(d->origin);free(d->path);free(d);}
}
/* ---- transactions: one that writes to a table waits for all before it that use the table ---- */
static void grant(web_engine_t *e,struct web_db *d){
    for(tx_t *t=d->txs;t;t=t->next){
        if(t->granted)continue;
        int wait=0;for(tx_t *o=d->txs;o!=t&&!wait;o=o->next)for(size_t i=0;i<o->lock_count&&!wait;i++)for(size_t j=0;j<t->lock_count;j++)if(o->locks[i].id==t->locks[j].id&&(o->locks[i].alone||t->locks[j].alone))wait=1;
        if(!wait){t->granted=1;web_port_tell(e,t->id,"ready");}
    }
}
static int tx_end(web_engine_t *e,struct web_db *d,tx_t *t,int keep){ /* 0: done as asked */
    int bad=0;if(keep)bad=commit(d,t->log,t->log_size);
    while(t->undo){undo_t *u=t->undo;t->undo=u->next;if(!keep||bad){row_t old;if(u->had)row_set(d,u->table,u->row,NULL);else{if(row_take(d,u->table,u->row.key,u->row.key_size,&old))row_free(&old);row_free(&u->row);}}else row_free(&u->row);free(u);}
    for(tx_t **at=&d->txs;*at;at=&(*at)->next)if(*at==t){*at=t->next;break;}
    web_port_end(e,t->id);free(t->locks);free(t->log);free(t);grant(e,d);return bad;
}
static void note(tx_t *t,uint32_t table,row_t r,int had){undo_t *u=calloc(1,sizeof(*u));if(!u){row_free(&r);return;}*u=(undo_t){t->undo,table,r,had};t->undo=u;}
static int tx_log(tx_t *t,int op,uint32_t table,const uint8_t *k,size_t kn,const uint8_t *b,size_t n){if(WEB_GROW(t->log,t->log_capacity,t->log_size+17+kn+n))return 1;uint8_t *o=t->log+t->log_size;record(o,op,table,(uint32_t)kn,(uint32_t)n);memcpy(o+17,k,kn);if(n)memcpy(o+17+kn,b,n);t->log_size+=17+kn+n;return 0;}
void web_db_leave(web_script_t *s){ /* a page goes away: what it didn't finish didn't happen */
    web_engine_t *e=s->page->engine;pthread_mutex_lock(&e->db_lock);
    for(struct web_db *d=e->dbs;d;d=d->next){
        for(tx_t *t=d->txs,*n;t;t=n){n=t->next;if(t->s==s){tx_end(e,d,t,0);n=d->txs;}}
        for(link_t **at=&d->links;*at;)if((*at)->s==s){link_t *l=*at;*at=l->next;free(l);}else at=&(*at)->next;
    }
    pthread_mutex_unlock(&e->db_lock);
}
/* ---- keys ---- */
typedef struct { uint8_t *v; size_t n,cap; } bytes_t;
static int byte(bytes_t *o,unsigned c){if(WEB_GROW(o->v,o->cap,o->n+1))return 1;o->v[o->n++]=(uint8_t)c;return 0;}
static int unit(bytes_t *o,unsigned c){if(c<0x7f)return byte(o,c+1);if(c<0x7f+0x4000){c-=0x7f;return byte(o,0x80|c>>8)||byte(o,c&255);}return byte(o,0xc0)||byte(o,c>>8)||byte(o,c&255);}
static int is_date(JSContext *c,JSValueConst v){static JSClassID id;if(!JS_IsObject(v))return 0;if(!id){JSValue d=JS_NewDate(c,0);id=JS_GetClassID(d);JS_FreeValue(c,d);}return JS_GetClassID(v)==id;} /* QuickJS has no public name for the class */
static int key_put(JSContext *c,bytes_t *o,JSValueConst v,int depth){ /* 0: it is a key */
    if(JS_IsNumber(v)||is_date(c,v)){double d;if(JS_ToFloat64(c,&d,v)){JS_FreeValue(c,JS_GetException(c));return 1;}if(d!=d)return 1;if(d==0)d=0;uint64_t u;memcpy(&u,&d,8);u=u>>63?~u:u|(uint64_t)1<<63;if(byte(o,JS_IsNumber(v)?0x10:0x20))return 1;for(int i=56;i>=0;i-=8)if(byte(o,(unsigned)(u>>i)&255))return 1;return 0;}
    if(JS_IsString(v)){
        size_t n;const char *t=JS_ToCStringLen2(c,&n,v,1);if(!t||byte(o,0x30)){JS_FreeCString(c,t);return 1;}
        const uint8_t *p=(const uint8_t *)t;int bad=0;for(size_t i=0;i<n&&!bad;){unsigned k=p[i++];if(k>=0xe0&&i+1<n+1){k=(k&15)<<12|(p[i]&63u)<<6|(p[i+1]&63u);i+=2;}else if(k>=0xc0){k=(k&31)<<6|(p[i]&63u);i++;}bad=unit(o,k);}
        JS_FreeCString(c,t);return bad||byte(o,0);
    }
    if(JS_IsArray(c,v)>0){
        if(depth>50||byte(o,0x50))return 1;
        JSValue l=JS_GetPropertyStr(c,v,"length");uint32_t n=0;JS_ToUint32(c,&n,l);for(uint32_t i=0;i<n;i++){JSValue k=JS_GetPropertyUint32(c,v,i);int bad=JS_IsException(k)||key_put(c,o,k,depth+1);JS_FreeValue(c,k);if(bad)return 1;}
        return byte(o,0);
    }
    size_t n;uint8_t *b=JS_IsObject(v)?web_bytes(c,v,&n):NULL;if(!b||byte(o,0x40))return 1;
    for(size_t i=0;i<n;i++)if(unit(o,b[i]))return 1;
    return byte(o,0);
}
static size_t key_end(const uint8_t *b,size_t i,size_t n){
    if(i>=n)return n;
    unsigned t=b[i++];if(t==0x10||t==0x20)return i+8>n?n:i+8;
    if(t==0x50){while(i<n&&b[i])i=key_end(b,i,n);return i<n?i+1:n;}
    while(i<n&&b[i])i+=b[i]<0x80?1:b[i]<0xc0?2:3;
    return i<n?i+1:n;
}
static JSValue key_get(JSContext *c,const uint8_t *b,size_t i,size_t n){
    size_t end=key_end(b,i,n);if(i>=n)return JS_UNDEFINED;unsigned t=b[i++];
    if(t==0x10||t==0x20){uint64_t u=0;for(int k=0;k<8&&i<n;k++)u=u<<8|b[i++];u=u>>63?u&~((uint64_t)1<<63):~u;double d;memcpy(&d,&u,8);return t==0x10?JS_NewFloat64(c,d):JS_NewDate(c,d);}
    if(t==0x50){JSValue r=JS_NewArray(c);uint32_t k=0;while(i<n&&b[i]){size_t e=key_end(b,i,n);JS_SetPropertyUint32(c,r,k++,key_get(c,b,i,n));i=e;}return r;}
    bytes_t o={0};unsigned high=0;
    while(i+1<end){
        unsigned u=b[i++];if(u<0x80)u--;else if(u<0xc0)u=((u&63)<<8|b[i++])+0x7f;else{u=(unsigned)b[i]<<8|b[i+1];i+=2;}
        if(t==0x40){byte(&o,u);continue;}
        if(u>=0xdc00&&u<0xe000&&high){o.n-=3;u=0x10000+((high-0xd800)<<10)+(u-0xdc00);byte(&o,0xf0|u>>18);byte(&o,0x80|(u>>12&63));byte(&o,0x80|(u>>6&63));byte(&o,0x80|(u&63));high=0;continue;}
        high=u>=0xd800&&u<0xdc00?u:0;if(u<0x80)byte(&o,u);else if(u<0x800){byte(&o,0xc0|u>>6);byte(&o,0x80|(u&63));}else{byte(&o,0xe0|u>>12);byte(&o,0x80|(u>>6&63));byte(&o,0x80|(u&63));}
    }
    JSValue r=t==0x40?web_buffer(c,o.v,o.n):JS_NewStringLen(c,(const char *)o.v,o.n);free(o.v);return r;
}
FN(db_key){(void)self;bytes_t o={0};JSValue r=key_put(c,&o,ARG(0),0)?JS_NULL:web_buffer(c,o.v,o.n);free(o.v);return r;} /* null: not a key */
FN(db_read_key){(void)self;size_t k;uint8_t *b=web_bytes(c,ARG(0),&k);return b?key_get(c,b,0,k):JS_UNDEFINED;}
FN(db_key_end){(void)self;size_t k;uint8_t *b=web_bytes(c,ARG(0),&k);return JS_NewInt64(c,b?(int64_t)key_end(b,0,k):0);} /* of the first key: in an index the key of the record comes behind it */
/* ---- for db.js ---- */
#define WITH WEB_SCRIPT(c);web_engine_t *e=p->engine;JSValue r=JS_UNDEFINED;pthread_mutex_lock(&e->db_lock);struct web_db *d=db_of(p);if(!d)goto out
#define OUT out:pthread_mutex_unlock(&e->db_lock);return r
#define U32(i) ({uint32_t u_=0;JS_ToUint32(c,&u_,ARG(i));u_;})
static tx_t *tx_of(struct web_db *d,uint32_t id){for(tx_t *t=d->txs;t;t=t->next)if(t->id==id)return t;return NULL;}
FN(db_begin){ /* ([table, alone, table, alone...]) -> number; "ready" comes to it as a message. undefined: this page has no databases */
    WITH;JSValue l=JS_GetPropertyStr(c,ARG(0),"length");uint32_t k=0;JS_ToUint32(c,&k,l);tx_t *t=calloc(1,sizeof(*t));if(!t||!(t->locks=calloc(k/2+1,sizeof(*t->locks)))){free(t);goto out;}
    for(uint32_t i=0;i+1<k;i+=2){JSValue x=JS_GetPropertyUint32(c,a[0],i),y=JS_GetPropertyUint32(c,a[0],i+1);JS_ToUint32(c,&t->locks[t->lock_count].id,x);t->locks[t->lock_count++].alone=JS_ToBool(c,y)>0;JS_FreeValue(c,x);JS_FreeValue(c,y);}
    t->s=s;t->id=web_port_make(s);tx_t **at=&d->txs;while(*at)at=&(*at)->next;*at=t;r=JS_NewUint32(c,t->id);grant(e,d);OUT;
}
FN(db_end){WITH;tx_t *t=tx_of(d,U32(0));r=JS_NewBool(c,t&&!tx_end(e,d,t,JS_ToBool(c,ARG(1))>0));OUT;} /* (number, keep) -> it went as asked */
FN(db_put){ /* (transaction, table, key, value) -> 0 done, 1 no room */
    WITH;tx_t *t=tx_of(d,U32(0));uint32_t id=U32(1);size_t kn,z=0;uint8_t *k=web_bytes(c,ARG(2),&kn),*b=NULL;if(!t||!k)goto out;
    if(!JS_IsUndefined(ARG(3))&&!(b=web_value_write(c,a[3],&z))){r=JS_EXCEPTION;goto out;}
    if(d->live+z+kn>MOST_BYTES||z>0x7fffffff||tx_log(t,PUT,id,k,kn,b,z)){free(b);r=JS_NewInt32(c,1);goto out;}
    row_t w={.key=malloc(kn+1),.data=b?b:calloc(1,1),.key_size=(uint32_t)kn,.size=(uint32_t)z},old={0};if(!w.key){free(w.data);r=JS_NewInt32(c,1);goto out;}
    memcpy(w.key,k,kn);if(row_set(d,id,w,&old))note(t,id,old,1);else{old=(row_t){.key=malloc(kn+1),.key_size=(uint32_t)kn};if(old.key){memcpy(old.key,k,kn);note(t,id,old,0);}}
    r=JS_NewInt32(c,0);OUT;
}
static void range(JSContext *c,const table_t *t,JSValueConst lo,JSValueConst hi,size_t *from,size_t *to){size_t k;uint8_t *b=JS_IsObject(lo)?web_bytes(c,lo,&k):NULL;*from=b?place(t,b,k):0;b=JS_IsObject(hi)?web_bytes(c,hi,&k):NULL;*to=b?place(t,b,k):t->count;if(*to<*from)*to=*from;}
FN(db_drop){ /* (transaction, table, from, to): deletes the keys from <= key < to */
    WITH;tx_t *t=tx_of(d,U32(0));uint32_t id=U32(1);table_t *o=table_of(d,id,0);if(!t||!o)goto out;
    size_t i,j;range(c,o,ARG(2),ARG(3),&i,&j);for(size_t k=j;k>i;k--){row_t old;if(row_take(d,id,o->v[k-1].key,o->v[k-1].key_size,&old)){tx_log(t,DELETE,id,old.key,old.key_size,NULL,0);note(t,id,old,1);}}
    OUT;
}
FN(db_count){WITH;table_t *o=table_of(d,U32(0),0);size_t i=0,j=0;if(o)range(c,o,ARG(1),ARG(2),&i,&j);r=JS_NewInt64(c,(int64_t)(j-i));OUT;}
FN(db_scan){ /* (table, from, to, backwards, skip, most, with values) -> [key, value, key, value...] */
    WITH;table_t *o=table_of(d,U32(0),0);r=JS_NewArray(c);if(!o)goto out;
    size_t i,j;range(c,o,ARG(1),ARG(2),&i,&j);int back=JS_ToBool(c,ARG(3))>0,full=JS_ToBool(c,ARG(6))>0;uint32_t skip=U32(4),most=U32(5),k=0;if(skip>j-i)goto out;
    for(size_t q=j-i-skip,x=back?j-skip-1:i+skip;q&&most;q--,most--,x+=back?(size_t)-1:1){
        const row_t *w=&o->v[x];JS_SetPropertyUint32(c,r,k++,web_buffer(c,w->key,w->key_size));JSValue v=JS_UNDEFINED;
        if(full){uint8_t *b=malloc(w->size+1u);if(b&&!row_data(d,w,b))v=web_value_read(c,b,w->size);free(b);if(JS_IsException(v)){JS_FreeValue(c,JS_GetException(c));v=JS_UNDEFINED;}}
        JS_SetPropertyUint32(c,r,k++,v);
    }
    OUT;
}
FN(db_table){WITH;r=JS_NewUint32(c,++d->last);OUT;} /* a new number */
FN(db_hash){(void)self;size_t k;const char *t=web_str(c,ARG(0),&k);JSValue r=JS_NewUint32(c,t?web_hash(t,k)|0x80000000u:0);JS_FreeCString(c,t);return r;} /* (name of a database) -> what stands for all of it among the locks */
FN(db_link){WITH;link_t *l=calloc(1,sizeof(*l));if(l){*l=(link_t){d->links,s,web_port_make(s),U32(0)};d->links=l;r=JS_NewUint32(c,l->id);}OUT;}
FN(db_unlink){WITH;uint32_t id=U32(0);for(link_t **at=&d->links;*at;at=&(*at)->next)if((*at)->id==id){link_t *l=*at;*at=l->next;web_port_end(e,l->id);free(l);break;}OUT;}
FN(db_links){WITH;uint32_t base=U32(0);int count=0;size_t k;const char *t=JS_IsString(ARG(1))?web_str(c,a[1],&k):NULL;for(link_t *l=d->links;l;l=l->next)if(l->base==base){count++;if(t)web_port_tell(e,l->id,t);}JS_FreeCString(c,t);r=JS_NewInt32(c,count);OUT;} /* (database, text) -> how many are open; the text goes to them */
FN(db_used){WITH;r=JS_NewInt64(c,(int64_t)d->live);OUT;}
static const JSCFunctionListEntry own[]={JS_CFUNC_DEF("dbKey",1,db_key),JS_CFUNC_DEF("dbReadKey",1,db_read_key),JS_CFUNC_DEF("dbKeyEnd",1,db_key_end),JS_CFUNC_DEF("dbBegin",1,db_begin),JS_CFUNC_DEF("dbEnd",2,db_end),JS_CFUNC_DEF("dbPut",4,db_put),JS_CFUNC_DEF("dbDrop",4,db_drop),JS_CFUNC_DEF("dbCount",3,db_count),JS_CFUNC_DEF("dbScan",7,db_scan),JS_CFUNC_DEF("dbTable",0,db_table),JS_CFUNC_DEF("dbHash",1,db_hash),JS_CFUNC_DEF("dbLink",1,db_link),JS_CFUNC_DEF("dbUnlink",1,db_unlink),JS_CFUNC_DEF("dbLinks",2,db_links),JS_CFUNC_DEF("dbUsed",0,db_used)};
void web_add_db(JSContext *c,JSValue to){WEB_LIST(c,to,own);}
