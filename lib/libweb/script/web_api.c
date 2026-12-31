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
"const describe=v=>{try{return String(v);}catch(_){return \"[unprintable]\";}};\n"
"const log=(kind,args)=>report(kind,args.map(describe).join(\" \").slice(0,512));\n"
"const reportError=e=>log(3,[e]);\n"
"globalThis.console=Object.freeze({log:(...a)=>log(0,a),info:(...a)=>log(0,a),debug:(...a)=>log(0,a),warn:(...a)=>log(1,a),error:(...a)=>log(2,a)});\n"
"const listeners=new WeakMap(), timers=new Map(); let next=1, ready=\"loading\";\n"
"const eventState=new WeakMap(), signalState=new WeakMap();\n"
"class DOMException extends Error {\n"
" constructor(message=\"\",name=\"Error\"){super(String(message));this.name=String(name);}\n"
" get code(){return ({IndexSizeError:1,HierarchyRequestError:3,WrongDocumentError:4,InvalidCharacterError:5,NoModificationAllowedError:7,NotFoundError:8,NotSupportedError:9,InvalidStateError:11,SyntaxError:12,InvalidModificationError:13,NamespaceError:14,InvalidAccessError:15,SecurityError:18,NetworkError:19,AbortError:20,URLMismatchError:21,QuotaExceededError:22,TimeoutError:23,InvalidNodeTypeError:24,DataCloneError:25})[this.name]||0;}\n"
"}\n"
"function eventData(e){const d=eventState.get(e);if(!d)throw TypeError(\"Event required\");return d;}\n"
"class Event {\n"
" constructor(type,options={}){if(arguments.length<1)throw TypeError(\"event type required\");options=options||{};eventState.set(this,{type:String(type),bubbles:!!options.bubbles,cancelable:!!options.cancelable,composed:!!options.composed,defaultPrevented:false,target:null,current:null,phase:0,stop:false,immediate:false,passive:false,dispatching:false,path:[],time:now()-epoch,trusted:false});}\n"
" get type(){return eventData(this).type;}get bubbles(){return eventData(this).bubbles;}\n"
" get cancelable(){return eventData(this).cancelable;}get composed(){return eventData(this).composed;}\n"
" get target(){return eventData(this).target;}get srcElement(){return this.target;}\n"
" get currentTarget(){return eventData(this).current;}get eventPhase(){return eventData(this).phase;}\n"
" get defaultPrevented(){return eventData(this).defaultPrevented;}get timeStamp(){return eventData(this).time;}\n"
" get isTrusted(){return eventData(this).trusted;}\n"
" get cancelBubble(){return eventData(this).stop;}set cancelBubble(v){if(v)this.stopPropagation();}\n"
" get returnValue(){return !this.defaultPrevented;}set returnValue(v){if(!v)this.preventDefault();}\n"
" preventDefault(){const d=eventData(this);if(d.cancelable&&!d.passive)d.defaultPrevented=true;}\n"
" stopPropagation(){eventData(this).stop=true;}\n"
" stopImmediatePropagation(){const d=eventData(this);d.stop=d.immediate=true;}\n"
" composedPath(){return eventData(this).path.slice();}\n"
" initEvent(type,bubbles=false,cancelable=false){const d=eventData(this);if(d.dispatching)return;d.type=String(type);d.bubbles=!!bubbles;d.cancelable=!!cancelable;d.defaultPrevented=d.stop=d.immediate=d.trusted=false;d.target=null;}\n"
"}\n"
"for(const [k,v] of Object.entries({NONE:0,CAPTURING_PHASE:1,AT_TARGET:2,BUBBLING_PHASE:3})){\n"
" Object.defineProperty(Event,k,{value:v});Object.defineProperty(Event.prototype,k,{value:v});\n"
"}\n"
"function captureOption(opt){return typeof opt===\"boolean\"?opt:!!opt?.capture;}\n"
"function removeRecord(a,x){const i=a.indexOf(x);if(i>=0)a.splice(i,1);if(x.signal)signalState.get(x.signal)?.algorithms.delete(x.abort);}\n"
"function add(type,fn,opt){\n"
" if(fn==null||(typeof fn!==\"function\"&&typeof fn!==\"object\"))return;\n"
" type=String(type);const capture=captureOption(opt),once=!!opt?.once,passive=!!opt?.passive,signal=opt?.signal;\n"
" if(signal!=null&&!signalState.has(signal))throw TypeError(\"AbortSignal required\");\n"
" if(signal?.aborted)return;\n"
" let m=listeners.get(this);if(!m){m=new Map();listeners.set(this,m);}\n"
" let a=m.get(type);if(!a){if(m.size>=64)throw RangeError(\"event type budget\");a=[];m.set(type,a);}\n"
" if(a.some(x=>x.fn===fn&&x.capture===capture))return;\n"
" if(a.length>=64)throw RangeError(\"listener budget\");\n"
" const x={fn,capture,once,passive,signal};\n"
" if(signal){const q=signalState.get(signal);if(q.algorithms.size>=256)throw RangeError(\"abort listener budget\");x.abort=()=>removeRecord(a,x);q.algorithms.add(x.abort);}\n"
" a.push(x);\n"
"}\n"
"function remove(type,fn,opt){const a=listeners.get(this)?.get(String(type));if(!a)return;const x=a.find(x=>x.fn===fn&&x.capture===captureOption(opt));if(x)removeRecord(a,x);}\n"
"function invoke(cur,e,d,capture,phase){\n"
" d.current=cur;d.phase=phase;const a=listeners.get(cur)?.get(d.type);\n"
" if(a)for(const x of a.slice()){\n"
"  if(d.immediate)break;if(x.capture!==capture||!a.includes(x))continue;\n"
"  if(x.once)removeRecord(a,x);\n"
"  d.passive=x.passive;\n"
"  try{if(typeof x.fn===\"function\")x.fn.call(cur,e);else if(typeof x.fn.handleEvent===\"function\")x.fn.handleEvent(e);}catch(err){reportError(err);}\n"
"  finally{d.passive=false;}\n"
" }\n"
" if(!capture&&!d.immediate){const h=cur[\"on\"+d.type];if(typeof h===\"function\")try{if(h.call(cur,e)===false)e.preventDefault();}catch(err){reportError(err);}}\n"
"}\n"
"function dispatchInternal(target,e,trusted=false){\n"
" const d=eventData(e);if(d.dispatching||!d.type)throw new DOMException(\"Event is already being dispatched or uninitialized\",\"InvalidStateError\");\n"
" d.target=target;d.trusted=trusted;d.dispatching=true;d.stop=d.immediate=false;\n"
" const path=[target];\n"
" if(target!==globalThis&&typeof target.nodeType===\"number\"){\n"
"  for(let cur=target===document?globalThis:target.parentNode;cur&&path.length<64;cur=cur===document?globalThis:cur.parentNode){if(path.includes(cur))break;path.push(cur);if(cur===globalThis)break;}\n"
" }\n"
" d.path=path;\n"
" try{\n"
"  for(let i=path.length-1;i>0&&!d.stop;i--)invoke(path[i],e,d,true,1);\n"
"  if(!d.stop){invoke(target,e,d,true,2);if(!d.immediate)invoke(target,e,d,false,2);}\n"
"  if(d.bubbles)for(let i=1;i<path.length&&!d.stop;i++)invoke(path[i],e,d,false,3);\n"
"  return !d.defaultPrevented;\n"
" }finally{d.current=null;d.phase=0;d.path=[];d.passive=d.dispatching=d.stop=d.immediate=false;}\n"
"}\n"
"function dispatch(e){return dispatchInternal(this,e);}\n"
"class EventTarget {addEventListener(...a){add.apply(this,a);}removeEventListener(...a){remove.apply(this,a);}dispatchEvent(e){return dispatch.call(this,e);}}\n"
"const abortKey={};\n"
"class AbortSignal extends EventTarget {\n"
" constructor(key){super();if(key!==abortKey)throw TypeError(\"Illegal constructor\");signalState.set(this,{aborted:false,reason:undefined,algorithms:new Set()});}\n"
" get aborted(){return signalState.get(this).aborted;}get reason(){return signalState.get(this).reason;}\n"
" throwIfAborted(){if(this.aborted)throw this.reason;}\n"
" static abort(reason){const c=new AbortController();c.abort(reason);return c.signal;}\n"
"}\n"
"class AbortController {\n"
" constructor(){Object.defineProperty(this,\"signal\",{value:new AbortSignal(abortKey),enumerable:true});}\n"
" abort(reason=new DOMException(\"The operation was aborted\",\"AbortError\")){const d=signalState.get(this.signal);if(d.aborted)return;d.aborted=true;d.reason=reason;for(const fn of [...d.algorithms])fn();d.algorithms.clear();dispatchInternal(this.signal,new Event(\"abort\"),true);}\n"
"}\n"
"const proto=Object.getPrototypeOf(document);\n"
"Object.setPrototypeOf(proto,EventTarget.prototype);\n"
"for(const name of [\"src\",\"type\",\"nonce\",\"integrity\"]){Object.defineProperty(proto,name,{get(){return this.nodeType===1?this.getAttribute(name)||\"\":undefined;},set(v){this.setAttribute(name,String(v));}});}\n"
"for(const name of [\"async\",\"defer\"]){Object.defineProperty(proto,name,{get(){return this.nodeType===1&&this.hasAttribute(name);},set(v){if(v)this.setAttribute(name,\"\");else this.removeAttribute(name);}});}\n"
"Object.defineProperty(proto,\"text\",{get(){return this.localName===\"script\"?this.textContent:undefined;},set(v){if(this.localName===\"script\")this.textContent=String(v);}});\n"
"Object.assign(globalThis,{DOMException,Event,EventTarget,AbortController,AbortSignal});\n"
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
"Object.assign(proto,{remove(){if(this.parentNode&&this.parentNode.nodeType!==9)this.parentNode.removeChild(this);},\n"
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
"const mediaQueries=new Set();\n"
"globalThis.matchMedia=query=>{const media=String(query);const m=new EventTarget();Object.defineProperties(m,{media:{value:media},matches:{get(){return cssMedia(media);}}});m._last=m.matches;m.onchange=null;m.addListener=fn=>m.addEventListener(\"change\",fn);m.removeListener=fn=>m.removeEventListener(\"change\",fn);if(mediaQueries.size<128)mediaQueries.add(m);return m;};\n"
"function mediaPump(){for(const m of mediaQueries){const current=m.matches;if(current===m._last)continue;m._last=current;const e=new Event(\"change\");e.matches=current;e.media=m.media;dispatchInternal(m,e,true);}}\n"
"class CustomEvent extends Event {constructor(type,options={}){super(type,options);this.detail=options?.detail===undefined?null:options.detail;}initCustomEvent(type,bubbles,cancelable,detail){if(eventData(this).dispatching)return;this.initEvent(type,bubbles,cancelable);this.detail=detail;}}\n"
"globalThis.CustomEvent=CustomEvent;\n"
"const datasets=new WeakMap();\n"
"function makeDataset(el){const attr=k=>\"data-\"+String(k).replace(/[A-Z]/g,c=>\"-\"+c.toLowerCase());const key=k=>k.slice(5).replace(/-([a-z])/g,(_,c)=>c.toUpperCase());return new Proxy(Object.create(null),{get(t,k){if(typeof k!==\"string\")return undefined;const v=el.getAttribute(attr(k));return v===null?undefined:v;},set(t,k,v){if(typeof k!==\"string\"||/-[a-z]/.test(k))throw TypeError(\"invalid dataset key\");el.setAttribute(attr(k),String(v));return true;},deleteProperty(t,k){if(typeof k===\"string\")el.removeAttribute(attr(k));return true;},has(t,k){return typeof k===\"string\"&&el.hasAttribute(attr(k));},ownKeys(){return el.getAttributeNames().filter(n=>n.startsWith(\"data-\")).map(key);},getOwnPropertyDescriptor(t,k){if(typeof k===\"string\"&&el.hasAttribute(attr(k)))return {enumerable:true,configurable:true,writable:true,value:el.getAttribute(attr(k))};}});}\n"
"Object.defineProperties(proto,{dataset:{get(){if(this.nodeType!==1)return undefined;let d=datasets.get(this);if(!d){d=makeDataset(this);datasets.set(this,d);}return d;}},hidden:{get(){return this.nodeType===1&&this.hasAttribute(\"hidden\");},set(v){if(v)this.setAttribute(\"hidden\",\"\");else this.removeAttribute(\"hidden\");}}});\n"
"Object.assign(proto,{append(...nodes){for(const n of nodes)this.appendChild(typeof n===\"object\"&&n!==null&&\"nodeType\" in n?n:document.createTextNode(String(n)));},prepend(...nodes){const first=this.firstChild;for(const n of nodes)this.insertBefore(typeof n===\"object\"&&n!==null&&\"nodeType\" in n?n:document.createTextNode(String(n)),first);}});\n"
"Object.assign(globalThis,{addEventListener:add.bind(globalThis),removeEventListener:remove.bind(globalThis),dispatchEvent:dispatch.bind(globalThis)});\n"
"Object.defineProperty(document,\"defaultView\",{get(){return globalThis;}});\n"
"document.createEvent=type=>{type=String(type).toLowerCase();if(type===\"event\"||type===\"events\"||type===\"htmlevents\")return new Event(\"\");if(type===\"customevent\")return new CustomEvent(\"\");throw new DOMException(\"Unsupported event interface\",\"NotSupportedError\");};\n"
"globalThis.queueMicrotask=fn=>{if(typeof fn!==\"function\")throw TypeError(\"callback required\");Promise.resolve().then(fn).catch(reportError);};\n"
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
"class XMLHttpRequest extends EventTarget {constructor(){super();this.readyState=0;this.status=0;this.responseText=\"\";this.response=null;this._seq=0;}addEventListener(...args){add.apply(this,args);}removeEventListener(...args){remove.apply(this,args);}dispatchEvent(e){return dispatch.call(this,e);} _event(t){this.dispatchEvent(new Event(t));}\n"
" open(method,url,async=true){if(String(method).toUpperCase()!==\"GET\"||async===false)throw TypeError(\"only async GET\");this._seq++;this._url=String(url);this.readyState=1;this._event(\"readystatechange\");}\n"
" send(body=null){if(this.readyState!==1||body!==null)throw TypeError(\"invalid send\");const seq=++this._seq;this.readyState=2;this._event(\"readystatechange\");fetch(this._url).then(async r=>{const t=await r.text();if(seq!==this._seq)return;this.status=r.status;this.response=this.responseText=t;this.readyState=4;this._event(\"readystatechange\");this._event(\"load\");this._event(\"loadend\");},()=>{if(seq!==this._seq)return;this.readyState=4;this._event(\"readystatechange\");this._event(\"error\");this._event(\"loadend\");});}\n"
" abort(){this._seq++;this.readyState=0;this.status=0;this._event(\"abort\");this._event(\"loadend\");}}\n"
" globalThis.XMLHttpRequest=XMLHttpRequest;\n"
" return {pump(){mediaPump();const t=now();let n=0;for(const [id,v] of Array.from(timers)){if(n>=8)break;if(!timers.has(id)||v.due>t)continue;n++;if(v.repeat)v.due=t+v.ms;else timers.delete(id);try{v.fn.apply(globalThis,v.raf?[t-epoch]:v.args);}catch(e){reportError(e);}}},\n"
" dispatch(target,type){if(type===\"DOMContentLoaded\"){ready=\"interactive\";dispatchInternal(document,new Event(\"readystatechange\"),true);return dispatchInternal(document,new Event(type,{bubbles:true}),true);}if(type===\"load\"&&target===document){ready=\"complete\";dispatchInternal(document,new Event(\"readystatechange\"),true);return dispatchInternal(globalThis,new Event(type),true);}if(type===\"load\"||type===\"error\")return dispatchInternal(target,new Event(type),true);return dispatchInternal(target,new Event(type,{bubbles:true,cancelable:true}),true);}};\n"
"})\n"
;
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
