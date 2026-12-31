#include <gui_status_bar.h>
#include <gui_theme.h>
/* Native HTML reader browser: UI and network worker are deliberately separate. */
#include "browser.h"
#include <gui_app.h>
#include <gui_controls.h>
#include <gui_text.h>
#include <gui_edit.h>
#include <gui_menubar.h>
#include <gui_menu.h>
#include <gui_file_dialog.h>
#include <input.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define TOP GUI_MENUBAR_HEIGHT
#define TOOL (TOP+32)
#define CONTENT (TOOL+36)
#define STATUS 24
#define BG 0xffffff
#define BAR (gui_theme_default()->colors[GUI_COLOR_SURFACE])
#define FG (gui_theme_default()->colors[GUI_COLOR_TEXT])

static gui_window_t *win;
static gui_widgets_t widgets;
static gui_redraw_t redraw;
static gui_menubar_t menu;
static gui_panel_t top_panel;
static gui_status_bar_t status_bar;
static gui_tabs_t tabs;
static gui_text_field_t address;
static gui_button_t back_button, forward_button, reload_button, stop_button, go_button;
static browser_view_t view;
static gui_image_t picture;
static char address_text[WEB_URL_MAX+1];
static char status_text[256];
static browser_tab_t *pages[TAB_MAX];
static browser_job_t job;
static int active, count, done, last_width, scripting;
static browser_tab_t *tab(void) { return pages[active]; }

enum { CMD_NEW=100, CMD_CLOSE, CMD_OPEN, CMD_QUIT, CMD_BACK, CMD_FORWARD,
       CMD_RELOAD, CMD_STOP, CMD_ADDRESS, CMD_COPY, CMD_ZOOM_IN, CMD_ZOOM_OUT, CMD_SCRIPT_ON, CMD_SCRIPT_OFF };
static const gui_menu_item_t file_menu[] = {
    {"&New tab","Ctrl+T",CMD_NEW,0},{"&Close tab","Ctrl+W",CMD_CLOSE,0},
    {"&Open HTML file","Ctrl+O",CMD_OPEN,0},GUI_MENU_SEP,{"&Quit","Ctrl+Q",CMD_QUIT,0}
};
static const gui_menu_item_t nav_menu[] = {
    {"&Back","Alt+Left",CMD_BACK,0},{"&Forward","Alt+Right",CMD_FORWARD,0},
    {"&Reload","F5",CMD_RELOAD,0},{"&Stop","Esc",CMD_STOP,0},{"&Address","Ctrl+L",CMD_ADDRESS,0}
};
static const gui_menu_item_t view_menu[] = {
    {"&Copy document text","Ctrl+Shift+C",CMD_COPY,0},
    {"Zoom &in",NULL,CMD_ZOOM_IN,0},{"Zoom &out",NULL,CMD_ZOOM_OUT,0},
    GUI_MENU_SEP,{"Enable experimental JS",NULL,CMD_SCRIPT_ON,0},{"Disable JavaScript",NULL,CMD_SCRIPT_OFF,0}
};
static const gui_menubar_menu_t menus[] = {
    GUI_MENUBAR_MENU("&File",file_menu), GUI_MENUBAR_MENU("&Navigate",nav_menu),
    GUI_MENUBAR_MENU("&View",view_menu)
};

static void status(const char *s) {
    if(!count) return;
    snprintf(tab()->status, sizeof(tab()->status), "%s", s);
    snprintf(status_text, sizeof(status_text), "%s", tab()->status);
    gui_status_bar_set_text(&status_bar,status_text);
}
static int measure(const char *s, int scale, void *ctx) {
    browser_tab_t *t = ctx;
    return gui_text_width_shaped(s, scale*t->zoom);
}
static void reflow(void) {
    browser_tab_t *t = tab();
    int width = win->canvas.width-30;
    if(width < 1) width = 1;
    if(!job.active || job.tab!=t) {
        if(web_page_viewport(&t->page,t->session,width/t->zoom)>0)browser_forms_clear(&view);
    }
    web_layout_free(&t->layout);
    if(web_layout_zoom(&t->page, width, t->zoom, measure, t, &t->layout)) status("Cannot lay out document");
    t->selected = -1;
    last_width = win->canvas.width;
    picture.rgba=t->page.image.rgba; picture.width=t->page.image.width; picture.height=t->page.image.height;
    gui_widget_set_hidden(&picture.widget,!picture.rgba); gui_widget_set_hidden(&view.widget,!!picture.rgba);
    gui_widget_invalidate(&picture.widget); gui_widget_invalidate(&view.widget);
    browser_view_set(&view,t);
}
static void sync_buttons(void) {
    browser_tab_t *t = tab();
    gui_button_set_disabled(&back_button,job.active || t->current <= 0);
    gui_button_set_disabled(&forward_button,job.active || t->current+1 >= t->count);
    gui_button_set_disabled(&reload_button,job.active || t->current < 0);
    gui_button_set_disabled(&stop_button,!job.active);
    gui_button_set_disabled(&go_button,job.active);
    gui_widget_invalidate(&back_button.widget); gui_widget_invalidate(&forward_button.widget);
    gui_widget_invalidate(&reload_button.widget); gui_widget_invalidate(&stop_button.widget);
    gui_widget_invalidate(&go_button.widget);
}
static void jump_fragment(const char *location);
static void show_tab(void) {
    browser_tab_t *t = tab();
    const history_entry_t *e = tab_location(t);
    gui_text_field_set_text(&address, e ? e->location : "");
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
    if(job.active && job.tab==victim)job_clear(&job);
    if(index==active)browser_forms_clear(&view);
    tab_destroy(victim);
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
    if(job.active) { status("A request is already running"); return; }
    browser_tab_t *t=tab();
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
    if(job_start(&job,tab(),location,local,index,scripting,(win->canvas.width-30)/tab()->zoom)) { status("Cannot start loader"); return; }
    gui_text_field_set_text(&address,location);
    status("Loading..."); sync_buttons();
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
static void stop(void *u) { (void)u; job_cancel(&job); if(job.active) status("Cancelling..."); }
static void finish(void) {
    if(!job_finished(&job)) return;
    job_join(&job);
    browser_tab_t *t=job.tab;
    if(__atomic_load_n(&job.cancel,__ATOMIC_ACQUIRE)) snprintf(t->status,sizeof(t->status),"Cancelled");
    else if(!job.success) snprintf(t->status,sizeof(t->status),"%s",job.error[0]?job.error:"Load failed");
    else if(tab_commit(t,job.effective,job.local,job.index))
        snprintf(t->status,sizeof(t->status),"Out of memory");
    else {
        if(view.tab==t) browser_forms_clear(&view);
        web_page_free(&t->page); web_layout_free(&t->layout);
        t->page=job.page; job.page=(web_page_t){0};
        t->offset=0; t->selected=-1; t->fragment_pending=1;
        snprintf(t->label,sizeof(t->label),"%.60s",t->page.title);
        if(job.local) snprintf(t->status,sizeof(t->status),"Local document%s",t->page.truncated?" (truncated)":"");
        else snprintf(t->status,sizeof(t->status),"HTTP %ld%s; %u resource / %u script failures",job.status,t->page.truncated?" (truncated)":"",t->page.resources_failed,t->page.script_errors);
        const char *diagnostic=web_page_script_diagnostic(&t->page);
        if(diagnostic){size_t n=strlen(t->status);snprintf(t->status+n,sizeof(t->status)-n,"; %.150s",diagnostic);}
    }
    job_clear(&job);
    gui_widget_invalidate(&tabs.widget); show_tab();
}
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
    case CMD_ADDRESS: gui_widget_focus(&widgets,&address.widget); break;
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
    case CMD_OPEN: return job.active?GUI_MENU_DISABLED:0;
    case CMD_SCRIPT_ON: return scripting?GUI_MENU_DISABLED:0;
    case CMD_SCRIPT_OFF: return scripting?0:GUI_MENU_DISABLED;
    case CMD_BACK: return back_button.disabled?GUI_MENU_DISABLED:0;
    case CMD_FORWARD: return forward_button.disabled?GUI_MENU_DISABLED:0;
    case CMD_RELOAD: return reload_button.disabled?GUI_MENU_DISABLED:0;
    case CMD_STOP: return stop_button.disabled?GUI_MENU_DISABLED:0;
    default: return 0;
    }
}
static void draw(gui_window_t *w,gui_renderer_t *r) {
    gui_render_fill(r,(gui_rect_t){0,0,w->canvas.width,w->canvas.height},BG);
    gui_widgets_paint(&widgets,r);
}
static void event(const gui_event_t *e,void *unused) {
    (void)unused;
    if(e->type==GUI_CLOSE) done=1;

}
static void place(gui_widget_t *w,gui_edge_t l,gui_edge_t t,gui_edge_t r,gui_edge_t b) {
    gui_widget_place(w,(gui_place_t){l,t,r,b}); gui_widget_attach(&widgets.root,w);
}
static void button(gui_button_t *b,const char *icon,int x,int width,void (*fn)(void *)) {
    gui_button_init_variant(b,(gui_rect_t){0},NULL,GUI_BUTTON_SECONDARY,fn,NULL);
    gui_button_set_icon(b,icon);
    place(&b->widget,GUI_START(x),GUI_START(TOOL+4),GUI_START(x+width),GUI_START(CONTENT-4));
}
int main(int argc,char **argv) {
    if(web_init()) return 1;
    if(gui_connect()<0) { web_shutdown(); return 1; }
    win=gui_create("Web Browser",920,650,0);
    if(!win) { gui_disconnect(); web_shutdown(); return 1; }
    gui_widgets_init(&widgets,win,&redraw);
    gui_panel_init(&top_panel,BAR,gui_theme_default()->colors[GUI_COLOR_BORDER],GUI_PANEL_BOTTOM);
    gui_status_bar_init(&status_bar,(gui_rect_t){0},status_text,NULL,0);
    place(&top_panel.widget,GUI_START(0),GUI_START(0),GUI_END(0),GUI_START(CONTENT));
    place(&status_bar.widget,GUI_START(0),GUI_END(-STATUS),GUI_END(0),GUI_END(0));
    gui_menubar_init(&menu,menus,3,command,NULL); menu.state=command_state;
    if(gui_menubar_attach(&widgets,&menu)<0) { gui_destroy(win); gui_disconnect(); web_shutdown(); return 1; }
    gui_tabs_init(&tabs,tab_changed,NULL);
    gui_tabs_set_actions(&tabs,tabs_add,tabs_close);
    tabs.widget.context_menu=tab_context;
    place(&tabs.widget,GUI_START(0),GUI_START(TOP),GUI_END(0),GUI_START(TOOL));
    button(&back_button,"arrow-left",4,30,back); button(&forward_button,"arrow-right",38,30,forward);
    button(&reload_button,"refresh",72,62,reload); button(&stop_button,"x",138,50,stop);
    gui_text_field_init(&address,(gui_rect_t){0},address_text,sizeof(address_text),0);
    address.activate=go; address.placeholder="https://example.com";
    place(&address.widget,GUI_START(192),GUI_START(TOOL+4),GUI_END(-52),GUI_START(CONTENT-4));
    gui_button_init_variant(&go_button,(gui_rect_t){0},"Go",GUI_BUTTON_PRIMARY,go,NULL);
    place(&go_button.widget,GUI_END(-48),GUI_START(TOOL+4),GUI_END(-4),GUI_START(CONTENT-4));
    browser_view_init(&view,navigate_link); view.report=status;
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
        unsigned previous_errors=tab()->page.script_errors;
        if(!job.active && web_page_tick(&tab()->page,tab()->session)>0) {
            snprintf(tab()->label,sizeof(tab()->label),"%.60s",tab()->page.title);
            gui_set_title(win,tab()->label); gui_widget_invalidate(&tabs.widget); reflow();
        }
        if(tab()->page.script_errors!=previous_errors) {
            const char *diagnostic=web_page_script_diagnostic(&tab()->page);
            if(diagnostic)status(diagnostic);
        }
        if(last_width!=win->canvas.width) reflow(); else browser_view_scroll(&view,0);
        if(gui_app_step(&app,NULL,0,(job.active || web_page_has_script(&tab()->page))?50:-1)<0) result=-1;
    }
    job_clear(&job); browser_forms_destroy(&view); gui_app_remove_window(&window);
    gui_file_dialog_close(); gui_menu_close();
    while(widgets.root.children) gui_widget_detach(widgets.root.children);
    for(int i=0;i<count;i++) tab_destroy(pages[i]);
    gui_renderer_destroy(&renderer); gui_destroy(win); gui_disconnect(); web_shutdown();
    return result<0?1:0;
}
