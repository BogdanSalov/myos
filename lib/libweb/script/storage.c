/* localStorage and sessionStorage. The first is one file for each origin in
 * the storage directory of the engine, shared by all its tabs; the second
 * lives with the tab. Interface: core.h. */
#include "core.h"
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#define MOST_BYTES (5u*1024u*1024u)
typedef struct { char *key,*value; } pair_t;
struct web_store { struct web_store *next; web_view_t *view; /* NULL: local */ char *origin,*path; pair_t *v; size_t count,capacity,bytes; };
/* The file: for each pair two lengths (4 bytes each) and the bytes of both. */
static void load(struct web_store *s){
    FILE *f=s->path?fopen(s->path,"rb"):NULL;if(!f)return;
    uint32_t n[2];while(fread(n,4,2,f)==2&&n[0]<=MOST_BYTES&&n[1]<=MOST_BYTES){
        char *k=calloc(1,n[0]+1u),*v=calloc(1,n[1]+1u);if(!k||!v||fread(k,1,n[0],f)!=n[0]||fread(v,1,n[1],f)!=n[1]||WEB_GROW(s->v,s->capacity,s->count+1)){free(k);free(v);break;}
        s->v[s->count++]=(pair_t){k,v};s->bytes+=n[0]+n[1];
    }
    fclose(f);
}
static void save(struct web_store *s){ /* a new file takes the place of the old one: a crash leaves one of them whole */
    if(!s->path)return;
    char *t=NULL;if(asprintf(&t,"%s.new",s->path)<0)return;
    if(!s->count){unlink(s->path);free(t);return;}
    int fd=open(t,O_WRONLY|O_CREAT|O_TRUNC|O_CLOEXEC,0600);FILE *f=fd<0?NULL:fdopen(fd,"wb");int ok=f!=NULL;
    for(size_t i=0;ok&&i<s->count;i++){uint32_t n[2]={(uint32_t)strlen(s->v[i].key),(uint32_t)strlen(s->v[i].value)};ok=fwrite(n,4,2,f)==2&&fwrite(s->v[i].key,1,n[0],f)==n[0]&&fwrite(s->v[i].value,1,n[1],f)==n[1];}
    if(f&&fclose(f))ok=0;
    if(!ok||rename(t,s->path))unlink(t);
    free(t);
}
static struct web_store *store_of(web_page_t *p,int session){ /* with the lock of the engine */
    web_engine_t *e=p->engine;char *o=web_page_origin(p);if(!o)return NULL;
    int none=!strcmp(o,"null");web_view_t *v=session||none?p->view:NULL;
    for(struct web_store *s=e->stores;s;s=s->next)if(s->view==v&&!strcmp(s->origin,o)){free(o);return s;}
    struct web_store *s=calloc(1,sizeof(*s));if(!s){free(o);return NULL;}
    s->view=v;s->origin=o;
    if(!v&&e->storage){
        mkdir(e->storage,0700);char name[160];size_t k=0;for(const char *q=o;*q&&k<sizeof(name)-12;q++)name[k++]=(*q>='a'&&*q<='z')||(*q>='0'&&*q<='9')||*q=='.'||*q=='-'?*q:'_';
        name[k]=0;if(asprintf(&s->path,"%s/%s_%08x",e->storage,name,(unsigned)web_hash(o,strlen(o)))<0)s->path=NULL;
        load(s);
    }
    s->next=e->stores;e->stores=s;return s;
}
static pair_t *find(struct web_store *s,const char *key){for(size_t i=0;i<s->count;i++)if(!strcmp(s->v[i].key,key))return &s->v[i];return NULL;}
#define WITH web_engine_t *e=p->engine;pthread_mutex_lock(&e->lock);struct web_store *s=store_of(p,session)
#define END pthread_mutex_unlock(&e->lock)
char *web_store_get(web_page_t *p,int session,const char *key){WITH;pair_t *k=s?find(s,key):NULL;char *o=k?strdup(k->value):NULL;END;return o;}
int web_store_set(web_page_t *p,int session,const char *key,const char *value){
    WITH;int ok=s!=NULL;pair_t *k=s?find(s,key):NULL;
    if(ok&&!value){if(k){s->bytes-=strlen(k->key)+strlen(k->value);free(k->key);free(k->value);size_t i=(size_t)(k-s->v);memmove(k,k+1,(--s->count-i)*sizeof(*k));save(s);}}
    else if(ok){
        size_t n=strlen(value),had=k?strlen(k->value):0,more=k?0:strlen(key);
        if(s->bytes-had+n+more>MOST_BYTES)ok=0;
        else if(!k||strcmp(k->value,value)){char *v=strdup(value),*q=k?NULL:strdup(key);if(k){free(k->value);k->value=v;}else if(!WEB_GROW(s->v,s->capacity,s->count+1))s->v[s->count++]=(pair_t){q,v};s->bytes+=n+more-had;save(s);}
    }
    END;return ok;
}
char *web_store_key(web_page_t *p,int session,int i){WITH;char *o=s&&i>=0&&(size_t)i<s->count?strdup(s->v[i].key):NULL;END;return o;}
int web_store_count(web_page_t *p,int session){WITH;int n=s?(int)s->count:0;END;return n;}
static void empty(struct web_store *s){for(size_t i=0;i<s->count;i++){free(s->v[i].key);free(s->v[i].value);}s->count=s->bytes=0;}
void web_store_clear(web_page_t *p,int session){WITH;if(s){empty(s);save(s);}END;}
void web_stores_free(web_engine_t *e){while(e->stores){struct web_store *s=e->stores;e->stores=s->next;empty(s);free(s->v);free(s->origin);free(s->path);free(s);}}
void web_stores_leave(web_engine_t *e,web_view_t *v){pthread_mutex_lock(&e->lock);for(struct web_store **at=&e->stores;*at;)if((*at)->view==v){struct web_store *s=*at;*at=s->next;empty(s);free(s->v);free(s->origin);free(s->path);free(s);}else at=&(*at)->next;pthread_mutex_unlock(&e->lock);}
