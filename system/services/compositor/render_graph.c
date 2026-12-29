#include <string.h>
#include "render_graph.h"

void rg_init(render_graph_t *g,uint32_t imported) {
    memset(g,0,sizeof(*g)); g->imported=imported;
}
int rg_add(render_graph_t *g,const char *name,uint32_t reads,uint32_t writes,rg_run_fn run) {
    if(g->count>=RG_MAX_PASSES || !name || !run) return RG_INVALID;
    unsigned i=g->count++;
    g->passes[i]=(rg_pass_t){.name=name,.reads=reads,.writes=writes,.run=run};
    g->compiled=0;
    return (int)i;
}
int rg_depend(render_graph_t *g,unsigned pass,unsigned prerequisite) {
    if(pass>=g->count || prerequisite>=g->count || pass==prerequisite) return RG_INVALID;
    g->passes[pass].after|=UINT32_C(1)<<prerequisite;
    g->compiled=0;
    return RG_OK;
}
int rg_compile(render_graph_t *g) {
    g->compiled=0;
    if(!g->count || g->count>RG_MAX_PASSES) return RG_INVALID;
    uint32_t writer[32]={0},readers[32]={0},initialized=g->imported;
    uint32_t all=g->count==32 ? UINT32_MAX : (UINT32_C(1)<<g->count)-1;
    for(unsigned i=0;i<g->count;i++) {
        const rg_pass_t *p=&g->passes[i];
        uint32_t bit=UINT32_C(1)<<i, deps=p->after;
        if(!p->run || (deps & ~all) || (deps & bit)) return RG_INVALID;
        if(p->reads & ~initialized) return RG_UNINITIALIZED;
        for(unsigned r=0;r<32;r++) {
            uint32_t resource=UINT32_C(1)<<r;
            /* RAW: read after producer; WAW: preserve version order;
             * WAR: don't overwrite a resource until all old readers finish. */
            if(p->reads & resource) deps|=writer[r];
            if(p->writes & resource) {
                deps|=writer[r]|readers[r];
                writer[r]=bit;
                readers[r]=0;
            } else if(p->reads & resource) readers[r]|=bit;
        }
        initialized|=p->writes;
        g->dependencies[i]=deps;
    }
    uint32_t done=0;
    for(unsigned n=0;n<g->count;n++) {
        unsigned i;
        for(i=0;i<g->count;i++) {
            uint32_t bit=UINT32_C(1)<<i;
            if(!(done & bit) && !(g->dependencies[i] & ~done)) break;
        }
        if(i==g->count) return RG_CYCLE;
        g->order[n]=i;
        done|=UINT32_C(1)<<i;
    }
    memset(g->begin,0,sizeof(g->begin));
    memset(g->end,0,sizeof(g->end));
    uint32_t seen=0;
    for(unsigned n=0;n<g->count;n++) {
        const rg_pass_t *p=&g->passes[g->order[n]];
        uint32_t used=p->reads|p->writes;
        g->begin[n]=used & ~seen;
        seen|=used;
    }
    seen=0;
    for(unsigned n=g->count;n>0;n--) {
        const rg_pass_t *p=&g->passes[g->order[n-1]];
        uint32_t used=p->reads|p->writes;
        g->end[n-1]=used & ~seen;
        seen|=used;
    }
    g->compiled=1;
    return RG_OK;
}
int rg_execute_resources(const render_graph_t *g,void *context,
                         rg_acquire_fn acquire,rg_release_fn release) {
    if(!g->compiled || (!!acquire!=!!release)) return RG_INVALID;
    uint32_t live=0;
    int result=0;
    for(unsigned n=0;n<g->count;n++) {
        if(acquire) for(unsigned r=0;r<32;r++) {
            uint32_t bit=UINT32_C(1)<<r;
            if(!(g->begin[n]&bit)) continue;
            result=acquire(context,r);
            if(result) goto cleanup;
            live|=bit;
        }
        result=g->passes[g->order[n]].run(context);
        if(result) goto cleanup;
        if(release) for(unsigned r=0;r<32;r++) {
            uint32_t bit=UINT32_C(1)<<r;
            if(!(g->end[n]&bit)) continue;
            release(context,r); live&=~bit;
        }
    }
cleanup:
    if(release) for(unsigned r=0;r<32;r++)
        if(live&(UINT32_C(1)<<r)) release(context,r);
    return result;
}
int rg_execute(const render_graph_t *g,void *context) {
    return rg_execute_resources(g,context,0,0);
}
