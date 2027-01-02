#include <web.h>
#include "../../../lib/libweb/security/csp.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <pthread.h>

#define CHECK(x) do { if(!(x)) { fprintf(stderr,"webtest: line %d: %s\n",__LINE__,#x); return 1; } } while(0)

static int measure(const char *s,int scale,void *ctx) {
    (void)ctx; return (int)strlen(s)*scale;
}

static const unsigned char bmp[58]={0x42,0x4d,58,0,0,0,0,0,0,0,54,0,0,0,40,0,0,0,
    1,0,0,0,1,0,0,0,1,0,24,0,0,0,0,0,4,0,0,0,
    0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,255,0};

typedef struct { int css,images,unexpected; } fixture_t;
static int fixture(const char *base,const char *url,void *ctx,web_response_t *r) {
    fixture_t *f=ctx;
    if(!web_same_origin(base,url)) { f->unexpected++; return -1; }
    const char *body=NULL,*mime=NULL;
    size_t size=0;
    if(!strcmp(url,"https://example.com/site.css")) {
        body="p.note {color:red !important} #id {color:green} .hidden {display:none}"
             "div > span {color:#123456;background-color:#fedcba;font-size:24px}";
        size=strlen(body); mime="text/css"; f->css++;
    } else if(!strcmp(url,"https://example.com/pixel.bmp")) {
        body=(const char *)bmp; size=sizeof(bmp); mime="image/bmp"; f->images++;
    } else { f->unexpected++; return -1; }
    r->body=malloc(size+1); r->url=strdup(url); r->mime=strdup(mime);
    if(!r->body || !r->url || !r->mime) { web_response_free(r); return -1; }
    memcpy(r->body,body,size); r->body[size]=0;
    r->size=size; r->status=200;
    return 0;
}
static int rendering(void) {
    char html[]="<html><head><style>body {background-color:#f0f0f0} #id {color:blue}</style>"
        "<link rel='stylesheet' href='/site.css'></head><body>"
        "<p class='note' id='id' style='color:blue'>Important</p>"
        "<p class='hidden'>NOT_VISIBLE</p>"
        "<div>Before <span>Colored</span> after <a href='/go'>Link</a>"
        "<img src='/pixel.bmp' alt='Pixel'><img src='https://other.example/pixel.bmp' alt='Remote'></div>"
        "<p>New paragraph</p></body></html>";
    web_response_t r={.body=html,.url="https://example.com/",.mime="text/html",.size=sizeof(html)-1};
    fixture_t f={0}; web_page_t page={0};
    CHECK(!web_parse_resources(&r,fixture,&f,&page));
    CHECK(f.css==1 && f.images==1 && !f.unexpected);
    CHECK(page.background==0xf0f0f0);
    size_t before=SIZE_MAX,colored=SIZE_MAX,linked=SIZE_MAX,image=SIZE_MAX,paragraph=SIZE_MAX;
    int important=0,remote=0;
    for(size_t i=0;i<page.count;i++) {
        web_block_t *b=&page.blocks[i];
        CHECK(!strstr(b->text,"NOT_VISIBLE"));
        if(strstr(b->text,"Important")) important=b->color==0xff0000;
        if(strstr(b->text,"Before")) before=i;
        if(strstr(b->text,"Colored")) {
            CHECK(b->color==0x123456 && b->background==0xfedcba && b->scale==2);
            colored=i;
        }
        if(strstr(b->text,"Link")) { CHECK(b->href && !strcmp(b->href,"https://example.com/go")); linked=i; }
        if(!strcmp(b->text,"Pixel")) { CHECK(b->pixels.rgba && b->pixels.width==1 && b->pixels.height==1); image=i; }
        if(!strcmp(b->text,"Remote")) remote=!b->pixels.rgba;
        if(strstr(b->text,"New paragraph")) paragraph=i;
    }
    CHECK(important && remote && before!=SIZE_MAX && colored!=SIZE_MAX &&
          linked!=SIZE_MAX && image!=SIZE_MAX && paragraph!=SIZE_MAX);
    /* Paragraph spacing may be represented by a surrounding layout box;
     * the geometry assertion below checks the actual rendered separation. */
    web_layout_t layout={0};
    CHECK(!web_layout(&page,160,measure,NULL,&layout));
    int before_y=-1,color_y=-1,link_y=-1,pixel_y=-1,para_y=-1;
    int before_x=-1,color_x=-1;
    for(size_t i=0;i<layout.count;i++) {
        web_line_t *l=&layout.lines[i];
        CHECK(l->x>=0 && l->w>0 && l->x+l->w<=160 && l->y>=0 &&
              l->h>0 && l->y+l->h<=layout.height);
        if(l->block==before) { before_y=l->y+l->h; before_x=l->x; }
        if(l->block==colored) { color_y=l->y+l->h; color_x=l->x; }
        if(l->block==linked) link_y=l->y+l->h;
        if(l->block==image) { CHECK(l->length==0 && l->w==1 && l->h==1); pixel_y=l->y+l->h; }
        if(l->block==paragraph) para_y=l->y;
    }
    CHECK(before_y>=0 && before_y==color_y && color_x>before_x &&
          link_y==pixel_y && para_y>pixel_y);
    int height=layout.height;
    web_layout_free(&layout);
    CHECK(!web_layout(&page,10,measure,NULL,&layout));
    CHECK(layout.height>height);
    web_layout_free(&layout); web_page_free(&page);
    CHECK(web_same_origin("https://example.com","https://EXAMPLE.com:443/x"));
    CHECK(!web_same_origin("https://example.com","http://example.com"));
    CHECK(!web_same_origin("https://example.com","https://example.com:444"));
    CHECK(!web_same_origin("https://example.com","https://other.example"));
    gd_rgba_t pixels={0};
    CHECK(gd_rgba_decode_limit(bmp,sizeof(bmp),0,&pixels)!=0);
    return 0;
}

static size_t text_block(const web_page_t *p,const char *s) {
    for(size_t i=0;i<p->count;i++)if(strstr(p->blocks[i].text,s))return i;
    return SIZE_MAX;
}
/* Progressive parsing must retain remote image URLs without contacting
 * the network or counting intentionally deferred images as failed. */
static int progressive_document(void) {
    char html[]="<style>p{color:red}</style><p>Ready now</p><img src='/slow.bmp' alt='Deferred pixel'>";
    web_response_t r={.body=html,.url="https://example.com/",.mime="text/html",.size=sizeof(html)-1};
    web_session_t *s=web_session_create();CHECK(s);
    web_page_t p={0};
    CHECK(!web_parse_viewport_progressive(&r,s,NULL,0,800,&p));
    size_t text=text_block(&p,"Ready now"),image=text_block(&p,"Deferred pixel");
    CHECK(text!=SIZE_MAX && p.blocks[text].color==0xff0000);
    CHECK(image!=SIZE_MAX && p.blocks[image].src && !strcmp(p.blocks[image].src,"https://example.com/slow.bmp"));
    CHECK(!p.blocks[image].pixels.rgba && !p.resources_failed);
    /* Cached-only refresh does not initiate a network request. */
    CHECK(web_page_refresh_cached(&p,s)>0);
    CHECK(text_block(&p,"Ready now")!=SIZE_MAX);
    web_page_free(&p);web_session_destroy(s);return 0;
}
static int dynamic_dom(void) {
    char html[]="<title>Script test</title><p id='target'>Original</p>"
        "<script>const p=document.getElementById('target');"
        "if(p!==document.querySelector('#target')) throw Error('identity');"
        "p.textContent='Changed'; const e=document.createElement('span');"
        "e.setAttribute('class','new'); e.textContent='Added'; document.body.appendChild(e);"
        "Promise.resolve().then(()=>{ e.textContent='Microtask'; });</script>";
    web_response_t r={.body=html,.mime="text/html",.size=sizeof(html)-1};
    web_page_t page={0};
    CHECK(!web_parse(&r,&page));
    CHECK(page.document && text_block(&page,"Original")!=SIZE_MAX);
    web_page_free(&page);
    CHECK(!web_parse_scripted(&r,NULL,NULL,&page));
    CHECK(page.document && !page.script_errors);
    int changed=0,added=0;
    for(size_t i=0;i<page.count;i++) {
        changed|=strstr(page.blocks[i].text,"Changed")!=NULL;
        added|=strstr(page.blocks[i].text,"Microtask")!=NULL;
    }
    CHECK(changed && added);
    const char *js="document.querySelector('.new').innerHTML='<b>Updated</b>';";
    CHECK(!web_page_eval(&page,js,strlen(js),NULL,NULL));
    int updated=0;
    for(size_t i=0;i<page.count;i++) updated|=strstr(page.blocks[i].text,"Updated")!=NULL;
    CHECK(updated);
    web_page_free(&page);
    r.has_csp=1;
    CHECK(!web_parse_scripted(&r,NULL,NULL,&page));
    CHECK(web_page_eval(&page,js,strlen(js),NULL,NULL)!=0);
    web_page_free(&page);
    CHECK(web_resource_allowed("https://example.com","https://cdn.example/image.png",WEB_RESOURCE_IMAGE,1));
    CHECK(!web_resource_allowed("https://example.com","http://cdn.example/image.png",WEB_RESOURCE_IMAGE,1));
    CHECK(web_resource_allowed("https://example.com","https://cdn.example/code.js",WEB_RESOURCE_SCRIPT,1));
    CHECK(web_resource_allowed("https://example.com","https://cdn.example/site.css",WEB_RESOURCE_STYLE,1));
    CHECK(!web_resource_allowed("https://example.com","http://cdn.example/code.js",WEB_RESOURCE_SCRIPT,1));
    CHECK(!web_resource_allowed("https://example.com","https://cdn.example/code.js",WEB_RESOURCE_SCRIPT,0));
    CHECK(!web_resource_allowed("https://example.com","https://cdn.example/image.png",WEB_RESOURCE_IMAGE,0));
    return 0;
}

static int cssom_dom(void) {
    char html[]="<style>#target{color:blue}</style><p id='target'>Old</p>"
        "<script>const p=document.getElementById('target');"
        "if(!CSS.supports('display','grid')||CSS.supports('display','not-a-display'))throw Error('supports');"
        "if(getComputedStyle(p).color!=='rgb(0, 0, 255)')throw Error('author cascade');"
        "p.style.color='red';if(p.style.getPropertyValue('color')!=='red')throw Error('inline style');"
        "if(getComputedStyle(p).color!=='rgb(255, 0, 0)')throw Error('computed inline');"
        "p.dataset.testValue='ok';if(p.getAttribute('data-test-value')!=='ok')throw Error('dataset');"
        "const f=document.createDocumentFragment();const e=document.createElement('span');"
        "e.textContent='CSSOM OK';f.appendChild(e);p.textContent='';p.appendChild(f);"
        "if(!p.contains(e)||f.hasChildNodes()||!p.innerHTML.includes('CSSOM OK'))throw Error('fragment');"
        "if(!matchMedia('(min-width: 100px)').matches)throw Error('media');</script>";
    web_response_t r={.body=html,.mime="text/html",.size=sizeof(html)-1};
    web_page_t p={0};
    CHECK(!web_parse_scripted(&r,NULL,NULL,&p));
    CHECK(!p.script_errors);
    size_t b=text_block(&p,"CSSOM OK");
    CHECK(b!=SIZE_MAX && p.blocks[b].color==0xff0000);
    web_page_free(&p);return 0;
}
static int module_script(void) {
    char html[]="<p id='target'>Old</p><script nomodule>throw Error('fallback');</script>"
        "<script type='module'>const local=40;export const result=local+2;"
        "document.getElementById('target').textContent='Module '+result;</script>";
    web_response_t r={.body=html,.mime="text/html",.size=sizeof(html)-1};
    web_page_t p={0};
    CHECK(!web_parse_scripted(&r,NULL,NULL,&p));
    CHECK(!p.script_errors && text_block(&p,"Module 42")!=SIZE_MAX);
    web_page_free(&p);return 0;
}
static int csp_sources(void){
    const char *base="https://example.com/index.html",*url="https://example.com/code.js";
    const char *sha256="sha256-LPJNul+wow4m6DsqxbninhsWHlwfp0JecwQzYpOLmCQ=";
    const char *sha384="sha384-WeF0h3dEjGnea4ANejO7+5/xtGPkQ1TDVTvNucZm+pASWjx5+QOXvfX2oT3oKGhP";
    web_csp_t p={0};char metadata[256],policy[512];
    snprintf(policy,sizeof(policy),"script-src '%s' 'strict-dynamic'",sha256);
    web_csp_append(p.text,&p.state,policy,strlen(policy));
    CHECK(web_csp_allow_script_url(&p,base,url,NULL,0,sha256,strlen(sha256),0));
    CHECK(!web_csp_allow_script_url(&p,base,url,NULL,0,NULL,0,0));
    CHECK(web_csp_allow_script_url(&p,base,url,NULL,0,NULL,0,1));
    snprintf(metadata,sizeof(metadata),"%s %s",sha256,sha384);
    CHECK(!web_csp_allow_script_url(&p,base,url,NULL,0,metadata,strlen(metadata),0));
    CHECK(web_sri_verify(metadata,"hello",5));
    CHECK(!web_sri_verify(metadata,"Hello",5));
    snprintf(policy,sizeof(policy),"script-src '%s' '%s'",sha256,sha384);
    web_csp_append(p.text,&p.state,policy,strlen(policy));
    CHECK(web_csp_allow_script_url(&p,base,url,NULL,0,sha256,strlen(sha256),0));
    CHECK(!web_csp_allow_script_url(&p,base,url,NULL,0,metadata,strlen(metadata),0));
    CHECK(!web_csp_allow_script_url(&p,base,url,NULL,0,NULL,0,1));
    return 0;
}
static int csp_policy(void) {
    char html[]="<p id='target'>Old</p>"
        "<script>document.getElementById('target').textContent='BLOCKED';</script>"
        "<script nonce='wrong'>document.getElementById('target').textContent='BLOCKED';</script>"
        "<script nonce='YWJj'>const p=document.getElementById('target');let denied=0;"
        "for(const f of [()=>eval('1'),()=>(0,eval)('1'),()=>Function('return 1'),"
        "()=>(async()=>{}).constructor('return 1'),()=> (function*(){}).constructor('yield 1')]){"
        "try{f();}catch(e){denied++;}}"
        "if(denied!==5||eval(17)!==17)throw Error('dynamic code CSP');"
        "p.textContent='Nonce OK';"
        "fetch('/denied').then(()=>{p.textContent='BLOCKED';},()=>{p.textContent='Connect blocked';});</script>";
    web_response_t r={.body=html,.url="https://example.com/",.mime="text/html",.size=sizeof(html)-1,.has_csp=1,
        .csp="default-src 'none'; script-src 'nonce-YWJj' 'unsafe-inline' 'strict-dynamic'; connect-src 'none'"};
    web_page_t p={0};
    CHECK(!web_parse_scripted(&r,NULL,NULL,&p));
    CHECK(p.script_errors==2 && text_block(&p,"Connect blocked")!=SIZE_MAX);
    CHECK(web_page_eval(&p,"1",1,NULL,NULL)!=0);
    web_page_free(&p);
    char hash_html[]="<p id='target'>Old</p><script>document.getElementById('target').textContent='Hash OK';</script>";
    r.body=hash_html;r.size=sizeof(hash_html)-1;
    strcpy(r.csp,"script-src 'sha256-It1iEi0n8aNEzFfR/i7gF74eJCsBILOdbw7VVEKkvOM='");
    CHECK(!web_parse_scripted(&r,NULL,NULL,&p));
    CHECK(!p.script_errors&&text_block(&p,"Hash OK")!=SIZE_MAX);
    web_page_free(&p);
    strcat(r.csp,", script-src 'none'");
    CHECK(!web_parse_scripted(&r,NULL,NULL,&p));
    CHECK(p.script_errors==1&&text_block(&p,"Old")!=SIZE_MAX);
    web_page_free(&p);
    char meta[]="<meta http-equiv='Content-Security-Policy' content=\"script-src 'none'; style-src 'none'\">"
        "<p style='color:red' id='target'>Old</p><script>document.getElementById('target').textContent='BLOCKED';</script>";
    r.body=meta;r.size=sizeof(meta)-1;r.has_csp=0;r.csp[0]=0;
    CHECK(!web_parse_scripted(&r,NULL,NULL,&p));
    size_t b=text_block(&p,"Old");CHECK(b!=SIZE_MAX&&p.blocks[b].color!=0xff0000&&p.script_errors==1);
    web_page_free(&p);
    return 0;
}
static int event_capture(void) {
    char html[]="<div id='outer'><p id='target'>Old</p></div><script>"
        "const p=document.getElementById('target'),o=document.getElementById('outer');let log=[];"
        "if(!(p instanceof EventTarget))throw Error('EventTarget');"
        "const c=new AbortController();p.addEventListener('x',()=>{throw Error('aborted');},{signal:c.signal});c.abort();"
        "window.addEventListener('x',e=>log.push('w'+e.eventPhase),true);"
        "o.addEventListener('x',e=>log.push('o'+e.eventPhase),true);"
        "p.addEventListener('x',{handleEvent(e){log.push('t'+e.eventPhase);e.preventDefault();}},{once:true});"
        "o.addEventListener('x',e=>log.push('b'+e.eventPhase));"
        "let e=new Event('x',{bubbles:true,cancelable:true});"
        "if(p.dispatchEvent(e)||!e.defaultPrevented||e.currentTarget!==null||log.join(',')!=='w1,o1,t2,b3')throw Error('event phases');"
        "const d=document.createElement('div');d.className='detached';"
        "if(!d.matches('.detached')||d.isConnected||d.getRootNode()!==d)throw Error('detached DOM');"
        "const f=document.createDocumentFragment();f.appendChild(d);const n=document.createElement('span');"
        "if(f.replaceChild(n,d)!==d||f.firstChild!==n)throw Error('replaceChild');"
        "queueMicrotask(()=>p.textContent='Events OK');</script>";
    web_response_t r={.body=html,.mime="text/html",.size=sizeof(html)-1};
    web_page_t p={0};CHECK(!web_parse_scripted(&r,NULL,NULL,&p));
    CHECK(!p.script_errors&&text_block(&p,"Events OK")!=SIZE_MAX);
    web_page_free(&p);return 0;
}
static int dynamic_script(void){
    char html[]="<p id='target'>Old</p><script nonce='YWJj'>"
        "if(!document.currentScript)throw Error('currentScript');"
        "const p=document.getElementById('target');"
        "const d=document.createElement('script');d.nonce='YWJj';"
        "d.text=\"if(!document.currentScript)throw Error('dynamic currentScript');document.getElementById('target').textContent='Dynamic OK';\";"
        "document.head.appendChild(d);document.head.removeChild(d);document.head.appendChild(d);"
        "const inert=document.createElement('div');inert.innerHTML='<script>throw Error(\\'inert\\');<'+ '/script>';document.body.appendChild(inert);"
        "</script>";
    web_response_t r={.body=html,.url="https://example.com/",.mime="text/html",.size=sizeof(html)-1,.has_csp=1,
        .csp="script-src 'nonce-YWJj' 'strict-dynamic'"};
    web_page_t p={0};CHECK(!web_parse_scripted(&r,NULL,NULL,&p));
    CHECK(!p.script_errors&&text_block(&p,"Dynamic OK")!=SIZE_MAX);
    web_page_free(&p);return 0;
}
static int extended_html_css(void){
    char html[]="<style>@supports (color: orange){#orange{color:orange}} @media (min-width:20em){#size{min-height:40px;width:50vw}}"
        "@layer a,b;@layer a{@media only screen and (width>=20em){#preserve{color:#abc}}}@media not all{#preserve{color:red}}"
        "#preserve{white-space:pre-wrap}#strike{text-decoration-line:line-through}</style>"
        "<p id='orange'>Orange</p><div id='size'>Size</div><p id='preserve'>a  b\nc</p><p id='strike'>Strike</p>"
        "<ol><li>First</li><li>Second</li></ol><details><summary>Summary</summary>NOT_VISIBLE</details><hr>";
    web_response_t r={.body=html,.mime="text/html",.size=sizeof(html)-1};
    web_page_t p={0};CHECK(!web_parse(&r,&p));
    size_t a=text_block(&p,"Orange"),b=text_block(&p,"Strike"),c=text_block(&p,"a  b\nc");
    CHECK(a!=SIZE_MAX&&p.blocks[a].color==0xffa500);
    CHECK(b!=SIZE_MAX&&(p.blocks[b].decoration&WEB_DECOR_STRIKE));
    CHECK(c!=SIZE_MAX&&p.blocks[c].whitespace==WEB_SPACE_PRESERVE&&p.blocks[c].color==0xaabbcc);
    int box=0,closed=1;for(size_t i=0;i<p.count;i++){
        if(p.blocks[i].box.min_height==40&&p.blocks[i].box.width==512)box=1;
        if(strstr(p.blocks[i].text,"NOT_VISIBLE"))closed=0;
    }
    CHECK(box&&closed);
    web_layout_t layout={0};CHECK(!web_layout(&p,800,measure,NULL,&layout));
    web_layout_free(&layout);web_page_free(&p);return 0;
}
static int dom_legacy(void){
    char html[]="<p id='out'>Old</p><div id='source'><b name='n'>Hello</b></div><script>"
        "if(!document.implementation.hasFeature('HTML','2.0')||!(document.implementation instanceof DOMImplementation))throw Error('implementation');"
        "const d=document.getElementById('source');const c=d.cloneNode(true);"
        "if(c===d||c.firstChild===d.firstChild||c.textContent!=='Hello')throw Error('clone');"
        "if(document.getElementsByName('n').length!==1)throw Error('name');"
        "const svg=document.createElementNS('http://www.w3.org/2000/svg','svg');"
        "if(!(svg instanceof SVGElement)||svg instanceof HTMLElement||svg.namespaceURI!=='http://www.w3.org/2000/svg')throw Error('SVG namespace');"
        "d.appendChild(document.createComment('comment'));if(d.lastChild.nodeType!==8)throw Error('comment');"
        "if(d.childElementCount!==1||!d.toggleAttribute('hidden')||d.toggleAttribute('hidden'))throw Error('element API');"
        "document.getElementById('out').textContent='Legacy OK';</script>";
    web_response_t r={.body=html,.mime="text/html",.size=sizeof(html)-1};
    web_page_t p={0};CHECK(!web_parse_scripted(&r,NULL,NULL,&p));
    CHECK(!p.script_errors&&text_block(&p,"Legacy OK")!=SIZE_MAX);
    web_page_free(&p);return 0;
}
static int web_interfaces(void){
    char html[]="<p id='out'>Old</p><img id='pic' alt='Photo' width='30'><form name='f'><input name='q'></form>"
        "<script>const img=document.getElementById('pic');"
        "if(!(img instanceof HTMLImageElement)||!(img instanceof HTMLElement)||!(img instanceof Node)||document.body instanceof HTMLImageElement)throw Error('image type');"
        "if(document.images.item(0)!==img||document.forms.namedItem('f').elements.length!==1||img.width!==30)throw Error('collections');"
        "const i=new Image(12,20);if(!(i instanceof HTMLImageElement)||i.width!==12||i.height!==20)throw Error('Image');"
        "const p=new URLSearchParams('?a=1&a=2&q=hello+world');p.set('a','3');p.append('x','a b');"
        "if(p.get('q')!=='hello world'||p.getAll('a').length!==1||p.toString()!=='a=3&q=hello+world&x=a+b')throw Error('params');"
        "const u=new URL('../next?q=1','https://example.com/a/b');u.searchParams.set('q','2');"
        "if(u.pathname!=='/next'||u.search!=='?q=2'||u.origin!=='https://example.com')throw Error('URL');"
        "document.getElementById('out').textContent='Interfaces OK';</script>";
    web_response_t r={.body=html,.url="https://example.com/",.mime="text/html",.size=sizeof(html)-1};
    web_page_t p={0};CHECK(!web_parse_scripted(&r,NULL,NULL,&p));
    CHECK(!p.script_errors&&text_block(&p,"Interfaces OK")!=SIZE_MAX);
    web_page_free(&p);return 0;
}
static int modern_web_apis(void){
    char html[]="<p id='out'>Old</p><script>"
        "const out=document.getElementById('out'),enc=new TextEncoder(),dec=new TextDecoder();"
        "const input='\\u041f\\u0440\\u0438\\u0432\\u0456\\u0442 \\ud83d\\ude00';if(dec.decode(enc.encode(input))!==input)throw Error('utf8');"
        "if(dec.decode(enc.encode('\\ud800'))!=='\\ufffd'||enc.encodeInto('\\ud83d\\ude00',new Uint8Array(3)).read!==0)throw Error('surrogates');"
        "if(dec.decode(new Uint8Array([240,159]),{stream:true})!==''||dec.decode(new Uint8Array([152,128]))!=='\\ud83d\\ude00')throw Error('stream');"
        "if(dec.decode(new Uint8Array([239,187,191,65]))!=='A'||dec.decode(new Uint8Array([226,65]))!=='\\ufffdA')throw Error('decoder');"
        "let invalid=false;try{new TextDecoder('utf-8',{fatal:true}).decode(new Uint8Array([255]));}catch(e){invalid=e instanceof TypeError;}if(!invalid)throw Error('fatal');"
        "if(atob(btoa('\\x00\\xffA'))!=='\\x00\\xffA')throw Error('base64');"
        "const list=out.classList;list.add('a','b');list.replace('a','c');if(list!==out.classList||list.length!==2||list[0]!=='c'||[...list].join(' ')!=='c b')throw Error('token list');"
        "const ev=new MouseEvent('click',{clientX:12,ctrlKey:true});if(!(ev instanceof Event)||ev.x!==12||!ev.getModifierState('Control'))throw Error('event interface');"
        "performance.mark('start',{startTime:1});performance.measure('delta',{start:'start',end:4});if(performance.getEntriesByName('delta')[0].duration!==3)throw Error('performance');"
        "const h=new Headers([['X-Test',' a '],['x-test','b']]);if(h.get('X-TEST')!=='a, b')throw Error('headers');"
        "const request=new Request('/data');if(request.url!=='https://example.com/data'||request.credentials!=='omit')throw Error('request');"
        "(async()=>{try{const blob=new File([new Uint8Array([0,255]),'A'],'sample.bin');const b=new Uint8Array(await blob.arrayBuffer());if(blob.size!==3||b[1]!==255||blob.name!=='sample.bin'||await blob.slice(2).text()!=='A')throw Error('blob');"
        "const r=Response.json({ok:true});if(!(await r.clone().json()).ok||r.bodyUsed||!(await r.json()).ok||!r.bodyUsed)throw Error('response');"
        "let blocked=false;try{await fetch('/data',{credentials:'include'});}catch(e){blocked=true;}if(!blocked)throw Error('fetch policy');"
        "out.textContent='Modern APIs OK';}catch(e){out.textContent='Modern APIs FAIL '+e;}})();"
        "</script>";
    web_response_t r={.body=html,.url="https://example.com/",.mime="text/html",.size=sizeof(html)-1};
    web_page_t p={0};CHECK(!web_parse_scripted(&r,NULL,NULL,&p));
    CHECK(!p.script_errors&&text_block(&p,"Modern APIs OK")!=SIZE_MAX);
    web_page_free(&p);return 0;
}
static int observers_and_geometry(void) {
    char html[]="<style>#target{width:120px;height:80px;background:red} #gone{display:none}</style>"
        "<div id='target'>Target</div><p id='out'>Old</p><div id='gone'>Hidden</div><script>"
        "const target=document.getElementById('target'),out=document.getElementById('out');"
        "const r=target.getBoundingClientRect();if(!(r instanceof DOMRect)||r.width!==120||r.height!==80)throw Error('rect '+JSON.stringify(r));"
        "if(document.getElementById('gone').getBoundingClientRect().width!==0)throw Error('hidden');"
        "const detached=document.createElement('div');if(detached.getBoundingClientRect().height!==0)throw Error('detached');"
        "let delivered=0;const observer=new MutationObserver(records=>{"
        " if(records.length!==3||records[0].type!=='attributes'||records[1].oldValue!=='one'||records[2].addedNodes.length!==1)throw Error('mutation records');"
        " delivered++;out.textContent='Mutations OK';observer.disconnect();});"
        "observer.observe(target,{attributes:true,attributeOldValue:true,childList:true});"
        "target.setAttribute('data-test','one');target.setAttribute('data-test','two');target.appendChild(document.createElement('span'));"
        "if(delivered)throw Error('synchronous mutation');"
        "let visible=false;const io=new IntersectionObserver(entries=>{const e=entries[0];"
        " if(e.target!==target||!(e.boundingClientRect instanceof DOMRectReadOnly))throw Error('entry');"
        " if(e.isIntersecting&&e.intersectionRatio===1){visible=true;out.textContent='Intersection OK';}"
        " else if(visible&&!e.isIntersecting){out.textContent='Scroll OK';io.disconnect();}}, {threshold:[0,0.5,1]});"
        "io.observe(target);</script>";
    web_response_t response={.body=html,.url="https://example.com/",.mime="text/html",.size=sizeof(html)-1};
    web_page_t p={0};web_layout_t layout={0};
    CHECK(!web_parse_scripted(&response,NULL,NULL,&p));
    CHECK(!p.script_errors&&text_block(&p,"Mutations OK")!=SIZE_MAX);
    CHECK(!web_layout(&p,1024,measure,NULL,&layout));
    CHECK(web_page_tick_layout(&p,NULL,&layout,0,1)>0);
    CHECK(!p.script_errors&&text_block(&p,"Intersection OK")!=SIZE_MAX);
    web_layout_free(&layout);CHECK(!web_layout(&p,1024,measure,NULL,&layout));
    for(unsigned i=0;i<30&&text_block(&p,"Scroll OK")==SIZE_MAX;i++){
        struct timespec pause={0,20000000};nanosleep(&pause,NULL);
        int changed=web_page_tick_layout(&p,NULL,&layout,1000,1);CHECK(changed>=0);
        if(changed){web_layout_free(&layout);CHECK(!web_layout(&p,1024,measure,NULL,&layout));}
    }
    CHECK(!p.script_errors&&text_block(&p,"Scroll OK")!=SIZE_MAX);
    web_layout_free(&layout);web_page_free(&p);return 0;
}
/* A hostile initial script or lifecycle callback must not prevent the
 * document from becoming available to the browser loader. */
static int script_initial_loading_watchdog(void) {
    char html[]="<p>Initial page survives</p>"
        "<script>for(;;){}</script>"
        "<script>document.addEventListener('DOMContentLoaded',()=>{for(;;){}});"
        "window.addEventListener('load',()=>{for(;;){}});</script>";
    web_response_t r={.body=html,.mime="text/html",.size=sizeof(html)-1};
    web_page_t p={0};
    CHECK(!web_parse_scripted(&r,NULL,NULL,&p));
    CHECK(text_block(&p,"Initial page survives")!=SIZE_MAX);
    CHECK(p.script_errors>0);
    web_page_free(&p);
    return 0;
}
/* Reproduce the browser's loader-to-GUI ownership transfer. */
typedef struct { web_page_t page; int rc; } script_handoff_t;
static void *script_handoff_loader(void *arg) {
    script_handoff_t *h=arg;
    char html[]="<p id='target'>Worker loaded</p><script>"
        "setTimeout(()=>document.getElementById('target').textContent='GUI timer OK',20);"
        "</script>";
    web_response_t r={.body=html,.mime="text/html",.size=sizeof(html)-1};
    h->rc=web_parse_scripted(&r,NULL,NULL,&h->page);
    return NULL;
}
static int script_thread_handoff(void) {
    script_handoff_t h={0};
    pthread_attr_t attr;pthread_t thread;
    CHECK(!pthread_attr_init(&attr));
    int rc=pthread_attr_setstacksize(&attr,1024u*1024u);
    if(!rc)rc=pthread_create(&thread,&attr,script_handoff_loader,&h);
    pthread_attr_destroy(&attr);
    CHECK(!rc);
    CHECK(!pthread_join(thread,NULL));
    CHECK(!h.rc&&web_page_has_script(&h.page)&&!h.page.script_errors);
    for(unsigned i=0;i<50&&text_block(&h.page,"GUI timer OK")==SIZE_MAX;i++){
        struct timespec pause={0,20000000};nanosleep(&pause,NULL);
        CHECK(web_page_tick(&h.page,NULL)>=0);
    }
    CHECK(text_block(&h.page,"GUI timer OK")!=SIZE_MAX&&!h.page.script_errors);
    web_page_free(&h.page);return 0;
}
static int window_and_cssom_view(void){
    char html[]="<!doctype html><div id='outer' style='position:relative;width:200px;height:80px;border:2px solid black;overflow:auto'>"
        "<div id='inner' style='width:100px;height:200px'>content</div></div><p id='result'>Before</p>"
        "<script>"
        "if(top!==window||parent!==window||self!==window||frames!==window||window!==globalThis||length!==0||frameElement!==null||opener!==null||closed)throw Error('window identity');"
        "if(document.defaultView!==window||document.compatMode!=='CSS1Compat'||document.scrollingElement!==document.documentElement)throw Error('document mode');"
        "if(innerWidth!==800||innerHeight!==480||outerWidth!==920||outerHeight!==600||screenX!==12||screenY!==34||screenLeft!==12||screenTop!==34||devicePixelRatio!==1)throw Error('window metrics');"
        "if(screen.width!==1920||screen.height!==1080||screen.availWidth!==1920||screen.availHeight!==1040||screen.colorDepth!==24||screen.pixelDepth!==24)throw Error('screen metrics');"
        "if(visualViewport.width!==800||visualViewport.height!==480||visualViewport.scale!==1||visualViewport.offsetLeft!==0||visualViewport.pageTop!==scrollY||pageXOffset!==scrollX||pageYOffset!==scrollY)throw Error('visual viewport');"
        "if(document.documentElement.clientWidth!==800||document.documentElement.clientHeight!==480)throw Error('root client size');"
        "const o=document.getElementById('outer'),i=document.getElementById('inner');"
        "if(o.offsetWidth!==204||o.clientWidth!==200||o.clientLeft!==2||o.clientTop!==2||o.scrollHeight<200||i.offsetParent!==o)throw Error('element metrics');"
        "if(o.getBoundingClientRect().width!==204||o.scrollTop!==0||o.scrollLeft!==0)throw Error('rectangle and scroll');"
        "o.scrollTop=25;document.getElementById('result').textContent='CSSOM View OK';"
        "</script>";
    web_response_t r={.body=html,.mime="text/html",.size=sizeof(html)-1};
    web_window_metrics_t m={.inner_width=800,.inner_height=480,.outer_width=920,.outer_height=600,.screen_x=12,.screen_y=34,
        .screen_width=1920,.screen_height=1080,.avail_width=1920,.avail_height=1040,.color_depth=24,.device_pixel_ratio=1};
    web_page_t p={0};web_layout_t l={0};int scroll=0;
    CHECK(!web_parse_window(&r,NULL,NULL,1,&m,0,&p));
    CHECK(!p.script_errors&&text_block(&p,"CSSOM View OK")!=SIZE_MAX);
    CHECK(!web_layout(&p,800,measure,NULL,&l));
    CHECK(web_page_apply_scroll(&p,&l,&scroll,1,480)>0);
    int scrolled=0;for(size_t j=0;j<l.box_count;j++)if(l.boxes[j].scroll_y==25)scrolled=1;
    CHECK(scrolled);
    web_layout_free(&l);web_page_free(&p);
    char quirks[]="<p id='q'>Before</p><script>if(document.compatMode==='BackCompat'&&document.scrollingElement===document.body)document.getElementById('q').textContent='Quirks OK';</script>";
    r.body=quirks;r.size=sizeof(quirks)-1;
    CHECK(!web_parse_scripted(&r,NULL,NULL,&p));
    CHECK(!p.script_errors&&text_block(&p,"Quirks OK")!=SIZE_MAX);
    web_page_free(&p);return 0;
}
static int live_dom_collections(void){
    char html[]="<!doctype html><div id='host'></div><p id='result'>Before</p><script>"
        "const h=document.getElementById('host'),kids=h.children,nodes=h.childNodes;"
        "const live=h.getElementsByTagName('span'),snapshot=h.querySelectorAll('span');"
        "if(kids!==h.children||nodes!==h.childNodes||!(kids instanceof HTMLCollection)||!(nodes instanceof NodeList)||Array.isArray(kids))throw Error('collection interfaces');"
        "const f=document.createDocumentFragment();for(let i=0;i<2300;i++){const n=document.createElement('span');f.appendChild(n);}"
        "h.appendChild(f);if(kids.length!==2300||nodes.length!==2300||live.length!==2300||snapshot.length!==0||h.querySelectorAll('span').length!==2300)throw Error('live or complete collection');"
        "const first=kids[0];first.id='first';if(kids.namedItem('first')!==first||kids.first!==first||kids.item(0)!==first)throw Error('identity');"
        "for(let i=0;i<700;i++)if(document.getElementById('first')!==first)throw Error('query lifetime');"
        "h.removeChild(first);if(kids.length!==2299||kids.namedItem('first')!==null||snapshot.length!==0)throw Error('mutation');"
        "document.getElementById('result').textContent='Live DOM OK';</script>";
    web_response_t r={.body=html,.mime="text/html",.size=sizeof(html)-1};web_page_t p={0};
    CHECK(!web_parse_scripted(&r,NULL,NULL,&p));
    CHECK(!p.script_errors&&text_block(&p,"Live DOM OK")!=SIZE_MAX);
    web_page_free(&p);return 0;
}
static int long_microtask_queue(void){
    char html[]="<p id='result'>Before</p><script>"
        "let count=0;function job(){if(++count<20000)queueMicrotask(job);else document.getElementById('result').textContent='Jobs OK';}queueMicrotask(job);</script>";
    web_response_t r={.body=html,.mime="text/html",.size=sizeof(html)-1};web_page_t p={0};
    CHECK(!web_parse_scripted(&r,NULL,NULL,&p));
    for(unsigned i=0;i<500&&text_block(&p,"Jobs OK")==SIZE_MAX;i++){
        struct timespec delay={0,2000000};nanosleep(&delay,NULL);CHECK(web_page_tick(&p,NULL)>=0);
    }
    CHECK(web_page_has_script(&p)&&!p.script_errors&&text_block(&p,"Jobs OK")!=SIZE_MAX);
    web_page_free(&p);return 0;
}
static int web_crypto_basics(void){
    char html[]="<p id='result'>Before</p><script>"
        "const a=new Uint8Array(32);if(crypto.getRandomValues(a)!==a||!a.some(x=>x!==0)||!isSecureContext)throw Error('random');"
        "const uuid=crypto.randomUUID();if(uuid.length!==36||uuid[14]!=='4'||!['8','9','a','b'].includes(uuid[19]))throw Error('uuid');"
        "crypto.subtle.digest('SHA-256',new TextEncoder().encode('abc')).then(b=>{const hex=Array.from(new Uint8Array(b),x=>x.toString(16).padStart(2,'0')).join('');"
        "if(hex!=='ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad')throw Error('digest');document.getElementById('result').textContent='Crypto OK';});</script>";
    web_response_t r={.body=html,.mime="text/html",.url="https://example.com/",.size=sizeof(html)-1};web_page_t p={0};
    CHECK(!web_parse_scripted(&r,NULL,NULL,&p));
    CHECK(!p.script_errors&&text_block(&p,"Crypto OK")!=SIZE_MAX);
    web_page_free(&p);return 0;
}
static int request_bodies_and_xhr(void){
    char html[]="<form id='form'><input name='a' value='one'><input name='b' value='two'>"
        "<input name='ignored' disabled value='no'><input type='checkbox' name='check' checked></form>"
        "<p id='result'>Before</p><script>"
        "(async()=>{const f=new FormData(document.getElementById('form'));"
        "if(f.get('a')!=='one'||f.has('ignored')||f.get('check')!=='on')throw Error('form data');"
        "f.append('a','three');if(f.getAll('a').length!==2)throw Error('entries');"
        "f.set('a','changed');f.append('file',new Blob(['xyz']),'x.txt');"
        "const r=new Request('/post',{method:'POST',body:f,headers:{'X-Test':'ok'}});"
        "if(r.method!=='POST'||!r.headers.get('content-type').startsWith('multipart/form-data; boundary='))throw Error('request');"
        "const body=await r.text();if(!body.includes('changed')||!body.includes('x.txt')||!body.includes('xyz')||!r.bodyUsed)throw Error('multipart body');"
        "const q=new Request('/post',{method:'PUT',body:new URLSearchParams({key:'a b'})});if(await q.text()!=='key=a+b')throw Error('encoded body');"
        "const x=new XMLHttpRequest();x.open('POST','/blocked');x.setRequestHeader('X-Test','yes');"
        "x.onerror=()=>{if(x.readyState===4&&x.status===0)document.getElementById('result').textContent='HTTP API OK';};x.send('payload');})();</script>";
    web_response_t r={.body=html,.url="https://example.com/",.mime="text/html",.size=sizeof(html)-1,.has_csp=1};
    strcpy(r.csp,"connect-src 'none'");
    web_page_t p={0};CHECK(!web_parse_scripted(&r,NULL,NULL,&p));
    for(unsigned i=0;i<50&&text_block(&p,"HTTP API OK")==SIZE_MAX;i++){
        struct timespec pause={0,20000000};nanosleep(&pause,NULL);CHECK(web_page_tick(&p,NULL)>=0);
    }
    CHECK(!p.script_errors&&text_block(&p,"HTTP API OK")!=SIZE_MAX);
    web_page_free(&p);return 0;
}
static int script_watchdog(void) {
    char html[]="<p>Page survives</p><script>setInterval(()=>{while(true){}},16);</script>";
    web_response_t r={.body=html,.mime="text/html",.size=sizeof(html)-1};
    web_page_t p={0};CHECK(!web_parse_scripted(&r,NULL,NULL,&p));
    CHECK(web_page_has_script(&p));
    for(unsigned i=0;i<150&&web_page_has_script(&p);i++){
        struct timespec pause={0,20000000};nanosleep(&pause,NULL);
        CHECK(web_page_tick(&p,NULL)>=0);
    }
    CHECK(!web_page_has_script(&p));
    CHECK(text_block(&p,"Page survives")!=SIZE_MAX);
    CHECK(web_page_script_diagnostic(&p)&&strstr(web_page_script_diagnostic(&p),"paused"));
    web_page_free(&p);return 0;
}
static int script_render_invalidation(void) {
    char html[]="<div id='target' data-x='same'>Original</div><script>"
        "const t=document.getElementById('target');"
        "setTimeout(()=>{const d=document.createElement('div');d.textContent='Detached';"
        "t.setAttribute('data-x','same');t.removeAttribute('missing');"
        "globalThis.noopFinished=true;},16);"
        "setTimeout(()=>{if(!globalThis.noopFinished)throw Error('no-op timer');"
        "t.textContent='Changed';},300);</script>";
    web_response_t r={.body=html,.mime="text/html",.size=sizeof(html)-1};
    web_page_t p={0};CHECK(!web_parse_scripted(&r,NULL,NULL,&p));
    struct timespec pause={0,30000000};
    nanosleep(&pause,NULL);
    CHECK(web_page_tick(&p,NULL)==0);
    CHECK(!p.script_errors&&text_block(&p,"Original")!=SIZE_MAX);
    CHECK(text_block(&p,"Detached")==SIZE_MAX);
    for(unsigned i=0;i<30&&text_block(&p,"Changed")==SIZE_MAX;i++){
        nanosleep(&pause,NULL);CHECK(web_page_tick(&p,NULL)>=0);
    }
    CHECK(!p.script_errors&&text_block(&p,"Changed")!=SIZE_MAX);
    web_page_free(&p);return 0;
}
static int script_idle_and_styles(void) {
    char html[]="<style>#target{display:inline-flex;color:red}</style><div id='target'>Idle</div><script>"
        "const e=document.getElementById('target');"
        "for(let i=0;i<8;i++){const s=getComputedStyle(e);if(s.display!=='inline-flex'||s.color!=='rgb(255, 0, 0)')throw Error('computed cache');}"
        "</script>";
    web_response_t r={.body=html,.mime="text/html",.size=sizeof(html)-1};
    web_page_t p={0};CHECK(!web_parse_scripted(&r,NULL,NULL,&p));
    CHECK(web_page_has_script(&p)&&!p.script_errors);
    CHECK(!web_page_tick(&p,NULL));CHECK(web_page_script_wait(&p)==-1);
    for(unsigned i=0;i<10;i++)CHECK(!web_page_tick(&p,NULL));
    const char *js="setTimeout(()=>document.getElementById('target').textContent='Wake OK',20);";
    CHECK(!web_page_eval(&p,js,strlen(js),NULL,NULL));
    CHECK(web_page_script_wait(&p)>=0);
    for(unsigned i=0;i<30&&text_block(&p,"Wake OK")==SIZE_MAX;i++){
        struct timespec pause={0,20000000};nanosleep(&pause,NULL);
        CHECK(web_page_tick(&p,NULL)>=0);
    }
    CHECK(text_block(&p,"Wake OK")!=SIZE_MAX&&!p.script_errors);
    CHECK(web_page_script_wait(&p)==-1);
    web_page_free(&p);return 0;
}
static int event_loop(void) {
    char html[]="<p id='target'>Initial</p><script>"
       "const p=document.getElementById('target');"
       "document.addEventListener('DOMContentLoaded',()=>p.textContent='Ready');"
       "p.addEventListener('click',e=>{e.preventDefault();p.textContent='Clicked';});"
       "setTimeout(()=>p.textContent='Timer',16);</script>";
    web_response_t r={.body=html,.mime="text/html",.size=sizeof(html)-1};
    web_page_t p={0};
    CHECK(!web_parse_scripted(&r,NULL,NULL,&p));
    size_t ready=text_block(&p,"Ready");CHECK(ready!=SIZE_MAX);
    CHECK(web_page_click(&p,ready)==1);
    CHECK(web_page_tick(&p,NULL)>0);
    CHECK((text_block(&p,"Clicked")!=SIZE_MAX) || (text_block(&p,"Timer")!=SIZE_MAX));
    for(unsigned i=0;i<20 && !(text_block(&p,"Timer")!=SIZE_MAX);i++) {
        struct timespec delay={0,20000000}; nanosleep(&delay,NULL);
        CHECK(web_page_tick(&p,NULL)>=0);
    }
    CHECK((text_block(&p,"Timer")!=SIZE_MAX));
    web_page_free(&p);
    return 0;
}

static int boxes(void) {
    char html[]="<div style='width:100px;padding:10px;border:2px solid red;margin:5px;background-color:#eeeeee'>A</div>"
        "<div style='display:flex'><div>B</div><div>C</div></div>"
        "<div style='display:grid;grid-template-columns:repeat(2,1fr)'><div>D</div><div>E</div></div>";
    web_response_t r={.body=html,.mime="text/html",.size=sizeof(html)-1};
    web_page_t p={0};web_layout_t l={0};
    CHECK(!web_parse(&r,&p));CHECK(!web_layout(&p,200,measure,NULL,&l));
    CHECK(l.box_count>=7 && l.boxes[0].w==124 && l.boxes[0].x==5 && l.boxes[0].border==2);
    int bx=-1,by=-1,cx=-1,cy=-1,dx=-1,dy=-1,ex=-1,ey=-1;
    for(size_t i=0;i<l.count;i++){
        web_line_t *f=&l.lines[i];const char *s=p.blocks[f->block].text;
        if(!strcmp(s,"B")){bx=f->x;by=f->y;}
        if(!strcmp(s,"C")){cx=f->x;cy=f->y;}
        if(!strcmp(s,"D")){dx=f->x;dy=f->y;}
        if(!strcmp(s,"E")){ex=f->x;ey=f->y;}
    }
    CHECK(bx>=0 && cx>bx && by==cy);
    CHECK(dx>=0 && ex>dx && dy==ey);
    web_layout_free(&l);web_page_free(&p);return 0;
}
static int sizing_alignment(void) {
    char html[]="<div style='max-width:100px;margin-left:auto;margin-right:auto;text-align:center'>"
        "Centered</div><p style='text-align:right'>Right</p>"
        "<div style='display:flex;flex-direction:column;gap:9px'><div>First</div><div>Second</div></div>"
        "<img src='/pixel.bmp' width='60' height='40' style='width:30px;height:auto' alt='Sized'>";
    web_response_t r={.body=html,.url="https://example.com/",.mime="text/html",.size=sizeof(html)-1};
    fixture_t f={0};web_page_t p={0};web_layout_t l={0};
    CHECK(!web_parse_resources(&r,fixture,&f,&p));
    CHECK(!web_layout(&p,200,measure,NULL,&l));
    CHECK(l.box_count>=4 && l.boxes[0].x==50 && l.boxes[0].w==100);
    int centered=0,right=0,first=-1,second=-1,sized=0;
    for(size_t i=0;i<l.count;i++) {
        web_line_t *v=&l.lines[i];const char *s=p.blocks[v->block].text;
        if(!strcmp(s,"Centered"))centered=v->x==96;
        if(!strcmp(s,"Right"))right=v->x==195;
        if(!strcmp(s,"First"))first=v->y+v->h;
        if(!strcmp(s,"Second"))second=v->y;
        if(!strcmp(s,"Sized"))sized=v->w==30 && v->h==30;
    }
    CHECK(centered && right && first>=0 && second-first==9 && sized);
    web_layout_free(&l);
    CHECK(!web_layout(&p,80,measure,NULL,&l));
    CHECK(l.boxes[0].w==80 && l.boxes[0].x==0);
    web_layout_free(&l);web_page_free(&p);return 0;
}
static int embedded_and_large_css(void) {
    char html[]="<style>div{max-width:10rem} p{font-size:2rem}</style>"
        "<div><p>Scaled</p></div>"
        "<img alt='Embedded' src='data:image/bmp;base64,Qk06AAAAAAAAADYAAAAoAAAAAQAAAAEAAAABABgAAAAAAAQAAAAAAAAAAAAAAAAAAAAAAAAAAAD/AA=='>"
        "<img alt='Invalid' src='data:image/png;base64,!!!!'>";
    web_response_t r={.body=html,.mime="text/html",.size=sizeof(html)-1};
    web_page_t p={0};web_layout_t l={0};
    CHECK(!web_parse(&r,&p));
    CHECK(!web_layout(&p,300,measure,NULL,&l));
    CHECK(l.box_count && l.boxes[0].w==160);
    int scaled=0,embedded=0,invalid=0;
    for(size_t i=0;i<p.count;i++){
        web_block_t *b=&p.blocks[i];
        if(!strcmp(b->text,"Scaled"))scaled=b->scale==3;
        if(!strcmp(b->text,"Embedded"))embedded=b->pixels.rgba && !b->href && b->pixels.width==1;
        if(!strcmp(b->text,"Invalid"))invalid=!b->pixels.rgba;
    }
    CHECK(scaled && embedded && invalid && p.resources_failed==1);
    web_layout_free(&l);web_page_free(&p);return 0;
}
static int anchors(void) {
    char html[]="<p>First</p><h2 id='Розділ'>Heading</h2>"
        "<a name='legacy'></a><p>Last</p><a href='#Розділ'>Back</a>";
    web_response_t r={.body=html,.url="https://example.com/wiki/Test",.mime="text/html",.size=sizeof(html)-1};
    web_page_t p={0};web_layout_t l={0};
    CHECK(!web_parse(&r,&p));CHECK(!web_layout(&p,200,measure,NULL,&l));
    int heading=-1,last=-1;
    for(size_t i=0;i<l.count;i++){
        const web_line_t *f=&l.lines[i];const char *s=p.blocks[f->block].text;
        if(!strcmp(s,"Heading"))heading=f->y;
        if(!strcmp(s,"Last"))last=f->y;
    }
    CHECK(heading>0 && last>heading);
    CHECK(web_layout_anchor(&p,&l,"#Розділ")==heading);
    CHECK(web_layout_anchor(&p,&l,"#%D0%A0%D0%BE%D0%B7%D0%B4%D1%96%D0%BB")==heading);
    CHECK(web_layout_anchor(&p,&l,"#legacy")==last);
    CHECK(web_layout_anchor(&p,&l,"#missing")==-1 && web_layout_anchor(&p,&l,"#")==0);
    web_layout_free(&l);web_page_free(&p);return 0;
}
static int html_tables(void) {
    char html[]="<table><thead><tr><th>Name</th><th>Value</th></tr></thead>"
        "<tbody><tr><td>Alpha</td><td>One</td></tr><tr><td>Beta</td><td>Two</td></tr></tbody></table>";
    web_response_t r={.body=html,.mime="text/html",.size=sizeof(html)-1};
    web_page_t p={0};web_layout_t l={0};
    CHECK(!web_parse(&r,&p));CHECK(!web_layout(&p,200,measure,NULL,&l));
    int ax=-1,ay=-1,ox=-1,oy=-1,bx=-1,by=-1,tx=-1,ty=-1;
    for(size_t i=0;i<l.count;i++){
        const web_line_t *v=&l.lines[i];const char *s=p.blocks[v->block].text;
        if(!strcmp(s,"Alpha")){ax=v->x;ay=v->y;}
        if(!strcmp(s,"One")){ox=v->x;oy=v->y;}
        if(!strcmp(s,"Beta")){bx=v->x;by=v->y;}
        if(!strcmp(s,"Two")){tx=v->x;ty=v->y;}
    }
    CHECK(ax>=0 && ox>ax && ay==oy && bx==ax && tx==ox && by==ty && by>ay);
    web_layout_free(&l);web_page_free(&p);return 0;
}
static int modern_layout(void) {
    char html[]="<style>:root{--accent:#123456} .sample{color:var(--accent)}"
        "@media (max-width:600px){.sample{color:#abcdef}}"
        ".sample:before{content:'Before '}.sample:after{content:' After'}"
        ".decor{background:linear-gradient(to right,#123456,#fedcba);border-radius:4px;box-shadow:1px 2px 3px #666666}</style>"
        "<p class='sample'>Content</p><div class='decor'>Paint</div>"
        "<div style='display:flex'><div style='flex:1'>Left</div><div style='flex:2'>Right</div></div>"
        "<div style='position:fixed;top:5px;left:2px'>Fixed</div>"
        "<table><tr><td rowspan='2'>Span</td><td>One</td></tr><tr><td>Two</td></tr>"
        "<tr><td colspan='2'>Wide</td></tr></table>"
        "<svg width='20' height='10' viewBox='0 0 20 10'><rect width='20' height='10' fill='red'/></svg>";
    web_response_t r={.body=html,.mime="text/html",.size=sizeof(html)-1};
    web_page_t p={0};web_layout_t l={0};
    CHECK(!web_parse_viewport(&r,NULL,NULL,0,800,&p));
    CHECK(!web_layout(&p,300,measure,NULL,&l));
    int color=0,svg=0,fixed=0,one=-1,two=-1,before=0,after=0;
    for(size_t i=0;i<p.count;i++) {
        web_block_t *b=&p.blocks[i];
        if(strstr(b->text,"Content"))color=b->color==0x123456;
        if(strstr(b->text,"Before"))before=1;
        if(strstr(b->text,"After"))after=1;
        if(b->pixels.rgba && b->pixels.width==20 && b->pixels.height==10)svg=1;
    }
    for(size_t i=0;i<l.count;i++) {
        web_line_t *f=&l.lines[i];const char *s=p.blocks[f->block].text;
        if(!strcmp(s,"One"))one=f->x;
        if(!strcmp(s,"Two"))two=f->x;
        if(!strcmp(s,"Fixed"))fixed=f->position==WEB_POSITION_FIXED &&
            web_viewport_y(f->y,f->position,f->pin_top,f->pin_origin,100)==5;
    }
    CHECK(color && before && after && svg && fixed && one>=0 && one==two);
    web_layout_free(&l);
    CHECK(web_page_viewport(&p,NULL,400)>0);
    color=0;for(size_t i=0;i<p.count;i++)if(strstr(p.blocks[i].text,"Content"))color=p.blocks[i].color==0xabcdef;
    CHECK(color);
    web_page_free(&p);
    return 0;
}
static int image_and_text_properties(void){
    char html[]="<style>p{line-height:26px;text-indent:20px;text-decoration:underline;text-decoration-color:red;text-decoration-thickness:2px}</style>"
        "<p>Indented</p><div style='display:flex;flex-direction:row-reverse'><div style='width:40px'>Left</div><div style='width:40px'>Right</div></div>";
    web_response_t r={.body=html,.mime="text/html",.size=sizeof(html)-1};web_page_t p={0};web_layout_t l={0};
    CHECK(!web_parse(&r,&p));
    size_t i=text_block(&p,"Indented");CHECK(i!=SIZE_MAX&&p.blocks[i].text_indent==20&&p.blocks[i].decoration_color_set&&p.blocks[i].decoration_color==0xff0000&&p.blocks[i].decoration_thickness==2);
    CHECK(!web_layout(&p,300,measure,NULL,&l));
    int a=-1,b=-1;for(size_t j=0;j<l.count;j++){if(l.lines[j].block==text_block(&p,"Left"))a=l.lines[j].x;if(l.lines[j].block==text_block(&p,"Right"))b=l.lines[j].x;}
    CHECK(a>b&&b>=0);web_layout_free(&l);web_page_free(&p);return 0;
}
static int nested_scroll(void){
    char html[]="<div style='height:24px;width:100px;overflow:auto'><p>A</p><p>B</p><p>C</p></div>";
    web_response_t r={.body=html,.mime="text/html",.size=sizeof(html)-1};web_page_t p={0};web_layout_t l={0};
    CHECK(!web_parse(&r,&p)&&!web_layout(&p,200,measure,NULL,&l));
    CHECK(l.box_count&&l.boxes[0].scroll_max_y>0&&l.count);
    int y=l.lines[0].y;CHECK(web_layout_scroll_at(&l,5,5,0,10,0));
    CHECK(l.boxes[0].scroll_y==10&&l.lines[0].y==y-10);
    web_layout_free(&l);web_page_free(&p);return 0;
}
static int font_policy(void){
    CHECK(web_resource_allowed("https://example.com/","https://example.com/f.woff2",WEB_RESOURCE_FONT,1));
    CHECK(!web_resource_allowed("https://example.com/","https://cdn.example/f.woff2",WEB_RESOURCE_FONT,1));
    return 0;
}
static int local_face_and_scale(void){
    char html[]="<style>@font-face{font-family:MyAlias;src:local('DejaVu Sans')} div{font-family:MyAlias;width:80px;height:30px;transform:scale(2);transform-origin:left top}</style><div>Alias</div>";
    web_response_t r={.body=html,.mime="text/html",.size=sizeof(html)-1};web_page_t p={0};web_layout_t l={0};
    CHECK(!web_parse(&r,&p)&&!web_layout(&p,200,measure,NULL,&l));
    size_t i=text_block(&p,"Alias");CHECK(i!=SIZE_MAX&&!strcmp(p.blocks[i].font_local,"DejaVu Sans"));
    CHECK(l.box_count&&l.boxes[0].w==160&&l.boxes[0].x==0&&l.count&&l.lines[0].visual_scale==2000);
    web_layout_free(&l);web_page_free(&p);return 0;
}
static int css_animation(void){
    char html[]="<style>@keyframes move{from{transform:translateX(0px)}to{transform:translateX(40px)}}div{animation:move 1s linear forwards}</style><div>Move</div>";
    web_response_t r={.body=html,.mime="text/html",.size=sizeof(html)-1};web_page_t p={0};web_layout_t l={0};
    CHECK(!web_parse(&r,&p)&&!web_layout(&p,200,measure,NULL,&l)&&l.animated&&l.count);
    int x=l.lines[0].x;web_layout_animate(&l,1000);CHECK(web_layout_animate(&l,1500)&&l.lines[0].x==x+20);
    CHECK(web_layout_animate(&l,2000)&&l.lines[0].x==x+40&&!l.animated);
    web_layout_free(&l);web_page_free(&p);return 0;
}
static int stacking_order(void){
    char html[]="<div style='position:relative;z-index:2'><div style='position:relative;z-index:100'>Nested</div></div><div style='position:relative;z-index:3'>Top</div>";
    web_response_t r={.body=html,.mime="text/html",.size=sizeof(html)-1};web_page_t p={0};web_layout_t l={0};
    CHECK(!web_parse(&r,&p)&&!web_layout(&p,200,measure,NULL,&l));
    size_t a=SIZE_MAX,b=SIZE_MAX;for(size_t i=0;i<l.paint_count;i++)if(!l.paint[i].is_box){
        size_t block=l.lines[l.paint[i].index].block;
        if(block==text_block(&p,"Nested"))a=i;if(block==text_block(&p,"Top"))b=i;
    }
    CHECK(a!=SIZE_MAX&&b!=SIZE_MAX&&a<b);web_layout_free(&l);web_page_free(&p);return 0;
}
static int independent_borders(void){
    char html[]="<div style='width:100px;border:2px solid red;border-left:5px solid blue;border-bottom-color:green;border-radius:8px 4px 2px 1px;border-top-right-radius:12px'>Border</div>";
    web_response_t r={.body=html,.mime="text/html",.size=sizeof(html)-1};web_page_t p={0};web_layout_t l={0};
    CHECK(!web_parse(&r,&p)&&!web_layout(&p,200,measure,NULL,&l));
    CHECK(l.box_count&&l.boxes[0].border_sides[0]==2&&l.boxes[0].border_sides[3]==5&&l.boxes[0].border_colors[3]==0x0000ff&&l.boxes[0].border_colors[2]==0x008000);
    CHECK(l.boxes[0].corners[0]==8&&l.boxes[0].corners[1]==12&&l.boxes[0].corners[2]==2&&l.boxes[0].corners[3]==1);
    web_layout_free(&l);web_page_free(&p);return 0;
}
static int css_fonts(void){
    char html[]="<div style='font-family:monospace;font-size:20px;font-weight:700;font-style:italic'>Styled</div>";
    web_response_t r={.body=html,.mime="text/html",.size=sizeof(html)-1};web_page_t p={0};
    CHECK(!web_parse(&r,&p));size_t i=text_block(&p,"Styled");
    CHECK(i!=SIZE_MAX&&p.blocks[i].font_px==20&&p.blocks[i].font_weight==700&&p.blocks[i].font_italic&&!strcmp(p.blocks[i].font_family,"monospace"));
    web_page_free(&p);return 0;
}
static int css_background(void){
    char html[]="<style>div{background-image:url('/img.png');background-size:cover;background-position:center center;background-repeat:no-repeat;height:40px}</style><div>Image</div>";
    web_response_t r={.body=html,.url="https://example.com/page",.mime="text/html",.size=sizeof(html)-1};web_page_t p={0};
    CHECK(!web_parse(&r,&p));
    int found=0;for(size_t i=0;i<p.count;i++)if(p.blocks[i].box_kind==1&&p.blocks[i].src&&!strcmp(p.blocks[i].src,"https://example.com/img.png")&&p.blocks[i].box.bg_size==1&&p.blocks[i].box.bg_repeat==1&&p.blocks[i].box.bg_x==50)found=1;
    CHECK(found);web_page_free(&p);return 0;
}
static int clip_and_translate(void){
    char html[]="<div style='width:80px;height:20px;overflow:hidden;transform:translate(10px, 5px)'><p style='white-space:nowrap'>Long long long long text</p></div>";
    web_response_t r={.body=html,.mime="text/html",.size=sizeof(html)-1};web_page_t p={0};web_layout_t l={0};
    CHECK(!web_parse(&r,&p)&&!web_layout(&p,200,measure,NULL,&l));
    CHECK(l.box_count&&l.boxes[0].x==10&&l.boxes[0].h==20&&l.boxes[0].overflow_x&&l.boxes[0].overflow_y);
    CHECK(l.count&&l.lines[0].clip_parent==1);
    int rect[4]={0,0,200,200};web_layout_clip(&l,1,0,rect);CHECK(rect[0]==10&&rect[2]==80&&rect[3]==20);
    web_layout_free(&l);web_page_free(&p);return 0;
}
static int css_arithmetic(void){
    char html[]="<style>#a{width:calc(20px + 10px * 2);height:clamp(10px,50px,30px)} #b{width:min(120px,90px);height:max(10px,20px)}</style>"
        "<div id=a>A</div><div id=b>B</div><div style='width:calc(2rem + 8px)'>C</div>";
    web_response_t r={.body=html,.mime="text/html",.size=sizeof(html)-1};web_page_t p={0};CHECK(!web_parse(&r,&p));
    int a=0,b=0,c=0;for(size_t i=0;i<p.count;i++)if(p.blocks[i].box_kind==1){
        web_box_style_t *v=&p.blocks[i].box;if(v->width==40&&v->height==30)a=1;if(v->width==90&&v->height==20)b=1;if(v->width==40&&!v->height)c=1;
    }
    CHECK(a&&b&&c);web_page_free(&p);return 0;
}
static int multiline_layout(void){
    char html[]="<div style='display:flex;flex-wrap:wrap;width:100px;gap:4px'><div style='width:60px'>Alpha</div><div style='width:60px'>Beta</div></div>"
        "<div style='display:grid;grid-template-columns:40px 1fr;grid-template-rows:30px 40px'><div style='grid-column:2;grid-row:2'>Gamma</div></div>";
    web_response_t r={.body=html,.mime="text/html",.size=sizeof(html)-1};web_page_t p={0};web_layout_t l={0};
    CHECK(!web_parse(&r,&p)&&!web_layout(&p,200,measure,NULL,&l));
    int a=-1,b=-1,g=-1;
    for(size_t i=0;i<l.count;i++){if(l.lines[i].block==text_block(&p,"Alpha"))a=l.lines[i].y;if(l.lines[i].block==text_block(&p,"Beta"))b=l.lines[i].y;if(l.lines[i].block==text_block(&p,"Gamma"))g=l.lines[i].x;}
    CHECK(a>=0&&b>a&&g>=40);web_layout_free(&l);web_page_free(&p);return 0;
}
static int modern_properties(void){
    char html[]="<style>#a{inline-size:180px;min-inline-size:120px;padding-inline:8px 12px;margin-block:4px 6px;aspect-ratio:2/1}"
        "#b{line-height:30px;text-transform:uppercase;visibility:hidden}#c{white-space:nowrap;pointer-events:none}"
        "ul{list-style:none}</style><div id=a>Box</div><p id=b>hidden text</p><p id=c>One two three four</p><ul><li>Markerless</li></ul>";
    web_response_t r={.body=html,.mime="text/html",.size=sizeof(html)-1};web_page_t p={0};web_layout_t l={0};
    CHECK(!web_parse(&r,&p));
    size_t hidden=text_block(&p,"HIDDEN TEXT"),plain=text_block(&p,"One two");
    CHECK(hidden!=SIZE_MAX&&p.blocks[hidden].hidden&&p.blocks[hidden].line_height==30);
    CHECK(plain!=SIZE_MAX&&p.blocks[plain].pointer_none&&p.blocks[plain].whitespace==WEB_SPACE_NOWRAP);
    int found=0;for(size_t i=0;i<p.count;i++){const web_box_style_t *b=&p.blocks[i].box;if(b->width==180&&b->padding[3]==8&&b->padding[1]==12&&b->margin[0]==4&&b->margin[2]==6&&b->aspect_w==2)found=1;}
    CHECK(found&&text_block(&p,"- Markerless")==SIZE_MAX);
    CHECK(!web_layout(&p,100,measure,NULL,&l));web_layout_free(&l);web_page_free(&p);return 0;
}
static int complex_selectors(void){
    char html[]="<style>p:not(.skip,.green){color:red} :is(.green,.other){color:green} "
        "li:nth-child(2) span{color:blue} @media (min-width: 39.5em){p.responsive{color:orange}}"
        "div:where(.hidden){display:none}</style>"
        "<p>Red</p><p class=skip>Plain</p><p class=green>Green</p>"
        "<ul><li>First</li><li><span>Second</span></li></ul><p class=responsive>Responsive</p><div class=hidden>NOT_VISIBLE</div>";
    web_response_t r={.body=html,.mime="text/html",.size=sizeof(html)-1};web_page_t p={0};
    CHECK(!web_parse(&r,&p));
    size_t a=text_block(&p,"Red"),b=text_block(&p,"Plain"),c=text_block(&p,"Green"),e=text_block(&p,"Second"),f=text_block(&p,"Responsive");
    CHECK(a!=SIZE_MAX&&p.blocks[a].color==0xff0000);
    CHECK(b!=SIZE_MAX&&p.blocks[b].color!=0xff0000);
    CHECK(c!=SIZE_MAX&&p.blocks[c].color==0x008000);
    CHECK(e!=SIZE_MAX&&p.blocks[e].color==0x0000ff);
    CHECK(f!=SIZE_MAX&&p.blocks[f].color==0xffa500&&text_block(&p,"NOT_VISIBLE")==SIZE_MAX);
    web_page_free(&p);return 0;
}
static int js_form_state(void){
    char html[]="<p id=out>Old</p><input id=q value=old><input id=c type=checkbox>"
        "<select id=s><option value=a>A</option><option value=b>B</option></select>"
        "<script>const q=document.getElementById('q'),c=document.getElementById('c'),s=document.getElementById('s');"
        "q.value='new';c.checked=true;s.value='b';"
        "if(q.value!=='new'||q.getAttribute('value')!=='old'||!c.checked||s.selectedIndex!==1)throw Error('form state');"
        "q.addEventListener('input',()=>document.getElementById('out').textContent=q.value);</script>";
    web_response_t r={.body=html,.mime="text/html",.size=sizeof(html)-1};web_page_t p={0};
    CHECK(!web_parse_scripted(&r,NULL,NULL,&p)&&!p.script_errors);
    unsigned input=0;web_form_info_t info;
    for(size_t i=0;i<p.count;i++)if(p.blocks[i].control&&!web_form_info(&p,p.blocks[i].control,&info)&&info.kind==WEB_FORM_TEXT){input=info.id;CHECK(!strcmp(info.value,"new"));}
    CHECK(input&&!web_form_set(&p,input,"From GUI",0));
    CHECK(web_page_tick(&p,NULL)>0&&text_block(&p,"From GUI")!=SIZE_MAX);web_page_free(&p);return 0;
}
/* Feature-detection scripts assign deliberately unusual values to detached
 * inputs. Native UI constraints must not abort a normal JavaScript setter. */
static int js_form_value_sanitization(void){
    char html[]="<p id=out>Old</p><input id=q maxlength=2 value=old><textarea id=t maxlength=1>Old</textarea>"
        "<script>const q=document.getElementById('q'),t=document.getElementById('t');"
        "if(q.value!=='old'||t.value!=='Old')throw Error('initial value truncated by maxlength');"
        "q.value='long\\r\\nvalue';if(q.value!=='longvalue'||q.getAttribute('value')!=='old')throw Error('input sanitation');"
        "t.value='a\\r\\nb\\rc\\nd';if(t.value!=='a\\nb\\nc\\nd')throw Error('textarea sanitation');"
        "const x=document.createElement('input');x.setAttribute('maxlength','1');"
        "x.type='email';x.value=' \\tfoo@example.com\\r\\n ';if(x.value!=='foo@example.com')throw Error('email sanitation');"
        "x.type='checkbox';x.value='yes';x.checked=true;if(x.value!=='yes'||!x.checked)throw Error('checkbox mode');"
        "x.type='text';x.value='probe';if(x.value!=='probe')throw Error('text mode');"
        "x.value=null;if(x.value!=='')throw Error('null value');"
        "document.getElementById('out').textContent='Value probes OK';</script>";
    web_response_t r={.body=html,.mime="text/html",.size=sizeof(html)-1};
    web_page_t p={0};CHECK(!web_parse_scripted(&r,NULL,NULL,&p));
    CHECK(!p.script_errors&&text_block(&p,"Value probes OK")!=SIZE_MAX);
    unsigned input=0;
    for(size_t i=0;i<p.count;i++){
        web_form_info_t info;
        if(p.blocks[i].control&&!web_form_info(&p,p.blocks[i].control,&info)&&!strcmp(info.value,"longvalue"))input=info.id;
    }
    CHECK(input);
    CHECK(web_form_set(&p,input,"even longer",0)!=0);
    CHECK(!web_form_set(&p,input,"short",0));
    CHECK(!web_form_set(&p,input,"ok",0));
    CHECK(web_form_set(&p,input,"long",0)!=0);
    web_page_free(&p);return 0;
}
static int secure_form(void){
    char html[]="<form method=post action='/session'><input type=hidden name=token value=abc>"
        "<input type=password name=password required><button>Login</button></form>";
    web_response_t r={.body=html,.url="https://example.com/login",.mime="text/html",.size=sizeof(html)-1,.has_csp=1,.csp="form-action 'self'"};
    web_page_t p={0};CHECK(!web_parse(&r,&p));unsigned pass=0,submit=0;web_form_info_t info;char error[128];
    for(size_t i=0;i<p.count;i++)if(p.blocks[i].control&&!web_form_info(&p,p.blocks[i].control,&info)){
        if(info.kind==WEB_FORM_PASSWORD)pass=info.id;if(info.kind==WEB_FORM_SUBMIT)submit=info.id;
    }
    CHECK(pass&&submit&&!web_form_set(&p,pass,"a+b & c",0));
    web_form_request_t *q=web_form_prepare(&p,submit,error,sizeof(error));
    CHECK(q&&q->body&&!strcmp(q->body,"token=abc&password=a%2Bb+%26+c")&&!strcmp(q->url,"https://example.com/session"));
    web_form_request_free(q);web_page_free(&p);
    strcpy(r.csp,"form-action 'none'");CHECK(!web_parse(&r,&p));CHECK(!web_form_prepare(&p,submit,error,sizeof(error)));web_page_free(&p);
    r.url="http://example.com/login";strcpy(r.csp,"form-action 'self'");CHECK(!web_parse(&r,&p));CHECK(!web_form_prepare(&p,submit,error,sizeof(error)));web_page_free(&p);
    return 0;
}
static int form_controls(void){
    char html[]="<form action='/search'><input type=password name=p><button type=button>Menu</button>"
        "<select name=lang><option value=uk>Ukrainian</option><option value=en selected>English</option></select>"
        "<input type=radio name=r value=a checked><input type=radio name=r value=b><button type=reset>Reset</button><button>Send</button></form>";
    web_response_t r={.body=html,.url="https://example.com/",.mime="text/html",.size=sizeof(html)-1};
    web_page_t p={0};CHECK(!web_parse(&r,&p));unsigned pass=0,menu=0,sel=0,radio[2]={0},count=0,reset=0,submit=0;
    web_form_info_t info;
    for(size_t i=0;i<p.count;i++){
        if(!p.blocks[i].control||web_form_info(&p,p.blocks[i].control,&info))continue;
        switch(info.kind){case WEB_FORM_PASSWORD:pass=info.id;break;case WEB_FORM_BUTTON:menu=info.id;break;
        case WEB_FORM_SELECT:sel=info.id;break;case WEB_FORM_RADIO:if(count<2)radio[count++]=info.id;break;
        case WEB_FORM_RESET:reset=info.id;break;case WEB_FORM_SUBMIT:submit=info.id;break;}
    }
    CHECK(pass&&menu&&sel&&reset&&submit&&count==2);
    CHECK(!web_form_set(&p,pass,"secret",0));char error[160];
    CHECK(!web_form_submit(&p,submit,error,sizeof(error)));
    CHECK(!web_form_select(&p,sel,0)&&!web_form_set(&p,radio[1],NULL,1));
    CHECK(!web_form_info(&p,radio[0],&info)&&!info.checked);
    CHECK(!web_form_info(&p,sel,&info)&&!strcmp(info.value,"uk"));
    CHECK(!web_form_activate(&p,reset));CHECK(!web_form_info(&p,pass,&info)&&!*info.value);
    CHECK(!web_form_info(&p,sel,&info)&&!strcmp(info.value,"en"));
    web_page_free(&p);return 0;
}
static int forms(void) {
    char html[]="<form action='/search?old=1#top'><input type=hidden name=lang value=uk>"
        "<input type=search name=q placeholder='Search' required maxlength=100>"
        "<input type=checkbox name=exact value=yes checked>"
        "<input disabled name=disabled value=skip><button name=go value=1>Search</button></form>"
        "<form action='/other' method=post><textarea name=q>Old</textarea><button>Send</button></form>"
        "<form action='https://other.example/'><input name=q><button>Send</button></form>";
    web_response_t r={.body=html,.url="https://example.com/",.mime="text/html",.size=sizeof(html)-1};
    web_page_t p={0};web_layout_t l={0};char error[128];
    CHECK(!web_parse(&r,&p));
    unsigned search=0,check=0,submit=0,post=0,cross=0;
    for(size_t i=0;i<p.count;i++){
        web_form_info_t v;
        if(!p.blocks[i].control || web_form_info(&p,p.blocks[i].control,&v))continue;
        if(v.kind==WEB_FORM_TEXT && !strcmp(v.placeholder,"Search"))search=v.id;
        if(v.kind==WEB_FORM_CHECKBOX)check=v.id;
        if(v.kind==WEB_FORM_SUBMIT && !strcmp(v.label,"Search"))submit=v.id;
        if(v.kind==WEB_FORM_TEXT && !strcmp(v.value,"Old"))post=v.id;
        if(v.kind==WEB_FORM_TEXT && !v.disabled && !*v.placeholder && !*v.value)cross=v.id;
    }
    CHECK(search && check && submit && post && cross);
    CHECK(!web_form_submit(&p,search,error,sizeof(error)));
    CHECK(!web_form_set(&p,search,"MyOS & тест",0));
    char *url=web_form_submit(&p,search,error,sizeof(error));
    CHECK(url && !strcmp(url,"https://example.com/search?lang=uk&q=MyOS+%26+%D1%82%D0%B5%D1%81%D1%82&exact=yes&go=1#top"));
    free(url);
    CHECK(!web_form_set(&p,check,NULL,0));
    url=web_form_submit(&p,submit,error,sizeof(error));
    CHECK(url && !strstr(url,"exact="));free(url);
    CHECK(!web_form_submit(&p,post,error,sizeof(error)));
    web_form_request_t *request=web_form_prepare(&p,post,error,sizeof(error));
    CHECK(request&&request->body&&!strcmp(request->body,"q=Old")&&!strcmp(request->url,"https://example.com/other"));web_form_request_free(request);
    CHECK(!web_form_submit(&p,cross,error,sizeof(error)));
    CHECK(!web_layout(&p,400,measure,NULL,&l));
    unsigned found=0;
    for(size_t i=0;i<l.count;i++)if(p.blocks[l.lines[i].block].control==search)found|=l.lines[i].w>0 && l.lines[i].h>=32;
    CHECK(found);
    web_layout_free(&l);web_page_free(&p);
    char search_html[]="<form action='/search'><textarea name=q rows=1></textarea>"
        "<input type=submit name=first value=Search>"
        "<input type=submit name=second value=Other>"
        "<button type=button name=ignored>Ignored</button></form>";
    r.body=search_html;r.size=sizeof(search_html)-1;
    CHECK(!web_parse(&r,&p));
    unsigned field=0,second=0;
    for(size_t i=0;i<p.count;i++){
        web_form_info_t info;
        if(!p.blocks[i].control || web_form_info(&p,p.blocks[i].control,&info))continue;
        if(info.kind==WEB_FORM_TEXT)field=info.id;
        if(info.kind==WEB_FORM_SUBMIT && !strcmp(info.label,"Other"))second=info.id;
    }
    CHECK(field && second && !web_form_set(&p,field,"a+b",0));
    url=web_form_submit(&p,second,error,sizeof(error));
    CHECK(url && !strcmp(url,"https://example.com/search?q=a%2Bb&second=Other"));
    free(url);
    CHECK(!web_layout(&p,120,measure,NULL,&l));
    web_form_info_t saved;
    CHECK(!web_form_info(&p,field,&saved) && !strcmp(saved.value,"a+b"));
    web_layout_free(&l);web_page_free(&p);return 0;
}
static int scoped_css(void){
    char html[]="<style>:root{--fg:red}.group{--fg:blue}.group span, p{color:var(--fg)}</style><div class=group><span>Blue</span></div><p>Red</p>";
    web_response_t r={.body=html,.mime="text/html",.size=sizeof(html)-1};web_page_t p={0};
    CHECK(!web_parse(&r,&p));size_t a=text_block(&p,"Blue"),b=text_block(&p,"Red");
    CHECK(a!=SIZE_MAX&&b!=SIZE_MAX&&p.blocks[a].color==0x0000ff&&p.blocks[b].color==0xff0000);web_page_free(&p);return 0;
}
static int root_layout(void){
    char html[]="<style>html{height:100%}body{height:100%;display:flex;flex-direction:column}</style><div style='height:50%'>Half</div>";
    web_response_t r={.body=html,.mime="text/html",.size=sizeof(html)-1};web_page_t p={0};web_layout_t l={0};
    CHECK(!web_parse(&r,&p)&&web_page_viewport_size(&p,NULL,400,300)>0&&!web_layout(&p,400,measure,NULL,&l));
    CHECK(l.box_count>=3&&l.boxes[0].h>=300&&l.boxes[1].h>=300&&l.boxes[2].h>=150);web_layout_free(&l);web_page_free(&p);return 0;
}
static int css_shorthand_text(void){
    char html[]="<style>.a{font:italic 700 20px/24px monospace;letter-spacing:2px;word-spacing:3px;background:red no-repeat center;border-width:2px 4px;line-clamp:2}</style><div class=a>Styled</div>";
    web_response_t r={.body=html,.mime="text/html",.size=sizeof(html)-1};web_page_t p={0};
    CHECK(!web_parse(&r,&p));size_t i=text_block(&p,"Styled");CHECK(i!=SIZE_MAX&&p.blocks[i].font_px==20&&p.blocks[i].font_italic&&p.blocks[i].font_weight==700&&p.blocks[i].letter_spacing==2&&p.blocks[i].word_spacing==3);
    web_page_free(&p);return 0;
}
static int svg_references(void){
    char html[]="<svg width='12' height='12' style='color:red;fill:currentColor'><defs><g id='tile'><rect width='4' height='4'/></g></defs><use href='#tile' x='2' y='2'/></svg>";
    web_response_t r={.body=html,.mime="text/html",.size=sizeof(html)-1};web_page_t p={0};CHECK(!web_parse(&r,&p));
    int found=0;for(size_t i=0;i<p.count;i++)if(p.blocks[i].pixels.rgba){const gd_rgba_t *v=&p.blocks[i].pixels;CHECK(v->width==12&&v->height==12);const unsigned char *pixel=v->rgba+(3*v->width+3)*4;CHECK(pixel[0]>240&&pixel[1]<10&&pixel[2]<10&&pixel[3]>240);found=1;}
    CHECK(found);web_page_free(&p);return 0;
}
static int alpha_and_affine(void){
    char html[]="<div style='width:80px;height:40px;opacity:.5;background-color:rgba(255,0,0,.25);transform:rotate(90deg) translateX(5px)'>Turn</div>";
    web_response_t r={.body=html,.mime="text/html",.size=sizeof(html)-1};web_page_t p={0};web_layout_t l={0};
    CHECK(!web_parse(&r,&p)&&!web_layout(&p,200,measure,NULL,&l));
    CHECK(l.box_count&&l.boxes[0].opacity_set&&l.boxes[0].opacity==128&&l.boxes[0].affine_set&&l.boxes[0].background_alpha>=63&&l.boxes[0].background_alpha<=64);
    CHECK(l.paint_count&&l.paint[l.paint_count-1].is_box==2);web_layout_free(&l);web_page_free(&p);return 0;
}
static int interaction_css(void){
    char html[]="<style>span{color:#111111}.group:hover span{color:#ff0000}.group span:active{color:#0000ff}.group:focus-within span{background-color:#eeeeee}span:focus-visible{font-weight:700}</style><div class=group><span>Interactive</span></div>";
    web_response_t r={.body=html,.mime="text/html",.size=sizeof(html)-1};web_page_t p={0};
    CHECK(!web_parse(&r,&p));size_t k=text_block(&p,"Interactive");CHECK(k!=SIZE_MAX&&p.blocks[k].color==0x111111);
    CHECK(web_page_interaction(&p,NULL,k,SIZE_MAX,SIZE_MAX,0)==1);
    k=text_block(&p,"Interactive");CHECK(k!=SIZE_MAX&&p.blocks[k].color==0xff0000);
    CHECK(web_page_interaction(&p,NULL,k,k,k,1)==1);
    k=text_block(&p,"Interactive");CHECK(k!=SIZE_MAX&&p.blocks[k].color==0x0000ff&&p.blocks[k].background==0xeeeeee&&p.blocks[k].font_weight==700);
    CHECK(web_page_interaction(&p,NULL,SIZE_MAX,SIZE_MAX,SIZE_MAX,0)==1);
    k=text_block(&p,"Interactive");CHECK(k!=SIZE_MAX&&p.blocks[k].color==0x111111);web_page_free(&p);return 0;
}
static int styled_form_geometry(void){
    char html[]="<input style='width:100px;height:24px;padding:4px;border:2px solid red;box-sizing:content-box'>";
    web_response_t r={.body=html,.mime="text/html",.size=sizeof(html)-1};web_page_t p={0};web_layout_t l={0};
    CHECK(!web_parse(&r,&p)&&!web_layout(&p,400,measure,NULL,&l));
    int found=0;for(size_t i=0;i<l.count;i++)if(p.blocks[l.lines[i].block].control){CHECK(l.lines[i].w==112&&l.lines[i].h==36);found=1;}
    CHECK(found);web_layout_free(&l);web_page_free(&p);return 0;
}
int main(void) {
    CHECK(web_init()==0);
    char *url=web_url("https://example.com/a/b","../next");
    CHECK(url && !strcmp(url,"https://example.com/next"));
    free(url);
    CHECK(!web_url(NULL,"file:///etc/passwd"));
    CHECK(!web_url(NULL,"https://user:pass@example.com/"));
    CHECK(!web_url("https://example.com/","javascript:alert(1)"));

    char html[]="<title>Web Test</title><h1>Heading</h1><p>Hello world</p>"
        "<script>NOT_VISIBLE</script><p hidden>NOT_VISIBLE</p>"
        "<p style='display:none'>NOT_VISIBLE</p><p style='color:red'>Red</p>"
        "<a href='/next'>Link</a><img src='/image.png' alt='Picture'>";
    web_response_t r={.body=html,.url="https://example.com/",.mime="text/html",.size=sizeof(html)-1};
    web_page_t page={0};
    CHECK(!web_parse(&r,&page));
    CHECK(page.title && !strcmp(page.title,"Web Test"));
    int heading=0,link=0,image=0,red=0;
    for(size_t i=0;i<page.count;i++) {
        web_block_t *b=&page.blocks[i];
        CHECK(!strstr(b->text,"NOT_VISIBLE"));
        if(!strcmp(b->text,"Heading")) heading=b->scale==2;
        if(!strcmp(b->text,"Link")) link=b->href && !strcmp(b->href,"https://example.com/next");
        if(!strcmp(b->text,"Picture")) image=b->href && !strcmp(b->href,"https://example.com/image.png");
        if(!strcmp(b->text,"Red")) red=b->color==0xff0000;
    }
    CHECK(heading && link && image && red);
    web_layout_t layout={0};
    CHECK(!web_layout(&page,5,measure,NULL,&layout));
    CHECK(layout.count>page.count && !layout.truncated);
    for(size_t i=0;i<layout.count;i++) {
        web_line_t *l=&layout.lines[i];
        CHECK(l->block<page.count && l->length>0);
        CHECK(l->start+l->length<=strlen(page.blocks[l->block].text));
    }
    web_layout_free(&layout); web_page_free(&page);
    gd_rgba_t pixels={0};
    CHECK(!gd_rgba_decode(bmp,sizeof(bmp),&pixels));
    CHECK(pixels.width==1 && pixels.height==1 && pixels.rgba);
    CHECK(pixels.rgba[0]==255 && pixels.rgba[1]==0 && pixels.rgba[2]==0 && pixels.rgba[3]==255);
    gd_rgba_free(&pixels);
    CHECK(gd_rgba_decode(bmp,3,&pixels)!=0);
    int failures=0;
#define RUN(test) do { if(test()){fprintf(stderr,"webtest: FAILED %s\n",#test);failures++;}else printf("webtest: OK %s\n",#test); } while(0)
    RUN(live_dom_collections);
    RUN(long_microtask_queue);
    RUN(web_crypto_basics);
    RUN(request_bodies_and_xhr);
    RUN(rendering);
    RUN(progressive_document);
    RUN(dynamic_dom);
    RUN(cssom_dom);
    RUN(module_script);
    RUN(csp_sources);
    RUN(csp_policy);
    RUN(event_capture);
    RUN(dynamic_script);
    RUN(event_loop);
    RUN(script_initial_loading_watchdog);
    RUN(script_thread_handoff);
    RUN(window_and_cssom_view);
    RUN(script_watchdog);
    RUN(script_render_invalidation);
    RUN(script_idle_and_styles);
    RUN(web_interfaces);
    RUN(modern_web_apis);
    RUN(observers_and_geometry);
    RUN(dom_legacy);
    RUN(extended_html_css);
    RUN(boxes);
    RUN(sizing_alignment);
    RUN(embedded_and_large_css);
    RUN(anchors);
    RUN(html_tables);
    RUN(modern_layout);
    RUN(forms);
    RUN(form_controls);
    RUN(secure_form);
    RUN(js_form_state);
    RUN(js_form_value_sanitization);
    RUN(complex_selectors);
    RUN(modern_properties);
    RUN(multiline_layout);
    RUN(css_arithmetic);
    RUN(clip_and_translate);
    RUN(css_background);
    RUN(css_fonts);
    RUN(independent_borders);
    RUN(stacking_order);
    RUN(css_animation);
    RUN(local_face_and_scale);
    RUN(font_policy);
    RUN(nested_scroll);
    RUN(scoped_css);
    RUN(root_layout);
    RUN(css_shorthand_text);
    RUN(svg_references);
    RUN(alpha_and_affine);
    RUN(interaction_css);
    RUN(styled_form_geometry);
    RUN(image_and_text_properties);
    web_shutdown();
    if(failures){fprintf(stderr,"webtest: %d groups failed\n",failures);return 1;}
    puts("webtest: OK");
    return 0;
}
