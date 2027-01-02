/* What all pages of a program share. Interface: web.h. */
#include "page.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* Sites choose what they send by this line, so it names the engines this one is like; the last word is the truth. */
#define AGENT "Mozilla/5.0 (X11; MyOS x86_64) AppleWebKit/537.36 (KHTML, like Gecko) MyOSBrowser/1.0"
web_engine_t *web_engine_create(const web_engine_config_t *c){
    web_engine_t *e=calloc(1,sizeof(*e));if(!e)return NULL;
    pthread_mutex_init(&e->lock,NULL);pthread_mutex_init(&e->port_lock,NULL);pthread_mutex_init(&e->db_lock,NULL);snprintf(e->agent,sizeof(e->agent),"%s",AGENT);e->languages=strdup(c->languages&&*c->languages?c->languages:"en-US");e->storage=c->storage?strdup(c->storage):NULL;e->log=c->log;
    if(c->font_count){e->fonts=malloc(c->font_count*sizeof(*e->fonts));if(e->fonts){memcpy(e->fonts,c->fonts,c->font_count*sizeof(*e->fonts));e->font_count=c->font_count;}}
    e->loader=web_loader_create(e->agent,e->languages);if(!e->loader){web_engine_destroy(e);return NULL;}
    return e;
}
void web_engine_destroy(web_engine_t *e){
    if(!e)return;
    web_loader_destroy(e->loader);web_stores_free(e);free(e->fonts);free(e->languages);free(e->storage);web_ports_end(e);web_dbs_free(e);pthread_mutex_destroy(&e->db_lock);pthread_mutex_destroy(&e->lock);pthread_mutex_destroy(&e->port_lock);free(e);
}
