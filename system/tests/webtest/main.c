/* libweb (lib/libweb): pages without a network. The pages beside this file
 * compare themselves with what other browsers give and leave "OK" or the
 * differences in window.R; input, drawing and the loading rules are checked
 * from here. webtest [group...] */
#include <web.h>
#include "../../../lib/libweb/security/csp.h"
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#define CHECK(x) do { if(!(x)) { fprintf(stderr, "webtest: line %d: %s\n", __LINE__, #x); return 1; } } while(0)
#define PATIENCE 30000  /* ms; QEMU without KVM is slow */
#define PAGE(name, file) \
    __asm__(".section .rodata\n.global page_" #name "\npage_" #name ":\n.incbin \"system/tests/webtest/" file "\"\n.byte 0\n.previous"); \
    extern const char page_##name[]
PAGE(script, "script.html");
PAGE(shadow, "shadow.html");
PAGE(layout, "layout.html");

static web_engine_t *engine;
static web_view_t *view;

static int has(const char *script, const char *expected) {
    char *r = web_view_eval(view, script, PATIENCE);
    int ok = r && !strcmp(r, expected);
    if(!ok)
        fprintf(stderr, "webtest: %s: %s, not %s\n", script, r ? r : "no answer", expected);
    free(r);
    return ok;
}
static int becomes(const char *script, const char *expected) {
    for(int i = 0; i < PATIENCE / 50; i++) {
        char *r = web_view_eval(view, script, PATIENCE);
        int ok = r && !strcmp(r, expected);
        free(r);
        if(ok)
            return 1;
        usleep(50000);
    }
    return has(script, expected);
}
static int load(const char *html) {
    web_state_t before, now;
    web_view_state(view, &before);
    web_view_load_html(view, html, strlen(html), "https://example.test/dir/page.html");
    for(int i = 0; i < PATIENCE / 10; i++) {
        web_view_state(view, &now);
        if(now.loads != before.loads && !now.loading)
            return web_view_wait(view, PATIENCE);
        usleep(10000);
    }
    return 0;
}
/* A page that checks itself */
static int page(const char *html) {
    CHECK(load(html));
    for(int i = 0; i < PATIENCE / 50; i++) {
        char *r = web_view_eval(view, "String(window.R)", PATIENCE);
        int wait = r && !strcmp(r, "undefined"), ok = r && !strcmp(r, "OK");
        if(!wait && !ok)
            fprintf(stderr, "%s\n", r ? r : "no answer");
        free(r);
        if(!wait)
            return !ok;
        usleep(50000);
    }
    fprintf(stderr, "webtest: the page didn't finish\n");
    return 1;
}
static int script(void) { return page(page_script); }
static int shadow(void) { return page(page_shadow); }
static int layout(void) {
    if(page(page_layout))
        return 1;
    /* Without a doctype: pixels without a unit, tables with a font of their own, names in any case. */
    CHECK(load("<style>body{font-size:30px}.Ab{width:70;color:ff0000}</style><p class=aB id=p>x</p><table><tr><td id=t>x</table>"));
    CHECK(has("[p.offsetWidth,getComputedStyle(p).color,getComputedStyle(t).fontSize]+''", "70,rgb(255, 0, 0),16px"));
    return 0;
}

static uint32_t pixel(int x, int y) {
    int w, h, stride;
    const uint32_t *p = web_view_lock(view, &w, &h, &stride, NULL);
    uint32_t color = p && x < w && y < h ? p[y * stride + x] & 0xffffff : 0xdeadbeef;
    web_view_unlock(view);
    return color;
}
static int paint(void) {
    CHECK(load("<!doctype html><style>body{margin:0}div{position:absolute;width:40px;height:40px}</style>"
               "<div style='background:#123456'></div><div style='left:50px;background:linear-gradient(90deg,#f00 50%,#00f 50%)'></div>"
               "<div style='left:100px;background:#f00;opacity:.5'></div><div style='left:150px;border:10px solid #0a0;box-sizing:border-box;border-radius:20px'></div>"
               "<div style='left:200px;background:#00f;clip-path:inset(0 20px 0 0)'></div><div style='left:250px;overflow:hidden'><div style='left:20px;background:#ff0'></div></div>"
               "<svg style='position:absolute;left:300px' width=40 height=40><circle cx=20 cy=20 r=20 fill='#0ff'/></svg>"
               "<img style='position:absolute;left:350px;width:40px' src='data:image/gif;base64,R0lGODlhAQABAPAAAP8AAP///yH5BAAAAAAALAAAAAABAAEAAAICRAEAOw=='>"
               "<div id=q style='left:400px;background:#00f;opacity:0;transition:opacity .1s linear'></div><script>setTimeout(()=>q.style.opacity=1,60)</script>"
               "<div style='left:450px'><svg width=10 height=10 style='width:100%;height:100%'><symbol id=y viewBox='0 0 2 2'><rect width=2 height=2 fill='#0ff'/></symbol><use href='#y'/></svg></div>"));
    usleep(300000);
    CHECK(web_view_wait(view, PATIENCE));
    static const struct { int x, y; uint32_t color; } at[] = {
        {20, 20, 0x123456}, {45, 20, 0xffffff}, {55, 20, 0xff0000}, {85, 20, 0x0000ff}, {120, 20, 0xff8080}, {170, 5, 0x00aa00},
        {170, 20, 0xffffff}, {151, 1, 0xffffff}, {205, 20, 0x0000ff}, {235, 20, 0xffffff}, {255, 20, 0xffffff}, {280, 20, 0xffff00},
        {295, 20, 0xffffff}, {320, 20, 0x00ffff}, {302, 2, 0xffffff}, {370, 20, 0xff0000}, {420, 20, 0x0000ff}, {485, 35, 0x00ffff},
    };
    int bad = 0;
    for(size_t i = 0; i < sizeof(at) / sizeof(at[0]); i++) {
        uint32_t is = pixel(at[i].x, at[i].y);
        int far = 0;
        for(int s = 0; s < 24; s += 8)
            far |= abs((int)(is >> s & 255) - (int)(at[i].color >> s & 255)) > 1;
        if(far) {
            fprintf(stderr, "webtest: the pixel %d,%d is %06x, not %06x\n", at[i].x, at[i].y, is, at[i].color);
            bad = 1;
        }
    }
    return bad;
}

static void type(const char *s) {
    for(; *s; s++) {
        char key[2] = {*s, 0}, code[8] = "KeyA";
        code[3] = (char)(*s & ~32);
        web_view_key(view, 1, key, code, key, 0, 0);
        web_view_key(view, 0, key, code, NULL, 0, 0);
    }
}
static void press(const char *key, unsigned mods) {
    web_view_key(view, 1, key, key, NULL, mods, 0);
    web_view_key(view, 0, key, key, NULL, mods, 0);
}
static void click(int x, int y) {
    web_view_mouse(view, WEB_MOUSE_MOVE, x, y, 0, 0);
    web_view_mouse(view, WEB_MOUSE_DOWN, x, y, 0, 0);
    web_view_mouse(view, WEB_MOUSE_UP, x, y, 0, 0);
}
static int input(void) {
    CHECK(load("<!doctype html><style>body{margin:0}input,button,a,select{position:absolute;left:0;width:100px;height:20px}</style>"
               "<form id=f><input name=a style='top:0'><input name=b type=checkbox style='top:30px'><select name=c style='top:60px'><option>x<option>y</select><button name=d value=1 style='top:90px'>go</button></form>"
               "<a href='#part' style='top:120px'>link</a><div style='height:3000px'></div><p id=part>"
               "<script>const log=[];f.onsubmit=e=>{e.preventDefault();log.push([...new FormData(f,e.submitter)].join('&'))};f.a.oninput=e=>log.push(e.inputType+e.data)</script>"));
    web_view_focus(view, 1);
    click(50, 10);
    type("abc");
    press("ArrowLeft", WEB_MOD_SHIFT);
    press("Backspace", 0);
    CHECK(has("f.a.value+document.activeElement.name+log.length", "aba4"));
    CHECK(has("document.oncopy=e=>{e.clipboardData.setData('text/plain','own');e.preventDefault()};document.onpaste=e=>{log.push(e.clipboardData.getData('text'))};1", "1"));
    web_view_do(view, WEB_DO_COPY);
    web_view_paste(view, "x y");
    CHECK(has("f.a.value+log.at(-2)", "abx yx y"));
    web_request_t r = {0};
    CHECK(web_view_request(view, &r) && r.kind == WEB_ASK_COPY && !strcmp(r.text, "own"));
    web_request_free(&r);
    click(10, 35);
    click(10, 70);
    for(int i = 0; i < 500 && !web_view_request(view, &r); i++)
        usleep(10000);
    CHECK(r.kind == WEB_ASK_SELECT && !strcmp(r.text, "*x\n y\n"));
    web_view_answer(view, r.id, 1, "1");
    web_request_free(&r);
    CHECK(has("f.b.checked+f.c.value", "truey"));
    click(50, 100);
    CHECK(has("log.at(-1)", "a,abx y&b,on&c,y&d,1"));
    click(10, 130);
    CHECK(becomes("location.hash+(scrollY>2000)", "#parttrue"));
    web_view_history(view, -1);
    CHECK(becomes("location.hash+scrollY", "0"));
    return 0;
}

static int rules(void) { /* Content-Security-Policy, integrity */
    static const char page_url[] = "https://example.com/index.html", url[] = "https://example.com/code.js", other[] = "https://other.example/code.js";
    static const char sha256[] = "sha256-LPJNul+wow4m6DsqxbninhsWHlwfp0JecwQzYpOLmCQ=";
    web_csp_t p = {0};
    CHECK(web_csp_allow(&p, CSP_SCRIPT, page_url, &(web_csp_ask_t){.url = other}));
    web_csp_add(&p, "script-src 'self' 'nonce-YWJj'; img-src *", 41);
    CHECK(web_csp_allow(&p, CSP_SCRIPT, page_url, &(web_csp_ask_t){.url = url}));
    CHECK(!web_csp_allow(&p, CSP_SCRIPT, page_url, &(web_csp_ask_t){.url = other}));
    CHECK(web_csp_allow(&p, CSP_SCRIPT, page_url, &(web_csp_ask_t){.url = other, .nonce = "YWJj"}));
    CHECK(!web_csp_allow(&p, CSP_SCRIPT, page_url, &(web_csp_ask_t){.source = "hello", .length = 5}));
    CHECK(!web_csp_allow(&p, CSP_EVAL, page_url, &(web_csp_ask_t){0}));
    web_csp_add(&p, "script-src 'none'", 17);    /* every policy counts */
    CHECK(!web_csp_allow(&p, CSP_SCRIPT, page_url, &(web_csp_ask_t){.url = url}));
    web_csp_free(&p);
    CHECK(web_sri_verify(sha256, "hello", 5) && !web_sri_verify(sha256, "Hello", 5));
    CHECK(load("<meta http-equiv=Content-Security-Policy content=\"script-src 'nonce-a' 'sha256-LPJNul+wow4m6DsqxbninhsWHlwfp0JecwQzYpOLmCQ='; connect-src 'none'\">"
               "<script>window.bad=1</script><script nonce=b>window.bad=1</script><body onclick='window.bad=1'><script nonce=a>"
               "let n=0;for(const f of [()=>eval('1'),()=>Function('return 1'),()=>(async()=>{}).constructor('1')])try{f()}catch(e){n+=e instanceof EvalError}"
               "document.body.click();fetch('https://example.test/').catch(e=>window.R=n+e.name)</script>"));
    CHECK(becomes("window.R+window.bad", "3TypeErrorundefined"));
    return 0;
}

static const struct { const char *name; int (*run)(void); } groups[] = {
    {"rules", rules}, {"layout", layout}, {"paint", paint}, {"input", input}, {"shadow", shadow}, {"script", script},
};
static void *file(const char *name, size_t *size) {
    struct stat st;
    int fd = open(name, O_RDONLY);
    char *data = NULL;
    if(fd >= 0 && !fstat(fd, &st) && (data = malloc((size_t)st.st_size)) && read(fd, data, (size_t)st.st_size) == st.st_size)
        *size = (size_t)st.st_size;
    if(fd >= 0)
        close(fd);
    return data;
}
static void console(const char *level, const char *text) { fprintf(stderr, "webtest: console %s: %s\n", level, text); }

int main(int argc, char **argv) {
    web_font_file_t font = {0};
    int failures = 0;
    font.data = file(getenv("FONT") ? getenv("FONT") : "/assets/fonts/DejaVuSans.ttf", &font.size);
    engine = web_engine_create(&(web_engine_config_t){.fonts = &font, .font_count = font.size ? 1 : 0, .languages = "en-US", .log = console});
    view = engine ? web_view_create(engine, NULL, NULL) : NULL;
    if(!view)
        return 1;
    web_view_resize(view, 800, 600, 1);
    web_view_show(view, 1);
    for(size_t i = 0; i < sizeof(groups) / sizeof(groups[0]); i++) {
        int wanted = argc < 2;
        for(int a = 1; a < argc; a++)
            wanted |= !strcmp(argv[a], groups[i].name);
        if(!wanted)
            continue;
        int bad = groups[i].run();
        failures += bad;
        printf("webtest: %s %s\n", bad ? "FAILED" : "OK", groups[i].name);
        fflush(stdout);
    }
    web_view_destroy(view);
    web_engine_destroy(engine);
    free((void *)(uintptr_t)font.data);
    puts(failures ? "webtest: FAILED" : "webtest: OK");
    return failures != 0;
}
