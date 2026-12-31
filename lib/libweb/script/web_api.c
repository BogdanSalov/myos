/* Native async GET transport. A worker owns only C data; JS values are
 * created and consumed exclusively on the owning thread. */
#include "script.h"
#include "../network/session.h"
#include <stdlib.h>
#include <string.h>

static JSValue report(JSContext *ctx,JSValueConst self,int argc,JSValueConst *argv) {
    (void)self;
    if(argc<2)return JS_UNDEFINED;
    int32_t kind=0;if(JS_ToInt32(ctx,&kind,argv[0]))return JS_EXCEPTION;
    size_t len=0;const char *message=JS_ToCStringLen(ctx,&len,argv[1]);
    if(!message)return JS_EXCEPTION;
    web_script_t *s=JS_GetContextOpaque(ctx);
    web_script_report(s,kind==2||kind==3?"error":kind==1?"warn":"log",message,len);
    if(kind==3)s->callback_errors++;
    JS_FreeCString(ctx,message);return JS_UNDEFINED;
}
static JSValue now(JSContext *ctx,JSValueConst self,int argc,JSValueConst *argv) {
    (void)self;(void)argc;(void)argv;
    return JS_NewFloat64(ctx,(double)web_script_now());
}
static void *download(void *opaque) {
    web_js_request_t *r=opaque;
    r->ok=!web_fetch_internal(r->url,&r->cancel,&r->response,1,0,NULL,WEB_RESOURCE_BODY_MAX) &&
        r->response.url && web_same_origin(r->url,r->response.url) &&
        r->response.status>=200 && r->response.status<600 &&
        !(r->response.status>=300 && r->response.status<400);
    __atomic_store_n(&r->done,1,__ATOMIC_RELEASE);
    return NULL;
}
static JSValue request(JSContext *ctx,JSValueConst self,int argc,JSValueConst *argv) {
    (void)self;
    web_script_t *s=JS_GetContextOpaque(ctx);
    if(argc!=2 || !JS_IsFunction(ctx,argv[1]) || !s->base || s->requests>=32)
        return JS_ThrowTypeError(ctx,"request unavailable");
    size_t n=0; const char *raw=JS_ToCStringLen(ctx,&n,argv[0]);
    if(!raw) return JS_EXCEPTION;
    char *url=n<=WEB_URL_MAX && !memchr(raw,0,n)?web_url(s->base,raw):NULL;
    JS_FreeCString(ctx,raw);
    if(!url || !web_same_origin(s->base,url)) {free(url);return JS_ThrowTypeError(ctx,"same-origin requests only");}
    if(!web_csp_allow(s->csp,CSP_CONNECT,s->base,url,NULL,0,NULL,0)){free(url);return JS_ThrowTypeError(ctx,"connect-src blocked request");}
    web_js_request_t *r=NULL;
    for(unsigned i=0;i<WEB_JS_REQUESTS;i++) if(!s->network[i].active){r=&s->network[i];break;}
    if(!r){free(url);return JS_ThrowRangeError(ctx,"concurrent request limit");}
    *r=(web_js_request_t){.url=url,.callback=JS_DupValue(ctx,argv[1]),.active=1};
    if(pthread_create(&r->thread,NULL,download,r)){
        JS_FreeValue(ctx,r->callback);free(url);*r=(web_js_request_t){0};
        return JS_ThrowInternalError(ctx,"network worker failed");
    }
    s->requests++;
    return JS_UNDEFINED;
}
void web_api_network_poll(web_script_t *s) {
    JSContext *ctx=s->ctx;
    for(unsigned i=0;i<WEB_JS_REQUESTS;i++){
        web_js_request_t *r=&s->network[i];
        if(!r->active || !__atomic_load_n(&r->done,__ATOMIC_ACQUIRE))continue;
        pthread_join(r->thread,NULL);
        JSValue cb=r->callback;
        JSValue args[4]={JS_NewBool(ctx,r->ok),JS_NewStringLen(ctx,r->ok?r->response.body:"",r->ok?r->response.size:0),
            JS_NewInt32(ctx,(int)r->response.status),JS_NewString(ctx,r->response.url?r->response.url:"")};
        free(r->url);web_response_free(&r->response);*r=(web_js_request_t){0};
        int valid=1;for(unsigned j=0;j<4;j++)if(JS_IsException(args[j]))valid=0;
        JSValue v=valid?JS_Call(ctx,cb,JS_UNDEFINED,4,args):JS_EXCEPTION;
        if(JS_IsException(v)){JSValue e=JS_GetException(ctx);JS_FreeValue(ctx,e);}
        JS_FreeValue(ctx,v);JS_FreeValue(ctx,cb);
        for(unsigned j=0;j<4;j++)JS_FreeValue(ctx,args[j]);
    }
}
void web_api_destroy(web_script_t *s) {
    for(unsigned i=0;i<WEB_JS_REQUESTS;i++)if(s->network[i].active)
        __atomic_store_n(&s->network[i].cancel,1,__ATOMIC_RELEASE);
    for(unsigned i=0;i<WEB_JS_REQUESTS;i++){
        web_js_request_t *r=&s->network[i];if(!r->active)continue;
        pthread_join(r->thread,NULL);JS_FreeValue(s->ctx,r->callback);free(r->url);web_response_free(&r->response);
    }
    JS_FreeValue(s->ctx,s->pump);JS_FreeValue(s->ctx,s->dispatch);
}
static const char bootstrap[] =
"(function(now,request,base,report){\n"
"\"use strict\";\n"
"const describe=v=>{try{return String(v);}catch(_){return \"[unprintable]\";}};\nconst log=(kind,args)=>report(kind,args.map(describe).join(\" \").slice(0,512));\nconst reportError=e=>log(3,[e]);\nglobalThis.console=Object.freeze({log:(...a)=>log(0,a),info:(...a)=>log(0,a),debug:(...a)=>log(0,a),warn:(...a)=>log(1,a),error:(...a)=>log(2,a)});\n"
"const listeners=new WeakMap(), timers=new Map(); let next=1, ready=\"loading\";\n"
"class Event {\n"
" constructor(type,options={}){ this.type=String(type); this.bubbles=!!options.bubbles; this.cancelable=!!options.cancelable; this.defaultPrevented=false; this.target=null; this.currentTarget=null; this._stop=false; }\n"
" preventDefault(){if(this.cancelable)this.defaultPrevented=true;}\n"
" stopPropagation(){this._stop=true;}\n"
"}\n"
"function add(type,fn,opt){if(typeof fn!==\"function\")return; type=String(type); let m=listeners.get(this); if(!m){m=new Map();listeners.set(this,m);} let a=m.get(type);if(!a){if(m.size>=32)return;a=[];m.set(type,a);} if(a.length<32&&!a.some(x=>x.fn===fn))a.push({fn,once:!!(opt&&opt.once)});}\n"
"function remove(type,fn){const a=listeners.get(this)?.get(String(type));if(a){const i=a.findIndex(x=>x.fn===fn);if(i>=0)a.splice(i,1);}}\n"
"function dispatch(e){if(!(e instanceof Event))throw TypeError(\"Event required\");e.target=this;let cur=this;for(let i=0;cur&&i<64;i++){e.currentTarget=cur;const a=listeners.get(cur)?.get(e.type);if(a)for(const x of a.slice()){if(!a.includes(x))continue;if(x.once)remove.call(cur,e.type,x.fn);try{x.fn.call(cur,e);}catch(e){reportError(e);}}\n"
" const handler=cur[\"on\"+e.type];if(typeof handler===\"function\")try{if(handler.call(cur,e)===false)e.preventDefault();}catch(e){reportError(e);}\n"
" if(e._stop||!e.bubbles)break;cur=cur===document?globalThis:cur.parentNode;}\n"
" e.currentTarget=null;return !e.defaultPrevented;}\n"
"const proto=Object.getPrototypeOf(document);\n"
"Object.assign(proto,{addEventListener:add,removeEventListener:remove,dispatchEvent:dispatch});\n"
"Object.defineProperty(proto,\"readyState\",{get(){return ready;}});\n"
"Object.defineProperties(proto,{\n"
" id:{get(){return this.getAttribute(\"id\")||\"\";},set(v){this.setAttribute(\"id\",String(v));}},\n"
" className:{get(){return this.getAttribute(\"class\")||\"\";},set(v){this.setAttribute(\"class\",String(v));}},\n"
" childElementCount:{get(){return this.children.length;}},\n"
" classList:{get(){const el=this;const tokens=()=>el.className.trim().split(/\\s+/).filter(Boolean);\n"
" const check=x=>{x=String(x);if(!x||/\\s/.test(x))throw TypeError(\"invalid token\");return x;};\n"
" const set=a=>el.className=a.join(\" \");\n"
" return {contains(x){return tokens().includes(check(x));},add(...xs){const a=tokens();for(const x of xs.map(check))if(!a.includes(x))a.push(x);set(a);},\n"
" remove(...xs){const b=xs.map(check);set(tokens().filter(x=>!b.includes(x)));},\n"
" toggle(x,force){x=check(x);const a=tokens(),has=a.includes(x),on=force===undefined?!has:!!force;if(on&&!has)a.push(x);if(!on&&has)a.splice(a.indexOf(x),1);set(a);return on;}};}}\n"
"});\n"
"Object.assign(proto,{remove(){if(this.parentElement)this.parentElement.removeChild(this);},\n"
" matches(sel){const p=this.parentNode;return !!p&&p.querySelectorAll(sel).includes(this);},\n"
" closest(sel){let n=this;for(let i=0;n&&i<64;i++,n=n.parentElement)if(n.matches(sel))return n;return null;},\n"
" getElementsByTagName(tag){tag=String(tag);if(!/^(\\*|[a-zA-Z][a-zA-Z0-9-]*)$/.test(tag))return [];return this.querySelectorAll(tag);},\n"
" getElementsByClassName(names){const a=String(names).trim().split(/\\s+/);if(!a.every(x=>/^[a-zA-Z_][a-zA-Z0-9_-]*$/.test(x)))return [];return this.querySelectorAll(\".\"+a.join(\".\"));}});\n"

"const cssSupports=globalThis.__webCSSSupports, cssMedia=globalThis.__webCSSMedia, viewport=globalThis.__webViewport, computed=globalThis.__webComputedStyle;\n"
"delete globalThis.__webCSSSupports;delete globalThis.__webCSSMedia;delete globalThis.__webViewport;delete globalThis.__webComputedStyle;\n"
"const cssNames=new Set(\"color background background-color background-image display text-align font-size width max-width height margin margin-top margin-right margin-bottom margin-left padding padding-top padding-right padding-bottom padding-left border border-radius box-sizing opacity flex flex-basis flex-grow flex-shrink flex-direction justify-content align-items position top right bottom left gap grid-template-columns box-shadow\".split(\" \"));\n"
"const kebab=k=>String(k).replace(/[A-Z]/g,x=>\"-\"+x.toLowerCase());\n"
"function declarations(raw){const m=new Map();let start=0,quote=\"\",depth=0;function add(end){const s=raw.slice(start,end),i=s.indexOf(\":\");if(i<=0)return;const name=s.slice(0,i).trim().toLowerCase();let value=s.slice(i+1).trim(),priority=\"\";if(/\\s*!\\s*important\\s*$/i.test(value)){value=value.replace(/\\s*!\\s*important\\s*$/i,\"\").trim();priority=\"important\";}if(name&&value){const old=m.get(name);if(!old||old.priority!==\"important\"||priority)m.set(name,{value,priority});}}for(let i=0;i<raw.length;i++){const c=raw[i];if(quote){if(c===\"\\\\\")i++;else if(c===quote)quote=\"\";}else if(c===\"'\"||c==='\"')quote=c;else if(c===\"(\")depth++;else if(c===\")\"&&depth)depth--;else if(c===\";\"&&!depth){add(i);start=i+1;}}add(raw.length);return m;}\n"
"function cssText(m){return Array.from(m,([k,v])=>k+\": \"+v.value+(v.priority?\" !important\":\"\")+\";\").join(\" \");}\n"
"function inlineStyle(el){const read=()=>declarations(el.getAttribute(\"style\")||\"\");const write=m=>el.setAttribute(\"style\",cssText(m));const obj={get cssText(){return el.getAttribute(\"style\")||\"\";},set cssText(v){v=String(v);if(v.length>2048)throw RangeError(\"inline style budget\");el.setAttribute(\"style\",v);},get length(){return read().size;},item(i){return Array.from(read().keys())[Number(i)]||\"\";},getPropertyValue(k){return read().get(String(k).toLowerCase())?.value||\"\";},getPropertyPriority(k){return read().get(String(k).toLowerCase())?.priority||\"\";},setProperty(k,v,p=\"\"){k=String(k).toLowerCase();v=String(v);p=String(p).toLowerCase();if(!v){this.removeProperty(k);return;}if(p&&p!==\"important\")return;if(!cssNames.has(k)||!cssSupports(k,v))return;const m=read();m.set(k,{value:v,priority:p});if(cssText(m).length>2048)throw RangeError(\"inline style budget\");write(m);},removeProperty(k){k=String(k).toLowerCase();const m=read(),v=m.get(k)?.value||\"\";if(m.delete(k))write(m);return v;}};\n"
"return new Proxy(obj,{has(t,k){return Reflect.has(t,k)||(typeof k===\"string\"&&cssNames.has(kebab(k)));},get(t,k,r){if(Reflect.has(t,k)||typeof k!==\"string\")return Reflect.get(t,k,r);if(/^\\d+$/.test(k))return t.item(Number(k))||undefined;const n=kebab(k);return cssNames.has(n)?t.getPropertyValue(n):undefined;},set(t,k,v,r){if(Reflect.has(t,k)||typeof k!==\"string\")return Reflect.set(t,k,v,r);t.setProperty(kebab(k),v);return true;}});}\n"
"const inlineStyles=new WeakMap();\n"
"Object.defineProperty(proto,\"style\",{get(){if(this.nodeType!==1)return undefined;let s=inlineStyles.get(this);if(!s){s=inlineStyle(this);inlineStyles.set(this,s);}return s;}});\n"
"globalThis.CSS=Object.freeze({supports(name,value){if(arguments.length===1){const m=/^\\s*\\(\\s*([-\\w]+)\\s*:\\s*(.*?)\\s*\\)\\s*$/.exec(String(name));return !!m&&cssSupports(m[1].toLowerCase(),m[2]);}return cssSupports(String(name).toLowerCase(),String(value));},escape(v){const s=String(v);let out=\"\";for(let i=0;i<s.length;i++){const n=s.charCodeAt(i),c=s[i];if(!n)out+=\"\\uFFFD\";else if(n<32||n===127||(i===0&&n>=48&&n<=57)||(i===1&&s[0]===\"-\"&&n>=48&&n<=57))out+=\"\\\\\"+n.toString(16)+\" \";else if(i===0&&s.length===1&&c===\"-\")out+=\"\\\\-\";else if(n>=128||c===\"-\"||c===\"_\"||/[a-zA-Z0-9]/.test(c))out+=c;else out+=\"\\\\\"+c;}return out;}});\n"
"globalThis.getComputedStyle=(el,pseudo=null)=>{if(pseudo)throw TypeError(\"pseudo-element styles not supported\");const values=computed(el);const obj={getPropertyValue(k){return values[String(k).toLowerCase()]||\"\";},getPropertyPriority(){return \"\";},get length(){return Object.keys(values).length;},item(i){return Object.keys(values)[Number(i)]||\"\";}};return new Proxy(obj,{get(t,k,r){return Reflect.has(t,k)||typeof k!==\"string\"?Reflect.get(t,k,r):t.getPropertyValue(kebab(k));},has(t,k){return Reflect.has(t,k)||(typeof k===\"string\"&&kebab(k) in values);},set(){return false;}});};\n"
"Object.defineProperty(globalThis,\"innerWidth\",{get:viewport});\n"
"const mediaQueries=new Set();\nglobalThis.matchMedia=query=>{const media=String(query);const m={media,get matches(){return cssMedia(media);},_last:cssMedia(media),onchange:null,addEventListener(type,fn,opt){add.call(this,type,fn,opt);if(mediaQueries.size<128)mediaQueries.add(this);},removeEventListener:remove,dispatchEvent:dispatch,addListener(fn){this.addEventListener(\"change\",fn);},removeListener(fn){this.removeEventListener(\"change\",fn);}};if(mediaQueries.size<128)mediaQueries.add(m);return m;};\nfunction mediaPump(){for(const m of mediaQueries){const current=m.matches;if(current===m._last)continue;m._last=current;const e=new Event(\"change\");e.matches=current;e.media=m.media;dispatch.call(m,e);}}\n"

"class CustomEvent extends Event {constructor(type,options={}){super(type,options);this.detail=options.detail===undefined?null:options.detail;}}\n"
"globalThis.CustomEvent=CustomEvent;\n"
"const datasets=new WeakMap();\n"
"function makeDataset(el){const attr=k=>\"data-\"+String(k).replace(/[A-Z]/g,c=>\"-\"+c.toLowerCase());const key=k=>k.slice(5).replace(/-([a-z])/g,(_,c)=>c.toUpperCase());return new Proxy(Object.create(null),{get(t,k){if(typeof k!==\"string\")return undefined;const v=el.getAttribute(attr(k));return v===null?undefined:v;},set(t,k,v){if(typeof k!==\"string\"||/-[a-z]/.test(k))throw TypeError(\"invalid dataset key\");el.setAttribute(attr(k),String(v));return true;},deleteProperty(t,k){if(typeof k===\"string\")el.removeAttribute(attr(k));return true;},has(t,k){return typeof k===\"string\"&&el.hasAttribute(attr(k));},ownKeys(){return el.getAttributeNames().filter(n=>n.startsWith(\"data-\")).map(key);},getOwnPropertyDescriptor(t,k){if(typeof k===\"string\"&&el.hasAttribute(attr(k)))return {enumerable:true,configurable:true,writable:true,value:el.getAttribute(attr(k))};}});}\n"
"Object.defineProperties(proto,{dataset:{get(){if(this.nodeType!==1)return undefined;let d=datasets.get(this);if(!d){d=makeDataset(this);datasets.set(this,d);}return d;}},hidden:{get(){return this.nodeType===1&&this.hasAttribute(\"hidden\");},set(v){if(v)this.setAttribute(\"hidden\",\"\");else this.removeAttribute(\"hidden\");}}});\n"
"Object.assign(proto,{append(...nodes){for(const n of nodes)this.appendChild(typeof n===\"object\"&&n!==null&&\"nodeType\" in n?n:document.createTextNode(String(n)));},prepend(...nodes){const first=this.firstChild;for(const n of nodes)this.insertBefore(typeof n===\"object\"&&n!==null&&\"nodeType\" in n?n:document.createTextNode(String(n)),first);}});\n"
"Object.assign(globalThis,{Event,addEventListener:add,removeEventListener:remove,dispatchEvent:dispatch});\n"
"function schedule(fn,delay,repeat,args,raf){if(typeof fn!==\"function\")throw TypeError(\"callback required\");if(timers.size>=128)throw RangeError(\"timer budget\");let ms=Number(delay)||0;ms=Math.max(16,Math.min(2147483647,ms));const id=next++;timers.set(id,{fn,args,ms,repeat,raf,due:now()+ms});return id;}\n"
"globalThis.setTimeout=(fn,ms,...args)=>schedule(fn,ms,false,args,false);\n"
"globalThis.setInterval=(fn,ms,...args)=>schedule(fn,ms,true,args,false);\n"
"globalThis.clearTimeout=globalThis.clearInterval=id=>timers.delete(Number(id));\n"
"globalThis.requestAnimationFrame=fn=>schedule(fn,16,false,[],true);\n"
"globalThis.cancelAnimationFrame=globalThis.clearTimeout;\n"
"const epoch=now();globalThis.performance={now:()=>now()-epoch};\n"
"globalThis.navigator=Object.freeze({userAgent:\"MyOS-Browser/0.2\",language:\"en\",onLine:!!base});\n"
"globalThis.location=Object.freeze({href:base||\"\",toString(){return this.href;}});\n"
"class Response {constructor(body,status,url){this._body=body;this.status=status;this.url=url;this.ok=status>=200&&status<300;this.bodyUsed=false;} text(){if(this.bodyUsed)return Promise.reject(TypeError(\"body used\"));this.bodyUsed=true;return Promise.resolve(this._body);}json(){return this.text().then(JSON.parse);}}\n"
"globalThis.Response=Response;\n"
"globalThis.fetch=(url,options={})=>new Promise((resolve,reject)=>{if(String(options.method||\"GET\").toUpperCase()!==\"GET\"||options.body!=null||options.headers!=null||(options.credentials&&options.credentials!==\"omit\")){reject(TypeError(\"only credential-free GET supported\"));return;}request(String(url),(ok,body,status,finalUrl)=>ok?resolve(new Response(body,status,finalUrl)):reject(TypeError(\"network request failed\")));});\n"
"class XMLHttpRequest {constructor(){this.readyState=0;this.status=0;this.responseText=\"\";this.response=null;this._seq=0;}addEventListener(...args){add.apply(this,args);}removeEventListener(...args){remove.apply(this,args);}dispatchEvent(e){return dispatch.call(this,e);} _event(t){this.dispatchEvent(new Event(t));}\n"
" open(method,url,async=true){if(String(method).toUpperCase()!==\"GET\"||async===false)throw TypeError(\"only async GET\");this._seq++;this._url=String(url);this.readyState=1;this._event(\"readystatechange\");}\n"
" send(body=null){if(this.readyState!==1||body!==null)throw TypeError(\"invalid send\");const seq=++this._seq;this.readyState=2;this._event(\"readystatechange\");fetch(this._url).then(async r=>{const t=await r.text();if(seq!==this._seq)return;this.status=r.status;this.response=this.responseText=t;this.readyState=4;this._event(\"readystatechange\");this._event(\"load\");this._event(\"loadend\");},()=>{if(seq!==this._seq)return;this.readyState=4;this._event(\"readystatechange\");this._event(\"error\");this._event(\"loadend\");});}\n"
" abort(){this._seq++;this.readyState=0;this.status=0;this._event(\"abort\");this._event(\"loadend\");}}\n"
" globalThis.XMLHttpRequest=XMLHttpRequest;\n"
" return {pump(){mediaPump();const t=now();let n=0;for(const [id,v] of Array.from(timers)){if(n>=8)break;if(!timers.has(id)||v.due>t)continue;n++;if(v.repeat)v.due=t+v.ms;else timers.delete(id);try{v.fn.apply(globalThis,v.raf?[t-epoch]:v.args);}catch(e){reportError(e);}}},\n"
" dispatch(target,type){if(type===\"DOMContentLoaded\"){ready=\"interactive\";return dispatch.call(document,new Event(type,{bubbles:true}));}if(type===\"load\"){ready=\"complete\";return dispatch.call(globalThis,new Event(type));}return dispatch.call(target,new Event(type,{bubbles:true,cancelable:true}));}};\n"
"})\n";
int web_api_install(web_script_t *s) {
    JSContext *ctx=s->ctx;
    JSValue f=JS_Eval(ctx,bootstrap,sizeof(bootstrap)-1,"web-api.js",JS_EVAL_TYPE_GLOBAL);
    if(JS_IsException(f))return -1;
    JSValue args[4]={JS_NewCFunction(ctx,now,"now",0),JS_NewCFunction(ctx,request,"request",2),JS_NewString(ctx,s->base?s->base:""),JS_NewCFunction(ctx,report,"report",2)};
    int valid=1;
    for(unsigned i=0;i<4;i++) if(JS_IsException(args[i])) valid=0;
    JSValue result=valid?JS_Call(ctx,f,JS_UNDEFINED,4,args):JS_EXCEPTION;
    JS_FreeValue(ctx,f);for(unsigned i=0;i<4;i++)JS_FreeValue(ctx,args[i]);
    if(JS_IsException(result))return -1;
    s->pump=JS_GetPropertyStr(ctx,result,"pump");s->dispatch=JS_GetPropertyStr(ctx,result,"dispatch");JS_FreeValue(ctx,result);
    return JS_IsFunction(ctx,s->pump)&&JS_IsFunction(ctx,s->dispatch)?0:-1;
}
