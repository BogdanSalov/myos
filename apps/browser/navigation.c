#include "browser.h"
#include <stdlib.h>
#include <string.h>
#include <stdio.h>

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
void tab_destroy(browser_tab_t *t) {
    if(!t) return;
    for(int i = 0; i < t->count; i++) free(t->history[i].location);
    web_page_free(&t->page); web_layout_free(&t->layout); web_session_destroy(t->session); free(t);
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
