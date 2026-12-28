/* Native HTML reader browser: UI and network worker are deliberately separate. */
#include "browser.h"
#include <gui_app.h>
#include <gui_controls.h>
#include <gui_text.h>
#include <gui_edit.h>
#include <gui_menubar.h>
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
#define BAR 0x202c3c
#define FG 0xe9eff8

static gui_window_t *win;
static gui_widgets_t widgets;
static gui_redraw_t redraw;
static gui_menubar_t menu;
static gui_tabs_t tabs;
static gui_text_field_t address;
static gui_button_t back_button, forward_button, reload_button, stop_button, go_button, new_button;
static gui_list_view_t view;
static gui_image_t picture;
static gui_label_t status_label;
static char address_text[WEB_URL_MAX+1];
static char status_text[256];
static browser_tab_t *pages[TAB_MAX];
static browser_job_t job;
static int active, count, done, last_width;
static browser_tab_t *tab(void) { return pages[active]; }

enum { CMD_NEW=100, CMD_CLOSE, CMD_OPEN, CMD_QUIT, CMD_BACK, CMD_FORWARD,
       CMD_RELOAD, CMD_STOP, CMD_ADDRESS, CMD_COPY, CMD_ZOOM_IN, CMD_ZOOM_OUT };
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
    {"Zoom &in",NULL,CMD_ZOOM_IN,0},{"Zoom &out",NULL,CMD_ZOOM_OUT,0}
};
static const gui_menubar_menu_t menus[] = {
    GUI_MENUBAR_MENU("&File",file_menu), GUI_MENUBAR_MENU("&Navigate",nav_menu),
    GUI_MENUBAR_MENU("&View",view_menu)
};

static void status(const char *s) {
    if(!count) return;
    snprintf(tab()->status, sizeof(tab()->status), "%s", s);
    snprintf(status_text, sizeof(status_text), "%s", tab()->status);
    gui_widget_invalidate(&status_label.widget);
}
static int measure(const char *s, int scale, void *ctx) {
    browser_tab_t *t = ctx;
    return gui_text_width_shaped(s, scale*t->zoom);
}
static void update_list(void) {
    browser_tab_t *t = tab();
    int row_height = 34*t->zoom;
    int old_count=view.count, old_offset=view.offset, old_selected=view.selected, old_height=view.row_height;
    view.row_height = row_height;
    gui_list_view_update(&view, (int)t->layout.count, t->offset, t->selected);
    t->offset = view.offset;
    if(old_count!=view.count || old_offset!=view.offset || old_selected!=view.selected || old_height!=row_height)
        gui_widget_invalidate(&view.widget);
}
static void reflow(void) {
    browser_tab_t *t = tab();
    int width = win->canvas.width-32;
    if(width < 1) width = 1;
    web_layout_free(&t->layout);
    if(web_layout(&t->page, width, measure, t, &t->layout)) status("Cannot lay out document");
    t->selected = -1;
    last_width = win->canvas.width;
    picture.rgba=t->page.image.rgba; picture.width=t->page.image.width; picture.height=t->page.image.height;
    gui_widget_set_hidden(&picture.widget,!picture.rgba); gui_widget_set_hidden(&view.widget,!!picture.rgba);
    gui_widget_invalidate(&picture.widget); gui_widget_invalidate(&view.widget);
    update_list();
}
static void sync_buttons(void) {
    browser_tab_t *t = tab();
    back_button.disabled = job.active || t->current <= 0;
    forward_button.disabled = job.active || t->current+1 >= t->count;
    reload_button.disabled = job.active || t->current < 0;
    stop_button.disabled = !job.active;
    go_button.disabled = job.active;
    gui_widget_invalidate(&back_button.widget); gui_widget_invalidate(&forward_button.widget);
    gui_widget_invalidate(&reload_button.widget); gui_widget_invalidate(&stop_button.widget);
    gui_widget_invalidate(&go_button.widget);
}
static void show_tab(void) {
    browser_tab_t *t = tab();
    const history_entry_t *e = tab_location(t);
    gui_text_field_set_text(&address, e ? e->location : "");
    snprintf(status_text, sizeof(status_text), "%s", t->status);
    gui_widget_invalidate(&status_label.widget);
    gui_set_title(win, t->label);
    reflow(); sync_buttons();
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
static void close_tab(void) {
    if(job.active) { status("Stop the active request before closing a tab"); return; }
    if(count == 1) { done = 1; return; }
    tab_destroy(tab());
    for(int i=active; i+1<count; i++) { pages[i]=pages[i+1]; tabs.labels[i]=pages[i]->label; }
    count--; tabs.count=count; tabs.labels[count]=NULL; pages[count]=NULL;
    if(active >= count) active=count-1;
    tabs.selected=active; gui_widget_invalidate(&tabs.widget); show_tab();
}

static void start(const char *location, int local, int index) {
    if(job.active) { status("A request is already running"); return; }
    if(job_start(&job,tab(),location,local,index)) { status("Cannot start loader"); return; }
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
        web_page_free(&t->page); web_layout_free(&t->layout);
        t->page=job.page; job.page=(web_page_t){0};
        t->offset=0; t->selected=-1;
        snprintf(t->label,sizeof(t->label),"%.60s",t->page.title);
        if(job.local) snprintf(t->status,sizeof(t->status),"Local document%s",t->page.truncated?" (truncated)":"");
        else snprintf(t->status,sizeof(t->status),"HTTP %ld%s",job.status,t->page.truncated?" (truncated)":"");
    }
    job_clear(&job);
    gui_widget_invalidate(&tabs.widget); show_tab();
}
static void paint_row(gui_renderer_t *r, gui_rect_t b, int index, int selected) {
    browser_tab_t *t=tab();
    if(index<0 || (size_t)index>=t->layout.count) return;
    web_line_t line=t->layout.lines[index];
    web_block_t *block=&t->page.blocks[line.block];
    char s[256]; size_t n=line.length;
    if(n>=sizeof(s)) n=sizeof(s)-1;
    memcpy(s,block->text+line.start,n); s[n]=0;
    int scale=block->scale*t->zoom, y=b.y+(b.h-scale*16)/2;
    if(selected) gui_render_fill(r,b,0xe3eefc);
    if(b.w>30) gui_render_text_shaped(r,b.x+14,y,b.w-28,s,block->color,scale);
    if(block->href && b.w>30) {
        int w=gui_text_width_shaped(s,scale);
        if(w>b.w-28) w=b.w-28;
        if(w>0) gui_render_fill(r,(gui_rect_t){b.x+14,y+scale*15,w,1},block->color);
    }
}
static void select_row(int index) {
    browser_tab_t *t=tab();
    if(index<0 || (size_t)index>=t->layout.count) return;
    web_block_t *block=&t->page.blocks[t->layout.lines[index].block];
    if(block->href) start(block->href,0,-1);
    else { t->selected=index; update_list(); }
}
static void copy_document(void) {
    browser_tab_t *t=tab();
    size_t size=t->page.text_size+t->page.count;
    if(!size) return;
    char *s=malloc(size+1);
    if(!s) { status("Out of memory"); return; }
    size_t n=0;
    for(size_t i=0;i<t->page.count;i++) {
        size_t k=strlen(t->page.blocks[i].text);
        memcpy(s+n,t->page.blocks[i].text,k); n+=k; s[n++]='\n';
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
    }
}
static unsigned command_state(int id,void *data) {
    (void)data;
    switch(id) {
    case CMD_CLOSE: case CMD_OPEN: return job.active?GUI_MENU_DISABLED:0;
    case CMD_BACK: return back_button.disabled?GUI_MENU_DISABLED:0;
    case CMD_FORWARD: return forward_button.disabled?GUI_MENU_DISABLED:0;
    case CMD_RELOAD: return reload_button.disabled?GUI_MENU_DISABLED:0;
    case CMD_STOP: return stop_button.disabled?GUI_MENU_DISABLED:0;
    default: return 0;
    }
}
static void draw(gui_window_t *w,gui_renderer_t *r) {
    gui_render_fill(r,(gui_rect_t){0,0,w->canvas.width,w->canvas.height},BG);
    gui_render_fill(r,(gui_rect_t){0,0,w->canvas.width,CONTENT},BAR);
    gui_render_fill(r,(gui_rect_t){0,w->canvas.height-STATUS,w->canvas.width,STATUS},BAR);
    gui_widgets_paint(&widgets,r);
}
static void event(const gui_event_t *e,void *unused) {
    (void)unused;
    if(e->type==GUI_CLOSE) done=1;
    else if(e->type==GUI_WHEEL && e->y>=CONTENT) {
        int64_t v=(int64_t)tab()->offset-(int64_t)e->value*3;
        tab()->offset=v<0?0:v>WEB_LINE_MAX?(int)WEB_LINE_MAX:(int)v;
        update_list();
    } else if(e->type==GUI_KEY && e->value) {
        if(e->code==KC_PAGEDOWN || e->code==KC_PAGEUP) {
            int step=win->canvas.height/view.row_height;
            tab()->offset+=e->code==KC_PAGEDOWN?step:-step;
            if(tab()->offset<0) tab()->offset=0;
            update_list();
        }
    }
}
static void place(gui_widget_t *w,gui_edge_t l,gui_edge_t t,gui_edge_t r,gui_edge_t b) {
    gui_widget_place(w,(gui_place_t){l,t,r,b}); gui_widget_attach(&widgets.root,w);
}
static void button(gui_button_t *b,const char *s,int x,int width,void (*fn)(void *)) {
    gui_button_init(b,(gui_rect_t){0},s,0x33465b,FG,0x536c87,fn,NULL);
    place(&b->widget,GUI_START(x),GUI_START(TOOL+4),GUI_START(x+width),GUI_START(CONTENT-4));
}
int main(int argc,char **argv) {
    if(web_init()) return 1;
    if(gui_connect()<0) { web_shutdown(); return 1; }
    win=gui_create("Web Browser",920,650,0);
    if(!win) { gui_disconnect(); web_shutdown(); return 1; }
    gui_widgets_init(&widgets,win,&redraw);
    gui_menubar_init(&menu,menus,3,command,NULL); menu.state=command_state;
    if(gui_menubar_attach(&widgets,&menu)<0) { gui_destroy(win); gui_disconnect(); web_shutdown(); return 1; }
    gui_tabs_init(&tabs,tab_changed,NULL);
    place(&tabs.widget,GUI_START(0),GUI_START(TOP),GUI_END(-38),GUI_START(TOOL));
    gui_button_init(&new_button,(gui_rect_t){0},"+",0x33465b,FG,0x536c87,open_tab,NULL);
    place(&new_button.widget,GUI_END(-36),GUI_START(TOP+2),GUI_END(-4),GUI_START(TOOL-2));
    button(&back_button,"<",4,30,back); button(&forward_button,">",38,30,forward);
    button(&reload_button,"Reload",72,62,reload); button(&stop_button,"Stop",138,50,stop);
    gui_text_field_init(&address,(gui_rect_t){0},address_text,sizeof(address_text),0);
    address.activate=go; address.placeholder="https://example.com";
    place(&address.widget,GUI_START(192),GUI_START(TOOL+4),GUI_END(-52),GUI_START(CONTENT-4));
    gui_button_init(&go_button,(gui_rect_t){0},"Go",0x33465b,FG,0x536c87,go,NULL);
    place(&go_button.widget,GUI_END(-48),GUI_START(TOOL+4),GUI_END(-4),GUI_START(CONTENT-4));
    gui_list_view_init(&view,34,paint_row,select_row);
    view.stripe=BG; view.selection=0xe3eefc; view.scrollbar=1; view.track=0xe8edf3; view.thumb=0x8796a8;
    place(&view.widget,GUI_START(0),GUI_START(CONTENT),GUI_END(0),GUI_END(-STATUS));
    gui_image_init(&picture,(gui_rect_t){0},NULL,0,0,GUI_IMAGE_CONTAIN,BG);
    place(&picture.widget,GUI_START(0),GUI_START(CONTENT),GUI_END(0),GUI_END(-STATUS));
    gui_widget_set_hidden(&picture.widget,1);
    gui_label_init(&status_label,(gui_rect_t){0},status_text,FG);
    place(&status_label.widget,GUI_START(8),GUI_END(-STATUS+4),GUI_END(-8),GUI_END(-2));
    open_tab(NULL);
    int result=count?0:-1;
    if(count && argc>1) {
        if(argv[1][0]=='/') start(argv[1],1,-1);
        else { gui_text_field_set_text(&address,argv[1]); go(NULL); }
    }
    gui_renderer_t renderer; gui_renderer_init_software(&renderer,&win->canvas);
    gui_app_t app; gui_app_init(&app); gui_app_window_t window={0};
    if(!result) result=gui_app_add_window(&app,&window,&widgets,&renderer,draw,event,NULL,GUI_APP_AUTO_RESIZE);
    while(!result && !done) {
        finish();
        if(last_width!=win->canvas.width) reflow(); else update_list();
        if(gui_app_step(&app,NULL,0,job.active?50:-1)<0) result=-1;
    }
    job_clear(&job); gui_app_remove_window(&window);
    gui_file_dialog_close(); gui_menu_close();
    while(widgets.root.children) gui_widget_detach(widgets.root.children);
    for(int i=0;i<count;i++) tab_destroy(pages[i]);
    gui_renderer_destroy(&renderer); gui_destroy(win); gui_disconnect(); web_shutdown();
    return result<0?1:0;
}
