#include "browser.h"
#include <stdlib.h>
#include <string.h>
#include <stdio.h>
#include <gui_text.h>

browser_tab_t *tab_create(void) {
    browser_tab_t *t = calloc(1, sizeof(*t));
    if(t) {
        t->session=web_session_create();
        if(!t->session) { free(t); return NULL; }
        t->current = -1; t->selected = -1; t->zoom = 1; t->page.background=0xffffff;
        snprintf(t->label, sizeof(t->label), "New tab");
        snprintf(t->status, sizeof(t->status), "Enter an HTTP(S) address or open an HTML file.");
    }
    return t;
}
void browser_fonts_clear(browser_tab_t *t){
    for(unsigned i=0;i<WEB_FONT_MAX;i++){gui_font_destroy(t->web_fonts[i]);t->web_fonts[i]=NULL;}
    t->web_fonts_tried=0;
}
gui_font_t *browser_font_face(browser_tab_t *t,const web_block_t *b){
    if(b->font_resource&&b->font_resource<=t->page.font_count){
        unsigned i=b->font_resource-1;
        if(!(t->web_fonts_tried&(1u<<i))){
            t->web_fonts_tried|=1u<<i;const web_font_resource_t *r=&t->page.fonts[i];
            if(r->data&&r->size)gui_font_create(&t->web_fonts[i],r->data,r->size,16);
        }
        if(t->web_fonts[i])return t->web_fonts[i];
    }
    return gui_text_face(b->font_local[0]?b->font_local:b->font_family,b->font_weight,b->font_italic);
}
void tab_destroy(browser_tab_t *t) {
    if(!t) return;
    for(int i = 0; i < t->count; i++) free(t->history[i].location);
    browser_fonts_clear(t);web_page_free(&t->page); web_layout_free(&t->layout); web_session_destroy(t->session); free(t);
}
const history_entry_t *tab_location(const browser_tab_t *t) {
    return t && t->current >= 0 && t->current < t->count ? &t->history[t->current] : NULL;
}
int tab_commit(browser_tab_t *t, const char *location, int local, int index) {
    char *s = strdup(location);
    if(!s) return -1;
    if(index >= 0 && index < t->count) {
        free(t->history[index].location);
        t->history[index] = (history_entry_t){s, local}; t->current = index;
        return 0;
    }
    for(int i = t->current+1; i < t->count; i++) free(t->history[i].location);
    t->count = t->current+1;
    if(t->count == HISTORY_MAX) {
        free(t->history[0].location);
        memmove(t->history, t->history+1, (HISTORY_MAX-1)*sizeof(*t->history));
        t->count--;
    }
    t->current = t->count;
    t->history[t->count++] = (history_entry_t){s, local};
    return 0;
}
