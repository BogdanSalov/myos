#include <gui_status_bar.h>
#include <gui_theme.h>
/* Native HTML reader browser: UI and network worker are deliberately separate. */
#include "browser.h"
#include <gui_app.h>
#include <gui_controls.h>
#include <gui_text.h>
#include <gui_edit.h>
#include <gui_event_route.h>
#include <gui_menu.h>
#include <gui_file_dialog.h>
#include <input.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define TOP 0
#define TOOL 34
#define CONTENT (TOOL+42)
#define MAX_LOADS 3
#define STATUS 24
#define BG 0xffffff
#define BAR (gui_theme_default()->colors[GUI_COLOR_SURFACE])
#define FG (gui_theme_default()->colors[GUI_COLOR_TEXT])

static gui_window_t *win;
static gui_widgets_t widgets;
static gui_redraw_t redraw;
static gui_event_listener_t shortcuts;
static int pending_command;
static int css_x=-1,css_y=-1,css_pressed,css_keyboard;
static int css_input_pending=1;
static gui_panel_t top_panel;
static gui_status_bar_t status_bar;
static gui_tabs_t tabs;
static gui_text_field_t address;
static gui_button_t back_button, forward_button, reload_button, menu_button;
static browser_view_t view;
static gui_image_t picture;
static char address_text[WEB_URL_MAX+1];
static char status_text[256];
static browser_tab_t *pages[TAB_MAX];
static browser_job_t jobs[TAB_MAX];
static int active, count, done, last_width, last_height, scripting;
static browser_tab_t *tab(void) { return pages[active]; }
static browser_job_t *tab_job(browser_tab_t *t) {
    for(int i=0;i<TAB_MAX;i++)if(jobs[i].active && jobs[i].tab==t)return &jobs[i];
    return NULL;
}
static int navigating(browser_tab_t *t) {browser_job_t *j=tab_job(t);return j && !j->images;}
static int running(void) {
    int n=0;for(int i=0;i<TAB_MAX;i++)n+=!!jobs[i].active;return n;
}
static browser_job_t *free_job(void) {
    if(running()>=MAX_LOADS)return NULL;
    for(int i=0;i<TAB_MAX;i++)if(!jobs[i].active)return &jobs[i];
    return NULL;
}

enum { CMD_NEW=100, CMD_CLOSE, CMD_OPEN, CMD_QUIT, CMD_BACK, CMD_FORWARD,
       CMD_RELOAD, CMD_STOP, CMD_ADDRESS, CMD_COPY, CMD_ZOOM_IN, CMD_ZOOM_OUT, CMD_SCRIPT_ON, CMD_SCRIPT_OFF };
static void status(const char *s) {
    if(!count) return;
    snprintf(tab()->status, sizeof(tab()->status), "%s", s);
    snprintf(status_text, sizeof(status_text), "%s", tab()->status);
    gui_status_bar_set_text(&status_bar,status_text);
}
/* Text shaping is expensive and layout asks for the same runs repeatedly.
 * The cache is scoped to a layout pass (font/zoom cannot become stale). */
#define MEASURE_SLOTS 512
typedef struct {uint32_t hash;int scale,width;char text[256];} measure_entry_t;
typedef struct {int zoom;measure_entry_t *entries;browser_tab_t *tab;} measure_context_t;
static int measure(const char *s,int scale,void *ctx) {
    measure_context_t *m=ctx;scale*=m->zoom;
    size_t n=strlen(s);uint32_t hash=2166136261u^(unsigned)scale;
    if(!m->entries || n>=256)return gui_text_width_shaped(s,scale);
    for(size_t i=0;i<n;i++)hash=(hash^(unsigned char)s[i])*16777619u;
    measure_entry_t *e=&m->entries[hash%MEASURE_SLOTS];
    if(e->scale==scale && e->hash==hash && !strcmp(e->text,s))return e->width;
    int w=gui_text_width_shaped(s,scale);
    e->hash=hash;e->scale=scale;e->width=w;memcpy(e->text,s,n+1);return w;
}
static int measure_styled(const char *text,const web_block_t *block,int zoom,void *ctx){
    if(!block->font_px&&!block->font_family[0]&&!block->font_weight&&!block->font_italic&&!block->letter_spacing&&!block->word_spacing)return measure(text,block->scale,ctx);
    unsigned px=(unsigned)(block->font_px?block->font_px:12*block->scale)*zoom;
    measure_context_t *m=ctx;gui_font_t *font=browser_font_face(m->tab,block);
    if(font&&gui_font_set_size(font,px)==GUI_FONT_OK)return gui_font_width_spaced(font,text,block->letter_spacing*zoom,block->word_spacing*zoom);
    return measure(text,block->scale,ctx);
}
static web_window_metrics_t window_metrics(browser_tab_t *t){
    int w=0,h=0;gui_screen_size(&w,&h);
    gui_window_metrics_t native={.x=win->x,.y=win->y,.width=win->canvas.width,.height=win->canvas.height,.avail_width=w,.avail_height=h,.screen_width=w,.screen_height=h};
    (void)gui_get_window_metrics(win,&native);
    int iw=win->canvas.width-BROWSER_CONTENT_INSET,ih=win->canvas.height-CONTENT-STATUS-2*BROWSER_PAD;
    if(iw<1)iw=1;if(ih<1)ih=1;
    return (web_window_metrics_t){.inner_width=iw/t->zoom>0?iw/t->zoom:1,
        .inner_height=ih/t->zoom>0?ih/t->zoom:1,.outer_width=native.width,.outer_height=native.height,
        .screen_x=native.x,.screen_y=native.y,.screen_width=native.screen_width,.screen_height=native.screen_height,.avail_width=native.avail_width,.avail_height=native.avail_height,
        .color_depth=24,.device_pixel_ratio=t->zoom};
}
static void apply_script_scroll(browser_tab_t *t){
    if(!t->layout_valid)return;
    int h=view.widget.bounds.h-2*BROWSER_PAD;if(h<1)h=1;
    if(web_page_apply_scroll(&t->page,&t->layout,&t->offset,t->zoom,h)){
        browser_forms_sync(&view);gui_widget_invalidate(&view.widget);
    }
}
static void reflow(void) {
    browser_tab_t *t = tab();
    int width = win->canvas.width-BROWSER_CONTENT_INSET;
    if(width < 1) width = 1;
    if(!navigating(t)) {
        web_window_metrics_t m=window_metrics(t);
        web_page_window_metrics(&t->page,&m,t->offset,t->zoom);
        if(web_page_viewport_size(&t->page,t->session,m.inner_width,m.inner_height)>0) {
            if(view.tab==t)browser_forms_clear(&view);
            t->layout_valid=0;
        }
    }
    if(!t->layout_valid || t->layout.viewport_width!=width || t->layout_zoom!=t->zoom) {
        web_layout_t previous=t->layout;t->layout=(web_layout_t){0};
        browser_fonts_clear(t);
        measure_context_t m={.zoom=t->zoom,.tab=t,.entries=calloc(MEASURE_SLOTS,sizeof(measure_entry_t))};
        t->layout_valid=!web_layout_styled(&t->page,width,t->zoom,measure,measure_styled,&m,&t->layout);
        if(t->layout_valid)web_layout_transitions(&t->layout,&previous);
        web_layout_free(&previous);free(m.entries);
        t->layout_zoom=t->zoom;
        if(!t->layout_valid)status("Cannot lay out document");
        t->selected=-1;
    }
    last_width=win->canvas.width;last_height=win->canvas.height;
    picture.rgba=t->page.image.rgba; picture.width=t->page.image.width; picture.height=t->page.image.height;
    gui_widget_set_hidden(&picture.widget,!picture.rgba); gui_widget_set_hidden(&view.widget,!!picture.rgba);
    gui_widget_invalidate(&picture.widget); gui_widget_invalidate(&view.widget);
    browser_view_set(&view,t);
    if(!navigating(t))apply_script_scroll(t);
}
static void sync_buttons(void) {
    browser_tab_t *t=tab();
    int loading=tab_job(t)!=NULL,busy=navigating(t);
    gui_button_set_disabled(&back_button,busy || t->current<=0);
    gui_button_set_disabled(&forward_button,busy || t->current+1>=t->count);
    gui_button_set_disabled(&reload_button,!loading && t->current<0);
    gui_button_set_icon(&reload_button,loading?"x":"refresh");
    view.loading=busy;
}
static void jump_fragment(const char *location);
static void show_tab(void) {
    browser_tab_t *t = tab();
    const history_entry_t *e = tab_location(t);
    browser_job_t *j=tab_job(t);
    gui_text_field_set_text(&address,j && !j->images?j->location:j && j->next_location?j->next_location:e?e->location:"");
    snprintf(status_text, sizeof(status_text), "%s", t->status);
    gui_status_bar_set_text(&status_bar,status_text);
    gui_set_title(win, t->label);
    reflow(); sync_buttons();
    if(t->fragment_pending) {
        t->fragment_pending=0;
        if(e && !e->local)jump_fragment(e->location);
    }
}
static void tab_changed(gui_tabs_t *strip, int index) {
    (void)strip; active = index; show_tab();
}
static void open_tab(void *unused) {
    (void)unused;
    if(count >= TAB_MAX) { status("Tab limit reached"); return; }
    browser_tab_t *t = tab_create();
    if(!t) { status("Out of memory"); return; }
    pages[count] = t;
    int i = gui_tabs_add(&tabs,t->label,NULL);
    if(i < 0) { tab_destroy(t); return; }
    count++;
    if(count == 1) { active = 0; show_tab(); }
    else gui_tabs_select(&tabs,i);
    gui_widget_focus(&widgets,&address.widget);
}
static void close_tab_at(int index) {
    if(index<0 || index>=count)return;
    if(count==1){done=1;return;}
    browser_tab_t *victim=pages[index];
    browser_job_t *j=tab_job(victim);
    if(index==active)browser_forms_clear(&view);
    if(j){job_cancel(j);j->discard=1;}
    else tab_destroy(victim);
    for(int i=index;i+1<count;i++){pages[i]=pages[i+1];tabs.labels[i]=pages[i]->label;}
    count--;tabs.count=count;tabs.labels[count]=NULL;pages[count]=NULL;
    if(index<active)active--;
    if(active>=count)active=count-1;
    tabs.selected=active;tabs.hot_tab=-1;
    gui_widget_invalidate(&tabs.widget);show_tab();
}
static void close_tab(void){close_tab_at(active);}
static void tabs_add(gui_tabs_t *strip){(void)strip;open_tab(NULL);}
static void tabs_close(gui_tabs_t *strip,int index){(void)strip;close_tab_at(index);}
enum { TAB_MENU_NEW=1,TAB_MENU_CLOSE,TAB_MENU_OTHERS,TAB_MENU_RIGHT };
static void tab_menu_command(int id,void *data) {
    int index=(int)(intptr_t)data;
    if(id==TAB_MENU_NEW){open_tab(NULL);return;}
    if(index<0||index>=count)return;
    if(id==TAB_MENU_CLOSE)close_tab_at(index);
    else if(id==TAB_MENU_RIGHT)for(int i=count-1;i>index;i--)close_tab_at(i);
    else if(id==TAB_MENU_OTHERS){
        browser_tab_t *keep=pages[index];
        for(int i=count-1;i>=0;i--)if(pages[i]!=keep)close_tab_at(i);
    }
}
static int tab_context(gui_widget_t *widget,int x,int y) {
    (void)widget;
    int i=gui_tabs_at(&tabs,x,y);
    if(i<0)return 0;
    gui_menu_item_t items[]={
        {"New tab","Ctrl+T",TAB_MENU_NEW,count>=TAB_MAX?GUI_MENU_DISABLED:0},
        GUI_MENU_SEP,
        {"Close tab","Ctrl+W",TAB_MENU_CLOSE,0},
        {"Close other tabs",NULL,TAB_MENU_OTHERS,count<=1?GUI_MENU_DISABLED:0},
        {"Close tabs to the right",NULL,TAB_MENU_RIGHT,i==count-1?GUI_MENU_DISABLED:0}
    };
    return gui_menu_open(win,x,y,items,5,tab_menu_command,(void *)(intptr_t)i)==0;
}

static void jump_fragment(const char *location) {
    const char *hash=location?strchr(location,'#'):NULL;
    if(!hash)return;
    int y=web_layout_anchor(&tab()->page,&tab()->layout,hash);
    if(y>=0)browser_view_scroll(&view,(int64_t)y-tab()->offset);
}
static int same_document(const char *a,const char *b) {
    if(!a || !b)return 0;
    size_t na=strcspn(a,"#"),nb=strcspn(b,"#");
    return na==nb && !memcmp(a,b,na);
}
static void start(const char *location, int local, int index) {
    browser_tab_t *t=tab();
    browser_job_t *current_job=tab_job(t);
    if(current_job && !current_job->images){status("Stop this tab's request before navigating");return;}
    if(current_job) {
        char *copy=strdup(location);if(!copy){status("Out of memory");return;}
        free(current_job->next_location);current_job->next_location=copy;
        web_form_request_free(current_job->next_form);current_job->next_form=NULL;
        current_job->next_local=local;current_job->next_index=index;current_job->next_scripting=scripting;
        job_cancel(current_job);gui_text_field_set_text(&address,copy);
        status("Loading...");return;
    }
    const history_entry_t *current=tab_location(t);
    if(!local && current && !current->local && (strchr(location,'#') || strchr(current->location,'#')) &&
       (index<0 || index!=t->current) && same_document(current->location,location)) {
        /* History entries may be freed by tab_commit; copy before changing it. */
        char *copy=strdup(location);
        if(!copy){status("Out of memory");return;}
        if(tab_commit(t,copy,0,index)){free(copy);status("Out of memory");return;}
        gui_text_field_set_text(&address,copy);
        if(strchr(copy,'#'))jump_fragment(copy);
        else browser_view_scroll(&view,-(int64_t)t->offset);
        free(copy);sync_buttons();return;
    }
    browser_job_t *j=free_job();
    if(!j){status("Three tabs are already loading");return;}
    if(job_start(j,t,location,local,index,scripting,window_metrics(t))) { status("Cannot start loader"); return; }
    gui_text_field_set_text(&address,location);
    status("Loading..."); sync_buttons();
}
/* Takes ownership of the prepared request. No body is stored in history,
 * the address field, logs or a reload operation. */
static void start_form(web_form_request_t *form){
    if(!form)return;
    browser_tab_t *t=tab();browser_job_t *current=tab_job(t);
    if(current&&!current->images){status("Stop this tab's request before submitting");web_form_request_free(form);return;}
    if(current){
        char *url=strdup(form->url);if(!url){web_form_request_free(form);status("Out of memory");return;}
        free(current->next_location);web_form_request_free(current->next_form);
        current->next_location=url;current->next_form=form;current->next_local=0;current->next_index=-1;current->next_scripting=scripting;
        job_cancel(current);gui_text_field_set_text(&address,url);status("Submitting form...");return;
    }
    browser_job_t *j=free_job();if(!j){web_form_request_free(form);status("Three tabs are already loading");return;}
    if(job_start_request(j,t,form->url,0,-1,scripting,window_metrics(t),form)){web_form_request_free(form);status("Cannot start form request");return;}
    /* The worker may already have destroyed form; use the copied action. */
    gui_text_field_set_text(&address,j->location);status("Submitting form...");sync_buttons();
}
static void go(void *unused) {
    (void)unused;
    char *url = web_url(NULL,address_text);
    if(!url && !strstr(address_text,"://") && !strchr(address_text,' ')) {
        char candidate[WEB_URL_MAX+1];
        int n=snprintf(candidate,sizeof(candidate),"https://%s",address_text);
        if(n>0 && n<(int)sizeof(candidate)) url=web_url(NULL,candidate);
    }
    if(!url) { status("Only HTTP and HTTPS addresses are accepted"); return; }
    start(url,0,-1); free(url);
}
static void history(int i) {
    browser_tab_t *t=tab();
    if(i>=0 && i<t->count) start(t->history[i].location,t->history[i].local,i);
}
static void back(void *u) { (void)u; history(tab()->current-1); }
static void forward(void *u) { (void)u; history(tab()->current+1); }
static void reload(void *u) { (void)u; history(tab()->current); }
static void stop(void *u) {
    (void)u;browser_job_t *j=tab_job(tab());
    if(j){free(j->next_location);j->next_location=NULL;web_form_request_free(j->next_form);j->next_form=NULL;job_cancel(j);status("Cancelling...");}
}
static void reload_or_stop(void *u){if(tab_job(tab()))stop(u);else reload(u);}
static void page_status(browser_tab_t *t){
    if(t->http_status)snprintf(t->status,sizeof(t->status),"HTTP %ld%s; doc %llums; images %llums%s; %u resource / %u script failures",
        t->http_status,t->page.truncated?" (truncated)":"",(unsigned long long)t->document_ms,(unsigned long long)t->image_ms,
        t->images_stopped?" (stopped)":"",t->page.resources_failed,t->page.script_errors);
    else snprintf(t->status,sizeof(t->status),"Local document; %u script failures",t->page.script_errors);
    const char *diagnostic=web_page_script_diagnostic(&t->page);
    if(diagnostic){size_t n=strlen(t->status);snprintf(t->status+n,sizeof(t->status)-n,"; %.150s",diagnostic);}
}
static void finish_job(browser_job_t *j) {
    if(!job_finished(j))return;
    job_join(j);
    browser_tab_t *t=j->tab;
    if(j->discard){job_clear(j);tab_destroy(t);return;}
    if(j->images) {
        long http=j->status;
        uint64_t elapsed=j->started_ms && j->ready_ms>=j->started_ms?j->ready_ms-j->started_ms:0;
        int cancelled=__atomic_load_n(&j->cancel,__ATOMIC_ACQUIRE);
        char *next=j->next_location;j->next_location=NULL;
        web_form_request_t *next_form=j->next_form;j->next_form=NULL;
        int local=j->next_local,index=j->next_index,js=j->next_scripting;
        job_clear(j);
        if(next) {
            if(job_start_request(j,t,next,local,index,js,window_metrics(t),next_form)){web_form_request_free(next_form);snprintf(t->status,sizeof(t->status),"Cannot start loader");}
            else snprintf(t->status,sizeof(t->status),"Loading...");
            free(next);
        } else {
            web_form_request_free(next_form);
            if(view.tab==t)browser_forms_clear(&view);
            if(web_page_refresh_cached(&t->page,t->session)>0)t->layout_valid=0;
            t->http_status=http;t->image_ms=elapsed;t->images_stopped=cancelled;page_status(t);
        }
        if(t==tab()) {
            if(tab_job(t))show_tab();
            else {
                /* Do not overwrite text typed into the address bar while
                 * background images were loading. */
                snprintf(status_text,sizeof(status_text),"%s",t->status);
                gui_status_bar_set_text(&status_bar,status_text);
                reflow();sync_buttons();
            }
        }
        return;
    }
    int committed=0;long http=j->status;int local=j->local;
    if(__atomic_load_n(&j->cancel,__ATOMIC_ACQUIRE)) snprintf(t->status,sizeof(t->status),"Cancelled");
    else if(!j->success) snprintf(t->status,sizeof(t->status),"%s",j->error[0]?j->error:"Load failed");
    else if(tab_commit(t,j->effective,j->local,j->index))
        snprintf(t->status,sizeof(t->status),"Out of memory");
    else {
        if(view.tab==t) browser_forms_clear(&view);
        browser_fonts_clear(t);web_page_free(&t->page); web_layout_free(&t->layout);t->layout_valid=0;
        t->page=j->page; j->page=(web_page_t){0};committed=1;
        t->document_ms=j->started_ms && j->ready_ms>=j->started_ms?j->ready_ms-j->started_ms:0;
        t->offset=0; t->selected=-1; t->fragment_pending=1;
        snprintf(t->label,sizeof(t->label),"%.60s",t->page.title);
        t->http_status=j->local?0:j->status;t->image_ms=0;t->images_stopped=0;page_status(t);
    }
    job_clear(j);
    if(committed && !local && job_start_images(j,t,http)>0) {
        size_t n=strlen(t->status);snprintf(t->status+n,sizeof(t->status)-n,"; loading images");
    }
    gui_widget_invalidate(&tabs.widget);if(t==tab())show_tab();
}
static void finish(void){for(int i=0;i<TAB_MAX;i++)finish_job(&jobs[i]);}
static void navigate_link(const char *url) { start(url,0,-1); }
static void copy_document(void) {
    browser_tab_t *t=tab();
    size_t size=t->page.text_size+t->page.count;
    if(!size) return;
    char *s=malloc(size+1);
    if(!s) { status("Out of memory"); return; }
    size_t n=0;
    for(size_t i=0;i<t->page.count;i++) {
        size_t k=strlen(t->page.blocks[i].text);
        if(i && t->page.blocks[i].break_before) s[n++]='\n';
        memcpy(s+n,t->page.blocks[i].text,k); n+=k;
    }
    s[n]=0;
    if(gui_clipboard_set(s,n)) status("Cannot copy text"); else status("Document text copied");
    free(s);
}
static void chosen(const char *path, void *data) {
    (void)data;
    if(path) start(path,1,-1);
}
static void command(int id, void *data) {
    (void)data;
    static const gui_file_filter_t filters[]={{"HTML files","*.html;*.htm"},{"All files","*"}};
    switch(id) {
    case CMD_NEW: open_tab(NULL); break;
    case CMD_CLOSE: close_tab(); break;
    case CMD_OPEN: if(gui_open_file(win,NULL,filters,2,chosen,NULL)) status("Cannot open file dialog"); break;
    case CMD_QUIT: done=1; break;
    case CMD_BACK: back(NULL); break;
    case CMD_FORWARD: forward(NULL); break;
    case CMD_RELOAD: reload(NULL); break;
    case CMD_STOP: stop(NULL); break;
    case CMD_ADDRESS: gui_widget_focus(&widgets,&address.widget);address.anchor=0;address.cursor=address.length;gui_widget_invalidate(&address.widget);break;
    case CMD_COPY: copy_document(); break;
    case CMD_ZOOM_IN: if(tab()->zoom<2){tab()->zoom++; reflow();} break;
    case CMD_ZOOM_OUT: if(tab()->zoom>1){tab()->zoom--; reflow();} break;
    case CMD_SCRIPT_ON: scripting=1; status("Experimental JS enabled for next navigation; no sandbox"); break;
    case CMD_SCRIPT_OFF: scripting=0; status("JS disabled for next navigation"); break;
    }
}
static unsigned command_state(int id,void *data) {
    (void)data;
    switch(id) {
    case CMD_OPEN: return navigating(tab())?GUI_MENU_DISABLED:0;
    case CMD_SCRIPT_ON: return scripting?GUI_MENU_DISABLED:0;
    case CMD_SCRIPT_OFF: return scripting?0:GUI_MENU_DISABLED;
    case CMD_BACK: return back_button.disabled?GUI_MENU_DISABLED:0;
    case CMD_FORWARD: return forward_button.disabled?GUI_MENU_DISABLED:0;
    case CMD_RELOAD: return navigating(tab()) || tab()->current<0?GUI_MENU_DISABLED:0;
    case CMD_STOP: return tab_job(tab())?0:GUI_MENU_DISABLED;
    case CMD_NEW: return count>=TAB_MAX?GUI_MENU_DISABLED:0;
    case CMD_ZOOM_IN: return tab()->zoom>=2?GUI_MENU_DISABLED:0;
    case CMD_ZOOM_OUT: return tab()->zoom<=1?GUI_MENU_DISABLED:0;
    default: return 0;
    }
}
static void browser_menu(void *unused) {
    (void)unused;
    static const gui_menu_item_t items[]={
        {"New tab","Ctrl+T",CMD_NEW,0},{"Close tab","Ctrl+W",CMD_CLOSE,0},
        {"Open HTML file","Ctrl+O",CMD_OPEN,0},GUI_MENU_SEP,
        {"Reload","Ctrl+R",CMD_RELOAD,0},{"Stop","Esc",CMD_STOP,0},
        {"Zoom in","Ctrl++",CMD_ZOOM_IN,0},{"Zoom out","Ctrl+-",CMD_ZOOM_OUT,0},
        {"Copy document text","Ctrl+Shift+C",CMD_COPY,0},GUI_MENU_SEP,
        {"Enable experimental JavaScript",NULL,CMD_SCRIPT_ON,0},
        {"Disable JavaScript",NULL,CMD_SCRIPT_OFF,0},GUI_MENU_SEP,
        {"Exit","Ctrl+Q",CMD_QUIT,0}
    };
    gui_rect_t r=gui_widget_window_bounds(&menu_button.widget);
    gui_menu_open_state(win,r.x,r.y+r.h,items,(int)(sizeof(items)/sizeof(items[0])),command,command_state,NULL);
}
static int shortcut(gui_widget_t *w,const gui_event_t *e,unsigned phase,void *data) {
    (void)w;(void)phase;(void)data;
    if(e->type==GUI_MOTION||e->type==GUI_BUTTON||e->type==GUI_WHEEL){css_input_pending=1;css_x=e->x;css_y=e->y;if(e->type==GUI_BUTTON&&e->code==BTN_LEFT){css_pressed=!!e->value;css_keyboard=0;}}
    if(e->type!=GUI_KEY || e->value!=1)return 0;
    css_keyboard=1;css_input_pending=1;
    int id=0,ctrl=e->mods&INPUT_MOD_CTRL,alt=e->mods&INPUT_MOD_ALT,shift=e->mods&INPUT_MOD_SHIFT;
    if(ctrl && !alt) {
        switch(e->code) {
        case KC_T:id=CMD_NEW;break;case KC_W:id=CMD_CLOSE;break;case KC_O:id=CMD_OPEN;break;
        case KC_Q:id=CMD_QUIT;break;case KC_L:id=CMD_ADDRESS;break;case KC_R:id=CMD_RELOAD;break;
        case KC_EQUAL:case KC_KPPLUS:id=CMD_ZOOM_IN;break;
        case KC_MINUS:case KC_KPMINUS:id=CMD_ZOOM_OUT;break;
        case KC_C:if(shift)id=CMD_COPY;break;
        }
    } else if(alt && !ctrl) {
        if(e->code==KC_LEFT)id=CMD_BACK;else if(e->code==KC_RIGHT)id=CMD_FORWARD;
    } else if(!ctrl && !alt) {
        if(e->code==KC_F5)id=CMD_RELOAD;
        else if(e->code==KC_ESC && tab_job(tab()))id=CMD_STOP;
    }
    if(!id)return 0;
    /* Commands may detach form widgets; run them after the event route returns. */
    pending_command=id;return 1;
}
static void draw(gui_window_t *w,gui_renderer_t *r) {
    gui_render_fill(r,(gui_rect_t){0,0,w->canvas.width,w->canvas.height},BG);
    gui_widgets_paint(&widgets,r);
}
static void event(const gui_event_t *e,void *unused) {
    (void)unused;
    if(e->type==GUI_CLOSE) done=1;
    if(e->type==GUI_FOCUS && !e->value){css_input_pending=1;css_x=css_y=-1;css_pressed=0;view.scroll_drag=view.scroll_press=view.content_press=0;gui_widget_invalidate(&view.widget);}

}
static void place(gui_widget_t *w,gui_edge_t l,gui_edge_t t,gui_edge_t r,gui_edge_t b) {
    gui_widget_place(w,(gui_place_t){l,t,r,b}); gui_widget_attach(&widgets.root,w);
}
static void button(gui_button_t *b,const char *icon,int x,int width,void (*fn)(void *)) {
    gui_button_init_variant(b,(gui_rect_t){0},NULL,GUI_BUTTON_GHOST,fn,NULL);
    gui_button_set_icon(b,icon);
    place(&b->widget,GUI_START(x),GUI_START(TOOL+4),GUI_START(x+width),GUI_START(CONTENT-4));
}
int main(int argc,char **argv) {
    if(web_init()) return 1;
    if(gui_connect()<0) { web_shutdown(); return 1; }
    win=gui_create("Web Browser",920,650,0);
    if(!win) { gui_disconnect(); web_shutdown(); return 1; }
    (void)gui_subscribe_window_metrics(win);
    gui_widgets_init(&widgets,win,&redraw);
    gui_panel_init(&top_panel,BAR,gui_theme_default()->colors[GUI_COLOR_BORDER],GUI_PANEL_BOTTOM);
    gui_status_bar_init(&status_bar,(gui_rect_t){0},status_text,NULL,0);
    place(&top_panel.widget,GUI_START(0),GUI_START(0),GUI_END(0),GUI_START(CONTENT));
    place(&status_bar.widget,GUI_START(0),GUI_END(-STATUS),GUI_END(0),GUI_END(0));
    if(gui_event_listen(&shortcuts,&widgets.root,GUI_EVENT_CAPTURE|GUI_EVENT_TARGET,shortcut,NULL)) {
        gui_destroy(win);gui_disconnect();web_shutdown();return 1;
    }
    gui_tabs_init(&tabs,tab_changed,NULL);
    gui_tabs_set_actions(&tabs,tabs_add,tabs_close);
    tabs.widget.context_menu=tab_context;
    place(&tabs.widget,GUI_START(0),GUI_START(TOP),GUI_END(0),GUI_START(TOOL));
    button(&back_button,"arrow-left",5,34,back);button(&forward_button,"arrow-right",41,34,forward);
    button(&reload_button,"refresh",77,34,reload_or_stop);
    gui_text_field_init(&address,(gui_rect_t){0},address_text,sizeof(address_text),0);
    address.activate=go; address.placeholder="Enter a web address";
    address.background=gui_theme_default()->colors[GUI_COLOR_SURFACE];
    place(&address.widget,GUI_START(118),GUI_START(TOOL+5),GUI_END(-48),GUI_START(CONTENT-5));
    gui_button_init_variant(&menu_button,(gui_rect_t){0},"...",GUI_BUTTON_GHOST,browser_menu,NULL);
    place(&menu_button.widget,GUI_END(-42),GUI_START(TOOL+4),GUI_END(-5),GUI_START(CONTENT-4));
    browser_view_init(&view,navigate_link); view.report=status;view.navigate_form=start_form;
    place(&view.widget,GUI_START(0),GUI_START(CONTENT),GUI_END(0),GUI_END(-STATUS));
    gui_image_init(&picture,(gui_rect_t){0},NULL,0,0,GUI_IMAGE_CONTAIN,BG);
    place(&picture.widget,GUI_START(0),GUI_START(CONTENT),GUI_END(0),GUI_END(-STATUS));
    gui_widget_set_hidden(&picture.widget,1);
    open_tab(NULL);
    int result=count?0:-1;
    int arg=1;
    if(argc>1 && !strcmp(argv[1],"--javascript")) { scripting=1; arg++; }
    if(count && argc>arg) {
        if(argv[arg][0]=='/') start(argv[arg],1,-1);
        else { gui_text_field_set_text(&address,argv[arg]); go(NULL); }
    }
    gui_renderer_t renderer; gui_renderer_init_software(&renderer,&win->canvas);
    gui_app_t app; gui_app_init(&app); gui_app_window_t window={0};
    if(!result) result=gui_app_add_window(&app,&window,&widgets,&renderer,draw,event,NULL,GUI_APP_AUTO_RESIZE);
    while(!result && !done) {
        finish();
        if(!navigating(tab())){web_window_metrics_t m=window_metrics(tab());web_page_window_metrics(&tab()->page,&m,tab()->offset,tab()->zoom);}
        unsigned previous_errors=tab()->page.script_errors;
        if(!navigating(tab()) && web_page_tick_layout(&tab()->page,tab()->session,tab()->layout_valid?&tab()->layout:NULL,tab()->offset,tab()->zoom)>0) {
            tab()->layout_valid=0;
            snprintf(tab()->label,sizeof(tab()->label),"%.60s",tab()->page.title);
            gui_set_title(win,tab()->label); gui_widget_invalidate(&tabs.widget); reflow();
        }
        if(!navigating(tab()))apply_script_scroll(tab());
        if(tab()->page.script_errors!=previous_errors) {
            page_status(tab());
            snprintf(status_text,sizeof(status_text),"%s",tab()->status);
            gui_status_bar_set_text(&status_bar,status_text);
        }
        if(last_width!=win->canvas.width)reflow();
        else if(last_height!=win->canvas.height)reflow();
        if(web_layout_animate(&tab()->layout,(uint64_t)(mx_clock_get_monotonic()/1000000))){browser_forms_sync(&view);gui_widget_invalidate(&view.widget);}
        int wait=(running()||tab()->layout.animated)?20:-1;
        int script_wait=navigating(tab())?-1:web_page_script_wait(&tab()->page);
        if(script_wait>=0&&(wait<0||script_wait<wait))wait=script_wait;
        /* A ready script is handled on the next pass, not a busy GUI poll. */
        if(wait==0)wait=1;
        if(gui_app_step(&app,NULL,0,wait)<0)result=-1;
        if(css_input_pending&&!navigating(tab())&&view.tab==tab()){
            css_input_pending=0;
            size_t h=widgets.active?browser_view_hit(&view,css_x,css_y):SIZE_MAX;
            size_t f=widgets.active?browser_forms_focus_block(&view):SIZE_MAX;
            if(web_page_interaction(&tab()->page,tab()->session,h,css_pressed?h:SIZE_MAX,f,css_keyboard)>0){tab()->layout_valid=0;reflow();}
        }
        if(pending_command){int id=pending_command;pending_command=0;if(!command_state(id,NULL))command(id,NULL);}
    }
    for(int i=0;i<TAB_MAX;i++)if(jobs[i].active)job_cancel(&jobs[i]);
    for(int i=0;i<TAB_MAX;i++)if(jobs[i].active){browser_tab_t *t=jobs[i].discard?jobs[i].tab:NULL;job_clear(&jobs[i]);if(t)tab_destroy(t);}
    gui_event_unlisten(&shortcuts);browser_forms_destroy(&view);gui_app_remove_window(&window);
    gui_file_dialog_close(); gui_menu_close();
    while(widgets.root.children) gui_widget_detach(widgets.root.children);
    for(int i=0;i<count;i++) tab_destroy(pages[i]);
    gui_renderer_destroy(&renderer); gui_destroy(win); gui_disconnect(); web_shutdown();
    return result<0?1:0;
}
