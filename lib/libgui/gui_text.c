#include <gui_text.h>
#include "gui_font_internal.h"
#include <font.h>
#include <libsys.h>
#include <unistd.h>
#include <limits.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* Only the client channel and per-face VMOs are owned by this lookup. */
static gui_font_t *find_font(mx_handle_t registry, int terminal, int tries) {
    font_client_t client = { MX_HANDLE_INVALID };
    for(int i = 1; ; i++) {
        mx_status_t status = font_connect(registry, &client);
        if(status == MX_OK) break;
        if(status != MX_ERR_NOT_FOUND || i >= tries) return NULL;
        if(mx_nanosleep(MX_MSEC(10)) != MX_OK) return NULL;
    }
    font_info_t page[FONT_PAGE_SIZE];
    uint32_t start = 0, count, total, next;
    gui_font_t *best = NULL;
    int score = -1, gone = 0;
    do {
        if(font_list(&client, start, page, FONT_PAGE_SIZE, &count, &total, &next) != MX_OK)
            break;
        for(uint32_t i = 0; i < count && !gone; i++) {
            mx_handle_t vmo;
            gui_font_t *candidate;
            mx_status_t status = font_open(&client, page[i].id, &vmo, NULL);
            /* An answer that comes too late would be taken for the next one */
            gone = status == MX_ERR_TIMED_OUT || status == MX_ERR_PEER_CLOSED;
            if(status != MX_OK) continue;
            int result = gui_font_create_from_vmo(&candidate, vmo, 12);
            mx_handle_close(vmo);
            if(result != GUI_FONT_OK) continue;
            int rank = gui_font_preference(candidate, terminal);
            if(rank > score) {
                gui_font_destroy(best);
                best = candidate;
                score = rank;
                if(score == 3) break;
            } else {
                gui_font_destroy(candidate);
            }
        }
        if(gone || score == 3 || !count || next <= start) break;
        start = next;
    } while(start < total);
    font_disconnect(&client);
    return best;
}

#define FIRST_TRIES     50          /* fontd may be starting: half a second */
#define RETRY_MIN       MX_SEC(2)
#define RETRY_MAX       MX_SEC(60)

gui_font_t *gui_font_load(mx_handle_t registry, int terminal) {
    return find_font(registry, terminal, FIRST_TRIES);
}

/* A font this process looks for when it first needs it. Rendering never
 * sleeps to retry service discovery; explicit gui_font_load can wait at boot. */
typedef struct {
    gui_font_t *font;
    int terminal;
    mx_time_t retry;                /* 0: never asked */
    mx_duration_t pause;
} shared_font_t;

static gui_font_t *shared_font(shared_font_t *f) {
    mx_handle_t root;
    if(f->font || (f->retry && mx_clock_get_monotonic() < f->retry)) return f->font;
    if(mx_svc_root(&root) == MX_OK)
        f->font = find_font(root, f->terminal, 1);
    if(!f->font && !f->retry)
        fprintf(stderr, "No usable font in /config/fontd or /assets/fonts\n");
    f->pause = !f->retry ? RETRY_MIN : f->pause < RETRY_MAX / 2 ? f->pause * 2 : RETRY_MAX;
    f->retry = mx_deadline_after(f->pause);
    return f->font;
}

static shared_font_t system_shared, terminal_shared = {.terminal = 1};
#define system_font system_shared.font

static int load_system_font(void) {
    return shared_font(&system_shared) != NULL;
}

gui_font_t *gui_terminal_font(void) {
    return shared_font(&terminal_shared);
}

int gui_system_font_available(void) {
    return load_system_font();
}

int gui_system_font_draw(gui_canvas_t *canvas, int x, int baseline,
                         const char *utf8, uint32_t color, uint32_t pixel_size) {
    if(!canvas || !utf8 || !pixel_size || !load_system_font())
        return -1;
    if(gui_font_set_size(system_font, pixel_size) != GUI_FONT_OK)
        return -1;
    return gui_font_draw(system_font, canvas, x, baseline, utf8, color);
}

/* Text boxes start at the top of the em square, the baseline is at
 * y + size; leave room below it for descenders (about a quarter em). */
static int text_box_height(int size) {
    return size + (size + 2) / 3;
}

static int text_pixel_size(int scale) {
    if(scale < 1) scale = 1;
    if(scale > 256) scale = 256;
    return scale * 12;
}

int gui_text_width(const char *text, int scale) {
    return gui_text_width_px(text, text_pixel_size(scale));
}

int gui_text_width_px(const char *text, uint32_t pixel_size) {
    if(!text || !pixel_size || !load_system_font() ||
       gui_font_set_size(system_font, pixel_size) != GUI_FONT_OK)
        return 0;
    return gui_font_width(system_font, text);
}

int gui_canvas_text_px(gui_canvas_t *canvas, int x, int y, const char *text,
                       uint32_t color, uint32_t pixel_size) {
    if(!canvas || !text || !pixel_size || pixel_size > INT_MAX ||
       y > INT_MAX - (int)pixel_size)
        return x;
    int pen = gui_system_font_draw(canvas, x, y + (int)pixel_size,
                                   text, color, pixel_size);
    return pen < 0 ? x : pen;
}

int gui_canvas_text_clipped_px(gui_canvas_t *canvas, int x, int y, int max_width,
                               const char *text, uint32_t color,
                               uint32_t pixel_size) {
    int result;
    if(!canvas || !text || max_width <= 0 || !pixel_size ||
       pixel_size > INT_MAX)
        return x;
    if(gui_canvas_clip_push(canvas, x, y, max_width, text_box_height((int)pixel_size)) < 0)
        return x;
    result = gui_canvas_text_px(canvas, x, y, text, color, pixel_size);
    gui_canvas_clip_pop(canvas);
    return result;
}

int gui_canvas_text(gui_canvas_t *canvas, int x, int y, const char *text,
                    uint32_t color, int scale) {
    return gui_canvas_text_px(canvas, x, y, text, color, text_pixel_size(scale));
}

static int text_intersects_clip(const gui_canvas_t *canvas,
                                int x, int y, int width, int height) {
    if(!canvas || canvas->clip_depth < 1) return 0;
    gui_rect_t clip = canvas->clip_stack[canvas->clip_depth - 1];
    return clip.w > 0 && clip.h > 0 &&
           (int64_t)x + width > clip.x && x < (int64_t)clip.x + clip.w &&
           (int64_t)y + height > clip.y && y < (int64_t)clip.y + clip.h;
}

int gui_canvas_text_clipped(gui_canvas_t *canvas, int x, int y, int max_width,
                            const char *text, uint32_t color, int scale) {
    if(!canvas || !text || max_width <= 0) return x;
    int size = text_pixel_size(scale);
    int height = text_box_height(size);
    if(!text_intersects_clip(canvas, x, y, max_width, height)) return x;
    if(gui_canvas_clip_push(canvas, x, y, max_width, height) < 0) return x;
    int result = gui_canvas_text(canvas, x, y, text, color, scale);
    gui_canvas_clip_pop(canvas);
    return result;
}

int gui_canvas_text_ellipsized(gui_canvas_t *canvas, int x, int y, int max_width,
                                const char *text, uint32_t color, int scale) {
    if(!text || max_width <= 0 ||
       !text_intersects_clip(canvas, x, y, max_width,
                            text_box_height(text_pixel_size(scale)))) return x;
    if(gui_text_width(text, scale) <= max_width)
        return gui_canvas_text_clipped(canvas, x, y, max_width, text, color, scale);

    const char *suffix = "...";
    int suffix_width;
    while((suffix_width = gui_text_width(suffix, scale)) > max_width) suffix++;
    if(!*suffix) return x;
    size_t low = gui_font_fit_dots(system_font, text, max_width, suffix_width);
    size_t suffix_size = strlen(suffix) + 1;
    if(low > SIZE_MAX - suffix_size) return x;
    char local[128];
    char *line = low + suffix_size <= sizeof(local) ? local : malloc(low + suffix_size);
    if(!line) return gui_canvas_text_clipped(canvas, x, y, max_width, text, color, scale);
    memcpy(line, text, low);
    memcpy(line + low, suffix, suffix_size);
    int pen = gui_canvas_text_clipped(canvas, x, y, max_width, line, color, scale);
    if(line != local) free(line);
    return pen;
}

gui_font_t *gui_font_load_match(mx_handle_t registry,const char *family,unsigned weight,
                               int italic,const uint32_t *required,size_t count,uint32_t pixel_size) {
    font_client_t client={MX_HANDLE_INVALID}; mx_handle_t vmo=MX_HANDLE_INVALID;
    if(!pixel_size || font_connect(registry,&client)!=MX_OK) return NULL;
    mx_status_t st=font_match(&client,family,weight,italic,required,count,&vmo,NULL);
    font_disconnect(&client);
    if(st!=MX_OK) return NULL;
    gui_font_t *font=NULL;
    int result=gui_font_create_from_vmo(&font,vmo,pixel_size);
    mx_handle_close(vmo);
    return result==GUI_FONT_OK?font:NULL;
}
int gui_text_width_shaped(const char *text,int scale) {
    if(!text || !load_system_font() || gui_font_set_size(system_font,text_pixel_size(scale))!=GUI_FONT_OK)
        return 0;
    int width=gui_font_width_shaped(system_font,text);
    return width<0?gui_font_width(system_font,text):width;
}
int gui_canvas_text_shaped(gui_canvas_t *canvas,int x,int y,int width,const char *text,uint32_t color,int scale) {
    int size=text_pixel_size(scale);
    if(!canvas || !text || width<=0 || !load_system_font() ||
       y>INT_MAX-size || gui_font_set_size(system_font,size)!=GUI_FONT_OK ||
       gui_canvas_clip_push(canvas,x,y,width,text_box_height(size))<0) return x;
    int result=gui_font_draw_shaped(system_font,canvas,x,y+size,text,color);
    gui_canvas_clip_pop(canvas);
    return result<0?x:result;
}

/* A bounded fontd face cache; never evict a face borrowed by recorded draw
 * commands. Unknown families use the default face, avoiding repeated IPC. */
gui_font_t *gui_text_face(const char *family,unsigned weight,int italic){
    static struct {char family[64];unsigned weight;int italic;gui_font_t *font;} cache[32];
    static unsigned count;
    if(!family)family="";
    if(!weight)weight=400;
    if(!*family&&weight==400&&!italic)return load_system_font()?system_font:NULL;
    for(unsigned i=0;i<count;i++)if(cache[i].weight==weight&&cache[i].italic==italic&&!strcmp(cache[i].family,family))return cache[i].font?cache[i].font:load_system_font()?system_font:NULL;
    if(count<32&&strlen(family)<64){
        unsigned i=count++;strcpy(cache[i].family,family);cache[i].weight=weight;cache[i].italic=italic;
        mx_handle_t root;
        if(mx_svc_root(&root)==MX_OK)cache[i].font=gui_font_load_match(root,*family?family:"sans-serif",weight,italic,NULL,0,16);
        if(cache[i].font)return cache[i].font;
    }
    return load_system_font()?system_font:NULL;
}
int gui_text_face_width(gui_font_t *font,const char *text,unsigned px){
    if(!font||!text||!px||gui_font_set_size(font,px)!=GUI_FONT_OK)return 0;
    int width=gui_font_width_shaped(font,text);return width<0?gui_font_width(font,text):width;
}
