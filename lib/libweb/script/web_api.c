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
        JSValue args[5]={JS_NewBool(ctx,r->ok),JS_NewArrayBufferCopy(ctx,(const uint8_t *)(r->ok&&r->response.body?r->response.body:""),r->ok?r->response.size:0),
            JS_NewInt32(ctx,(int)r->response.status),JS_NewString(ctx,r->response.url?r->response.url:""),JS_NewString(ctx,r->response.mime?r->response.mime:"")};
        free(r->url);web_response_free(&r->response);*r=(web_js_request_t){0};
        int valid=1;for(unsigned j=0;j<5;j++)if(JS_IsException(args[j]))valid=0;
        JSValue v=valid?JS_Call(ctx,cb,JS_UNDEFINED,5,args):JS_EXCEPTION;
        if(JS_IsException(v)){JSValue e=JS_GetException(ctx);JS_FreeValue(ctx,e);}
        JS_FreeValue(ctx,v);JS_FreeValue(ctx,cb);
        for(unsigned j=0;j<5;j++)JS_FreeValue(ctx,args[j]);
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
/* Reuse the network stack's bounded HTTP(S) URL parser. No fetch is made. */
static JSValue parse_url(JSContext *ctx,JSValueConst self,int argc,JSValueConst *argv){
    (void)self;if(argc<1)return JS_NULL;
    size_t n=0,bn=0;const char *raw=JS_ToCStringLen(ctx,&n,argv[0]);if(!raw)return JS_EXCEPTION;
    const char *base=NULL;
    if(argc>1&&!JS_IsUndefined(argv[1])){base=JS_ToCStringLen(ctx,&bn,argv[1]);if(!base){JS_FreeCString(ctx,raw);return JS_EXCEPTION;}}
    char *url=n<=WEB_URL_MAX&&bn<=WEB_URL_MAX&&!memchr(raw,0,n)&&(!base||!memchr(base,0,bn))?web_url(base,raw):NULL;
    JS_FreeCString(ctx,raw);if(base)JS_FreeCString(ctx,base);
    if(!url)return JS_NULL;
    CURLU *u=curl_url();JSValue result=JS_NULL;
    if(u&&!curl_url_set(u,CURLUPART_URL,url,CURLU_DISALLOW_USER)){
        result=JS_NewObject(ctx);
        if(!JS_IsException(result)){
            const CURLUPart parts[]={CURLUPART_SCHEME,CURLUPART_HOST,CURLUPART_PORT,CURLUPART_PATH,CURLUPART_QUERY,CURLUPART_FRAGMENT};
            const char *names[]={"scheme","hostname","port","pathname","query","fragment"};
            if(JS_SetPropertyStr(ctx,result,"href",JS_NewString(ctx,url))<0)goto fail;
            for(unsigned i=0;i<6;i++){
                char *v=NULL;curl_url_get(u,parts[i],&v,i==2?CURLU_NO_DEFAULT_PORT:0);
                int ok=JS_SetPropertyStr(ctx,result,names[i],JS_NewString(ctx,v?v:""));curl_free(v);
                if(ok<0)goto fail;
            }
        }
    }
    goto done;
fail: JS_FreeValue(ctx,result);result=JS_EXCEPTION;
done: if(u)curl_url_cleanup(u);free(url);return result;
}
static const char bootstrap[] =
"(function(now,request,base,report,parseURL){\n"
"\"use strict\";\n"
"const describe=v=>{try{return String(v);}catch(_){return \"[unprintable]\";}};\n"
"const log=(kind,args)=>report(kind,args.map(describe).join(\" \").slice(0,512));\n"
"const reportError=e=>{let trace;try{trace=e?.stack;}catch(_){}log(3,[e]);if(typeof trace===\"string\")log(1,[trace]);};\n"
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
" classList:{get(){return this.nodeType===1?classTokens(this):undefined;}}\n"
"});\n"
"Object.assign(proto,{remove(){if(this.parentNode&&this.parentNode.nodeType!==9)this.parentNode.removeChild(this);},\n"
" closest(sel){let n=this;for(let i=0;n&&i<64;i++,n=n.parentElement)if(n.matches(sel))return n;return null;},\n"
" getElementsByTagName(tag){tag=String(tag);if(!/^(\\*|[a-zA-Z][a-zA-Z0-9-]*)$/.test(tag))return [];return this.querySelectorAll(tag);},\n"
" getElementsByClassName(names){const a=String(names).trim().split(/\\s+/);if(!a.every(x=>/^[a-zA-Z_][a-zA-Z0-9_-]*$/.test(x)))return [];return this.querySelectorAll(\".\"+a.join(\".\"));}});\n"
"const cssSupports=globalThis.__webCSSSupports, cssMedia=globalThis.__webCSSMedia, viewport=globalThis.__webViewport, computed=globalThis.__webComputedStyle;\n"
"delete globalThis.__webCSSSupports;delete globalThis.__webCSSMedia;delete globalThis.__webViewport;delete globalThis.__webComputedStyle;\n"
"const cssNames=new Set(\"color background background-color background-image background-size background-position background-repeat display text-align font-size font-family font-weight font-style width max-width min-width height min-height max-height inline-size block-size min-inline-size max-inline-size min-block-size max-block-size margin-inline margin-block margin-inline-start margin-inline-end margin-block-start margin-block-end padding-inline padding-block padding-inline-start padding-inline-end padding-block-start padding-block-end inset-inline inset-block inset-inline-start inset-inline-end inset-block-start inset-block-end row-gap column-gap aspect-ratio object-fit object-position overflow overflow-x overflow-y text-overflow transform transform-origin translate animation animation-name animation-duration animation-delay animation-iteration-count animation-fill-mode animation-timing-function transition text-indent text-decoration-color text-decoration-thickness order align-self line-height visibility pointer-events text-transform list-style list-style-type white-space text-decoration text-decoration-line margin margin-top margin-right margin-bottom margin-left padding padding-top padding-right padding-bottom padding-left border border-top border-right border-bottom border-left border-top-color border-right-color border-bottom-color border-left-color border-radius border-top-left-radius border-top-right-radius border-bottom-right-radius border-bottom-left-radius box-sizing opacity flex flex-basis flex-grow flex-shrink flex-wrap flex-direction justify-content align-items position z-index top right bottom left gap grid-template-columns grid-template-rows grid-column grid-row box-shadow\".split(\" \"));\n"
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
"const emptyPlugins=()=>Object.freeze(Object.assign([],{item:()=>null,namedItem:()=>null}));\n"
"globalThis.navigator=Object.freeze({userAgent:\"MyOS-Browser/0.2\",language:\"en\",languages:Object.freeze([\"en\"]),onLine:!!base,plugins:emptyPlugins(),mimeTypes:emptyPlugins(),cookieEnabled:!!base});\n"
"/* application/x-www-form-urlencoded, including malformed UTF-8 replacement. */\n"
"function scalarString(value){\n"
" const s=String(value);let out=\"\";\n"
" for(let i=0;i<s.length;i++){const c=s.charCodeAt(i);if(c>=0xd800&&c<=0xdbff){const d=s.charCodeAt(i+1);if(d>=0xdc00&&d<=0xdfff){out+=s[i]+s[++i];}else out+=\"\\ufffd\";}else out+=c>=0xdc00&&c<=0xdfff?\"\\ufffd\":s[i];}\n"
" return out;\n"
"}\n"
"function formEncode(v){return encodeURIComponent(scalarString(v)).replace(/[!'()~]/g,c=>\"%\"+c.charCodeAt(0).toString(16).toUpperCase()).replace(/%20/g,\"+\");}\n"
"function utf8Decode(bytes){\n"
" let out=\"\";for(let i=0;i<bytes.length;){let a=bytes[i++],n=0,cp=0,min=0x80,max=0xbf;\n"
" if(a<128){out+=String.fromCharCode(a);continue;}\n"
" if(a>=0xc2&&a<=0xdf){n=1;cp=a&31;}else if(a>=0xe0&&a<=0xef){n=2;cp=a&15;if(a===0xe0)min=0xa0;if(a===0xed)max=0x9f;}else if(a>=0xf0&&a<=0xf4){n=3;cp=a&7;if(a===0xf0)min=0x90;if(a===0xf4)max=0x8f;}else{out+=\"\\ufffd\";continue;}\n"
" let ok=true;for(let j=0;j<n;j++){const b=bytes[i];if(b<(j?0x80:min)||b>(j?0xbf:max)||b===undefined){ok=false;break;}i++;cp=(cp<<6)|(b&63);}out+=ok?String.fromCodePoint(cp):\"\\ufffd\";\n"
" }return out;\n"
"}\n"
"function formDecode(v){\n"
" const s=scalarString(v).replace(/\\+/g,\" \");let bytes=[];\n"
" for(let i=0;i<s.length;){if(s[i]===\"%\"&&/^[\\da-f]{2}$/i.test(s.slice(i+1,i+3))){bytes.push(parseInt(s.slice(i+1,i+3),16));i+=3;}else{let cp=s.codePointAt(i);i+=cp>0xffff?2:1;const enc=encodeURIComponent(String.fromCodePoint(cp));for(let j=0;j<enc.length;j++)if(enc[j]===\"%\"){bytes.push(parseInt(enc.slice(j+1,j+3),16));j+=2;}else bytes.push(enc.charCodeAt(j));}}return utf8Decode(bytes);\n"
"}\n"
"const paramsState=new WeakMap();\n"
"function ps(o){const v=paramsState.get(o);if(!v)throw TypeError(\"URLSearchParams receiver\");return v;}\n"
"function addPair(p,k,v){if(p.length>=4096)throw RangeError(\"URL parameter budget\");p.push([scalarString(k),scalarString(v)]);}\n"
"function parsePairs(init){\n"
" const p=[];if(typeof init===\"string\"){if(init.startsWith(\"?\"))init=init.slice(1);for(const entry of init.split(\"&\")){if(!entry)continue;const i=entry.indexOf(\"=\");addPair(p,formDecode(i<0?entry:entry.slice(0,i)),formDecode(i<0?\"\":entry.slice(i+1)));}}\n"
" else if(init!=null&&typeof init===\"object\"){if(init[Symbol.iterator]){for(const item of init){const a=Array.from(item);if(a.length!==2)throw TypeError(\"pair must have two items\");addPair(p,a[0],a[1]);}}else for(const k of Object.keys(init))addPair(p,k,init[k]);}\n"
" else if(init!=null)return parsePairs(String(init));return p;\n"
"}\n"
"function changed(o){const s=ps(o);if(s.update)s.update(o.toString());}\n"
"class URLSearchParams {\n"
" constructor(init=\"\"){paramsState.set(this,{pairs:parsePairs(init),update:null});}\n"
" get size(){return ps(this).pairs.length;}\n"
" append(k,v){if(arguments.length<2)throw TypeError(\"two arguments required\");addPair(ps(this).pairs,k,v);changed(this);}\n"
" delete(k,v){if(!arguments.length)throw TypeError(\"name required\");k=scalarString(k);const withValue=arguments.length>1&&v!==undefined;if(withValue)v=scalarString(v);const s=ps(this);s.pairs=s.pairs.filter(a=>a[0]!==k||(withValue&&a[1]!==v));changed(this);}\n"
" get(k){if(!arguments.length)throw TypeError(\"name required\");k=scalarString(k);return ps(this).pairs.find(a=>a[0]===k)?.[1]??null;}\n"
" getAll(k){if(!arguments.length)throw TypeError(\"name required\");k=scalarString(k);return ps(this).pairs.filter(a=>a[0]===k).map(a=>a[1]);}\n"
" has(k,v){if(!arguments.length)throw TypeError(\"name required\");k=scalarString(k);return ps(this).pairs.some(a=>a[0]===k&&(arguments.length<2||v===undefined||a[1]===scalarString(v)));}\n"
" set(k,v){if(arguments.length<2)throw TypeError(\"two arguments required\");k=scalarString(k);v=scalarString(v);const s=ps(this),i=s.pairs.findIndex(a=>a[0]===k);if(i<0)addPair(s.pairs,k,v);else{s.pairs[i]=[k,v];s.pairs=s.pairs.filter((a,j)=>a[0]!==k||j===i);}changed(this);}\n"
" sort(){ps(this).pairs.sort((a,b)=>a[0]<b[0]?-1:a[0]>b[0]?1:0);changed(this);}\n"
" *entries(){for(let i=0;i<ps(this).pairs.length;i++)yield ps(this).pairs[i].slice();}\n"
" *keys(){for(const [k] of this.entries())yield k;}\n"
" *values(){for(const [,v] of this.entries())yield v;}\n"
" forEach(fn,thisArg){if(typeof fn!==\"function\")throw TypeError(\"callback required\");for(const [k,v] of this.entries())fn.call(thisArg,v,k,this);}\n"
" toString(){return ps(this).pairs.map(([k,v])=>formEncode(k)+\"=\"+formEncode(v)).join(\"&\");}\n"
" [Symbol.iterator](){return this.entries();}\n"
"}\n"
"const urlState=new WeakMap();\n"
"function us(o){const s=urlState.get(o);if(!s)throw TypeError(\"URL receiver\");return s;}\n"
"function validated(input,base){const p=parseURL(scalarString(input),base===undefined?undefined:scalarString(base));if(!p)throw TypeError(\"Invalid or unsupported URL\");return p;}\n"
"function syncURL(o,p){const s=us(o);s.parts=p;ps(s.params).pairs=parsePairs(p.query);}\n"
"function address(p){return p.scheme+\"://\"+p.hostname+(p.port?\":\"+p.port:\"\")+p.pathname+(p.query?\"?\"+p.query:\"\")+(p.fragment?\"#\"+p.fragment:\"\");}\n"
"function editURL(o,change){const p={...us(o).parts,...change};try{syncURL(o,validated(address(p)));}catch(_){}}\n"
"class URL {\n"
" constructor(input,base){if(!arguments.length)throw TypeError(\"URL required\");const parts=validated(input,base),params=new URLSearchParams(parts.query);urlState.set(this,{parts,params});ps(params).update=q=>{const p={...us(this).parts,query:q};const next=validated(address(p));us(this).parts=next;};}\n"
" static canParse(input,base){try{validated(input,base);return true;}catch(_){return false;}}\n"
" static parse(input,base){try{return new URL(input,base);}catch(_){return null;}}\n"
" get href(){return us(this).parts.href;}set href(v){syncURL(this,validated(v));}\n"
" get protocol(){return us(this).parts.scheme+\":\";}set protocol(v){editURL(this,{scheme:String(v).replace(/:$/,\"\")});}\n"
" get hostname(){return us(this).parts.hostname;}set hostname(v){v=String(v);if(!/[\\/?#@]/.test(v))editURL(this,{hostname:v});}\n"
" get host(){return this.hostname+(this.port?\":\"+this.port:\"\");}\n"
" get port(){return us(this).parts.port;}set port(v){v=String(v);if(/^\\d*$/.test(v))editURL(this,{port:v});}\n"
" get origin(){return this.protocol+\"//\"+this.host;}\n"
" get pathname(){return us(this).parts.pathname;}set pathname(v){v=scalarString(v);editURL(this,{pathname:\"/\"+v.replace(/^\\/+/,\"\").replace(/[?#]/g,c=>encodeURIComponent(c))});}\n"
" get search(){return us(this).parts.query?\"?\"+us(this).parts.query:\"\";}set search(v){editURL(this,{query:scalarString(v).replace(/^\\?/,\"\").replace(/#/g,\"%23\")});}\n"
" get hash(){return us(this).parts.fragment?\"#\"+us(this).parts.fragment:\"\";}set hash(v){editURL(this,{fragment:scalarString(v).replace(/^#/,\"\")});}\n"
" get searchParams(){return us(this).params;}\n"
" toString(){return this.href;}toJSON(){return this.href;}\n"
"}\n"
"globalThis.URLSearchParams=URLSearchParams;globalThis.URL=URL;\n"
"const loc=base?URL.parse(base):null;\n"
"globalThis.location=Object.freeze({href:base||\"\",origin:loc?.origin||\"null\",protocol:loc?.protocol||\"\",host:loc?.host||\"\",hostname:loc?.hostname||\"\",port:loc?.port||\"\",pathname:loc?.pathname||\"\",search:loc?.search||\"\",hash:loc?.hash||\"\",toString(){return this.href;}});\n"
"Object.defineProperties(document,{URL:{get(){return location.href;}},documentURI:{get(){return location.href;}},baseURI:{get(){return location.href;}},location:{get(){return globalThis.location;}}});\n"
"/* Actual wrappers are assigned native-selected prototypes, including nodes\n"
" * returned by queries. Unsupported browser subsystems are not synthesized. */\n"
"const installTypes=globalThis.__webInstallTypes,imageInfo=globalThis.__webImageInfo;\n"
"delete globalThis.__webInstallTypes;delete globalThis.__webImageInfo;\n"
"function iface(name,parent,existing){\n"
" const C=function(){throw TypeError(\"Illegal constructor\");};Object.defineProperty(C,\"name\",{value:name});\n"
" C.prototype=existing||Object.create(parent.prototype);\n"
" Object.defineProperty(C.prototype,\"constructor\",{value:C,writable:true,configurable:true});\n"
" Object.setPrototypeOf(C,parent);globalThis[name]=C;return C;\n"
"}\n"
"const Node=iface(\"Node\",EventTarget,proto),Element=iface(\"Element\",Node),HTMLElement=iface(\"HTMLElement\",Element);\n"
"const Document=iface(\"Document\",Node),HTMLDocument=iface(\"HTMLDocument\",Document),CharacterData=iface(\"CharacterData\",Node);\n"
"/* DOM Standard: legacy hasFeature always returns true; it is not a\n"
" * feature detection mechanism. No unsupported document factories exposed. */\n"
"const DOMImplementation=iface(\"DOMImplementation\",Object);\n"
"Object.defineProperty(DOMImplementation.prototype,\"hasFeature\",{value:function(){if(this!==implementation)throw TypeError(\"DOMImplementation receiver\");return true;},writable:true,configurable:true});\n"
"const implementation=Object.create(DOMImplementation.prototype);\n"
"Object.defineProperty(Document.prototype,\"implementation\",{get(){return implementation;}});\n"
"\n"
"const Text=iface(\"Text\",CharacterData),DocumentFragment=iface(\"DocumentFragment\",Node),Comment=iface(\"Comment\",CharacterData);\n"
"for(const [k,v] of Object.entries({ELEMENT_NODE:1,TEXT_NODE:3,COMMENT_NODE:8,DOCUMENT_NODE:9,DOCUMENT_FRAGMENT_NODE:11})){Object.defineProperty(Node,k,{value:v});Object.defineProperty(proto,k,{value:v});}\n"
"const names=[\"HTMLImageElement\",\"HTMLScriptElement\",\"HTMLAnchorElement\",\"HTMLInputElement\",\"HTMLFormElement\",\"HTMLButtonElement\",\"HTMLTextAreaElement\",\"HTMLSelectElement\",\"HTMLOptionElement\",\"HTMLDivElement\",\"HTMLSpanElement\",\"HTMLLinkElement\",\"HTMLStyleElement\",\"HTMLBodyElement\",\"HTMLHeadElement\",\"HTMLHtmlElement\",\"HTMLTableElement\",\"HTMLTableRowElement\",\"HTMLTableCellElement\",\"HTMLParagraphElement\",\"HTMLUListElement\",\"HTMLOListElement\",\"HTMLLIElement\",\"HTMLLabelElement\"];\n"
"const constructors=names.map(n=>iface(n,HTMLElement));\n"
"const SVGElement=iface(\"SVGElement\",Element);\n"
"const imageProto=constructors[0].prototype;\n"
"function reflected(p,name,attribute=name){Object.defineProperty(p,name,{get(){return this.getAttribute(attribute)||\"\";},set(v){this.setAttribute(attribute,scalarString(v));},configurable:true});}\n"
"for(const n of [\"alt\",\"loading\",\"decoding\",\"srcset\",\"sizes\"])reflected(imageProto,n);\n"
"Object.defineProperties(imageProto,{\n"
" src:{get(){const v=this.getAttribute(\"src\")||\"\";return v?(URL.parse(v,base)?.href||v):\"\";},set(v){this.setAttribute(\"src\",scalarString(v));}},\n"
" currentSrc:{get(){return this.src;}},\n"
" naturalWidth:{get(){return imageInfo(this)[0];}},naturalHeight:{get(){return imageInfo(this)[1];}},complete:{get(){return imageInfo(this)[2];}},\n"
" width:{get(){const v=this.getAttribute(\"width\");return v===null?this.naturalWidth:Math.max(0,parseInt(v,10)||0);},set(v){this.setAttribute(\"width\",String(Math.max(0,Number(v)>>>0)));}},\n"
" height:{get(){const v=this.getAttribute(\"height\");return v===null?this.naturalHeight:Math.max(0,parseInt(v,10)||0);},set(v){this.setAttribute(\"height\",String(Math.max(0,Number(v)>>>0)));}}\n"
"});\n"
"function Image(width,height){const el=document.createElement(\"img\");if(width!==undefined)el.width=width;if(height!==undefined)el.height=height;return el;}\n"
"Image.prototype=imageProto;globalThis.Image=Image;\n"
"for(const n of [\"name\",\"placeholder\"])for(const i of [3,5,6,7,8])reflected(constructors[i].prototype,n);\n"
"for(const i of [3,6,7])Object.defineProperty(constructors[i].prototype,\"value\",{get(){return this.__formValue?? (this.getAttribute(\"value\")||(this.localName===\"input\"&&[\"checkbox\",\"radio\"].includes(this.type.toLowerCase())?\"on\":\"\"));},set(v){v=scalarString(v);if(!this.__setFormValue(v))this.setAttribute(\"value\",v);},configurable:true});\n"
"for(const i of [5,8])reflected(constructors[i].prototype,\"value\");\n"
"Object.defineProperty(constructors[7].prototype,\"selectedIndex\",{get(){return this.__formSelected;},set(v){this.__formSelected=v;},configurable:true});\n"
"\n"
"reflected(constructors[2].prototype,\"href\");\n"
"Object.defineProperty(constructors[3].prototype,\"checked\",{get(){return this.__formChecked?? this.hasAttribute(\"checked\");},set(v){if(!this.__setFormChecked(!!v)){if(v)this.setAttribute(\"checked\",\"\");else this.removeAttribute(\"checked\");}},configurable:true});\n"
"for(const i of [3,5,6,7,8])for(const n of [\"disabled\",\"required\",\"multiple\"])Object.defineProperty(constructors[i].prototype,n,{get(){return this.hasAttribute(n);},set(v){if(v)this.setAttribute(n,\"\");else this.removeAttribute(n);}});\n"
"function listSnapshot(nodes,named=false){const a=Array.from(nodes);Object.defineProperty(a,\"item\",{value:i=>a[Number(i)]??null});if(named)Object.defineProperty(a,\"namedItem\",{value:k=>{k=String(k);return k?a.find(n=>n.id===k||n.getAttribute(\"name\")===k)??null:null;}});return a;}\n"
"const nativeAll=proto.querySelectorAll;\n"
"Object.defineProperties(proto,{\n"
" lastElementChild:{get(){const a=this.children;return a[a.length-1]??null;}},\n"
" previousElementSibling:{get(){for(let n=this.previousSibling;n;n=n.previousSibling)if(n.nodeType===1)return n;return null;}}\n"
"});\n"
"Object.assign(proto,{\n"
" toggleAttribute(name,force){name=String(name);const has=this.hasAttribute(name),next=arguments.length<2?!has:!!force;if(next&&!has)this.setAttribute(name,\"\");else if(!next&&has)this.removeAttribute(name);return next;},\n"
" replaceChildren(...nodes){const f=document.createDocumentFragment();for(const n of nodes)f.appendChild(n instanceof Node?n:document.createTextNode(String(n)));while(this.firstChild)this.removeChild(this.firstChild);this.appendChild(f);},\n"
" before(...nodes){const p=this.parentNode;if(!p)return;for(const n of nodes)p.insertBefore(n instanceof Node?n:document.createTextNode(String(n)),this);},\n"
" after(...nodes){const p=this.parentNode;if(!p)return;const next=this.nextSibling;for(const n of nodes)p.insertBefore(n instanceof Node?n:document.createTextNode(String(n)),next);}\n"
"});\n"
"Document.prototype.getElementsByName=function(name){name=String(name);return listSnapshot(nativeAll.call(this,\"[name]\").filter(n=>n.getAttribute(\"name\")===name));};\n"
"Object.defineProperty(Document.prototype,\"referrer\",{get(){return \"\";}});\n"
"\n"
"proto.querySelectorAll=function(s){return listSnapshot(nativeAll.call(this,s));};\n"
"const nativeChildren=Object.getOwnPropertyDescriptor(proto,\"children\").get,nativeChildNodes=Object.getOwnPropertyDescriptor(proto,\"childNodes\").get;\n"
"Object.defineProperties(proto,{children:{get(){return listSnapshot(nativeChildren.call(this),true);},configurable:true},childNodes:{get(){return listSnapshot(nativeChildNodes.call(this));},configurable:true}});\n"
"for(const [name,selector] of Object.entries({images:\"img\",forms:\"form\",scripts:\"script\",links:\"a[href],area[href]\",embeds:\"embed\"}))Object.defineProperty(Document.prototype,name,{get(){return listSnapshot(nativeAll.call(this,selector),true);}});\n"
"Object.defineProperty(Document.prototype,\"plugins\",{get(){return this.embeds;}});\n"
"Object.defineProperty(constructors[4].prototype,\"elements\",{get(){return listSnapshot(nativeAll.call(this,\"input,button,textarea,select\"),true);}});\n"
"Object.defineProperty(constructors[7].prototype,\"options\",{get(){return listSnapshot(nativeAll.call(this,\"option\"),true);}});\n"
"installTypes([HTMLDocument.prototype,Text.prototype,DocumentFragment.prototype,Comment.prototype,Node.prototype,Element.prototype,HTMLElement.prototype,...constructors.map(c=>c.prototype),SVGElement.prototype]);\n"
"/* UTF-8, binary bodies and bounded Fetch interfaces. */\n"
"const binaryLimit=2*1024*1024;\n"
"function binarySize(n){if(n>binaryLimit)throw RangeError(\"binary data budget\");return n;}\n"
"function bytesOf(v){if(v instanceof ArrayBuffer)return new Uint8Array(v);if(ArrayBuffer.isView(v))return new Uint8Array(v.buffer,v.byteOffset,v.byteLength);throw TypeError(\"BufferSource required\");}\n"
"function encodeIntoUTF8(s,dst){let read=0,written=0;while(read<s.length){let cp=s.codePointAt(read),units=cp>65535?2:1;if(cp>=0xd800&&cp<=0xdfff)cp=0xfffd;const n=cp<128?1:cp<2048?2:cp<65536?3:4;if(written+n>dst.length)break;\n"
" if(n===1)dst[written++]=cp;else if(n===2){dst[written++]=0xc0|(cp>>6);dst[written++]=0x80|(cp&63);}else if(n===3){dst[written++]=0xe0|(cp>>12);dst[written++]=0x80|((cp>>6)&63);dst[written++]=0x80|(cp&63);}else{dst[written++]=0xf0|(cp>>18);dst[written++]=0x80|((cp>>12)&63);dst[written++]=0x80|((cp>>6)&63);dst[written++]=0x80|(cp&63);}read+=units;}return {read,written};}\n"
"class TextEncoder {get encoding(){return \"utf-8\";}encode(input=\"\"){const s=String(input);let n=0;for(const c of s){const cp=c.codePointAt(0);n+=cp<128?1:cp<2048?2:cp<65536?3:4;binarySize(n);}const out=new Uint8Array(n);encodeIntoUTF8(s,out);return out;}encodeInto(input,destination){if(!(destination instanceof Uint8Array))throw TypeError(\"Uint8Array required\");return encodeIntoUTF8(String(input),destination);}}\n"
"const decoderState=new WeakMap();\n"
"function decoder(o){const s=decoderState.get(o);if(!s)throw TypeError(\"TextDecoder receiver\");return s;}\n"
"class TextDecoder {\n"
" constructor(label=\"utf-8\",options={}){if(![\"utf-8\",\"utf8\",\"unicode-1-1-utf-8\",\"unicode11utf8\",\"unicode20utf8\",\"x-unicode20utf8\"].includes(String(label).trim().toLowerCase()))throw RangeError(\"only UTF-8 is supported\");decoderState.set(this,{fatal:!!options.fatal,ignoreBOM:!!options.ignoreBOM,pending:new Uint8Array(0),bom:false});}\n"
" get encoding(){return \"utf-8\";}get fatal(){return decoder(this).fatal;}get ignoreBOM(){return decoder(this).ignoreBOM;}\n"
" decode(input,options={}){const s=decoder(this),stream=!!options.stream,b=input===undefined?new Uint8Array(0):bytesOf(input);const a=new Uint8Array(binarySize(b.length+s.pending.length));a.set(s.pending);a.set(b,s.pending.length);s.pending=new Uint8Array(0);let out=\"\";\n"
" const emit=cp=>{if(!s.bom){s.bom=true;if(cp===0xfeff&&!s.ignoreBOM)return;}out+=String.fromCodePoint(cp);};const invalid=()=>{if(s.fatal)throw TypeError(\"invalid UTF-8\");emit(0xfffd);};\n"
" try{for(let i=0;i<a.length;){const start=i,x=a[i++];if(x<128){emit(x);continue;}let n,cp,min=0x80,max=0xbf;\n"
" if(x>=0xc2&&x<=0xdf){n=1;cp=x&31;}else if(x>=0xe0&&x<=0xef){n=2;cp=x&15;if(x===0xe0)min=0xa0;if(x===0xed)max=0x9f;}else if(x>=0xf0&&x<=0xf4){n=3;cp=x&7;if(x===0xf0)min=0x90;if(x===0xf4)max=0x8f;}else{invalid();continue;}\n"
" let ok=true;for(let j=0;j<n;j++){if(i===a.length){if(stream){s.pending=a.slice(start);return out;}invalid();ok=false;break;}const v=a[i];if(v<(j?0x80:min)||v>(j?0xbf:max)){invalid();ok=false;break;}i++;cp=(cp<<6)|(v&63);}if(ok)emit(cp);}return out;\n"
" }catch(e){s.pending=new Uint8Array(0);s.bom=false;throw e;}finally{if(!stream){s.pending=new Uint8Array(0);s.bom=false;}}}\n"
"}\n"
"const b64alphabet=\"ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/\";\n"
"function btoa(input){const s=String(input);binarySize(s.length);let out=\"\";for(let i=0;i<s.length;i+=3){const a=s.charCodeAt(i),b=i+1<s.length?s.charCodeAt(i+1):0,c=i+2<s.length?s.charCodeAt(i+2):0;if(a>255||b>255||c>255)throw new DOMException(\"non-Latin-1 input\",\"InvalidCharacterError\");out+=b64alphabet[a>>2]+b64alphabet[((a&3)<<4)|(b>>4)]+(i+1<s.length?b64alphabet[((b&15)<<2)|(c>>6)]:\"=\")+(i+2<s.length?b64alphabet[c&63]:\"=\");}return out;}\n"
"function atob(input){let s=String(input).replace(/[\\t\\n\\f\\r ]/g,\"\");binarySize(s.length);if(s.length%4===0)s=s.replace(/={1,2}$/,\"\");if(s.length%4===1||/[^A-Za-z0-9+/]/.test(s))throw new DOMException(\"invalid base64\",\"InvalidCharacterError\");let out=\"\",acc=0,bits=0;for(const c of s){acc=(acc<<6)|b64alphabet.indexOf(c);bits+=6;if(bits>=8){bits-=8;out+=String.fromCharCode((acc>>bits)&255);}}return out;}\n"
"const blobs=new WeakMap();\n"
"function blobState(o){const b=blobs.get(o);if(!b)throw TypeError(\"Blob receiver\");return b;}\n"
"function blobType(v){const s=String(v);return /[^\\x20-\\x7e]/.test(s)?\"\":s.toLowerCase();}\n"
"class Blob {\n"
" constructor(parts=[],options={}){const chunks=[];let length=0;for(const part of parts){if(chunks.length>=4096)throw RangeError(\"blob part budget\");const b=blobs.has(part)?blobState(part).bytes:part instanceof ArrayBuffer||ArrayBuffer.isView(part)?bytesOf(part):new TextEncoder().encode(String(part));length=binarySize(length+b.length);chunks.push(b.slice());}const data=new Uint8Array(length);let off=0;for(const b of chunks){data.set(b,off);off+=b.length;}blobs.set(this,{bytes:data,type:blobType(options.type??\"\")});}\n"
" get size(){return blobState(this).bytes.length;}get type(){return blobState(this).type;}\n"
" slice(start=0,end=this.size,type=\"\"){return new Blob([blobState(this).bytes.subarray(start,end)],{type});}\n"
" async arrayBuffer(){return blobState(this).bytes.slice().buffer;}async text(){return new TextDecoder().decode(blobState(this).bytes);}async bytes(){return blobState(this).bytes.slice();}\n"
"}\n"
"class File extends Blob {constructor(parts,name,options={}){if(arguments.length<2)throw TypeError(\"File arguments required\");super(parts,options);Object.defineProperties(this,{name:{value:scalarString(name)},lastModified:{value:options.lastModified===undefined?Date.now():Math.trunc(Number(options.lastModified))||0}});}}\n"
"Object.assign(globalThis,{TextEncoder,TextDecoder,btoa,atob,Blob,File});\n"
"const headerState=new WeakMap();\n"
"function hs(o){const s=headerState.get(o);if(!s)throw TypeError(\"Headers receiver\");return s;}\n"
"function headerName(v){const s=String(v).toLowerCase();if(!/^[!#$%&'*+\\-.^_\\x60|~0-9a-z]+$/.test(s))throw TypeError(\"invalid header name\");return s;}\n"
"function headerValue(v){const s=String(v).replace(/^[\\t\\r\\n ]+|[\\t\\r\\n ]+$/g,\"\");if(/[\\r\\n\\0]/.test(s)||/[^\\x00-\\xff]/.test(s))throw TypeError(\"invalid header value\");if(s.length>8192)throw RangeError(\"header value budget\");return s;}\n"
"function mutable(o){const s=hs(o);if(s.immutable)throw TypeError(\"immutable headers\");return s.map;}\n"
"class Headers {\n"
" constructor(init){headerState.set(this,{map:new Map(),immutable:false});if(init!=null){if(init[Symbol.iterator]){for(const item of init){const a=Array.from(item);if(a.length!==2)throw TypeError(\"header pair required\");this.append(a[0],a[1]);}}else for(const k of Object.keys(init))this.append(k,init[k]);}}\n"
" append(k,v){k=headerName(k);v=headerValue(v);const m=mutable(this);if(m.has(k))v=headerValue(m.get(k)+\", \"+v);if(!m.has(k)&&m.size>=128)throw RangeError(\"header count budget\");m.set(k,v);}\n"
" set(k,v){k=headerName(k);v=headerValue(v);const m=mutable(this);if(!m.has(k)&&m.size>=128)throw RangeError(\"header count budget\");m.set(k,v);}\n"
" get(k){return hs(this).map.get(headerName(k))??null;}has(k){return hs(this).map.has(headerName(k));}delete(k){mutable(this).delete(headerName(k));}\n"
" *entries(){for(const k of [...hs(this).map.keys()].sort())yield [k,hs(this).map.get(k)];}*keys(){for(const [k] of this.entries())yield k;}*values(){for(const [,v] of this.entries())yield v;}[Symbol.iterator](){return this.entries();}forEach(fn,self){for(const [k,v] of this)fn.call(self,v,k,this);}\n"
"}\n"
"const responses=new WeakMap();\n"
"function rs(o){const s=responses.get(o);if(!s)throw TypeError(\"Response receiver\");return s;}\n"
"function bodyBytes(body){if(body==null)return null;return blobs.has(body)?blobState(body).bytes.slice():body instanceof ArrayBuffer||ArrayBuffer.isView(body)?bytesOf(body).slice(0,binarySize(bytesOf(body).length)):new TextEncoder().encode(body);}\n"
"function consume(o){const s=rs(o);if(s.used)throw TypeError(\"body used\");if(s.bytes!==null)s.used=true;return s.bytes??new Uint8Array(0);}\n"
"class Response {\n"
" constructor(body=null,init={}){const status=init.status===undefined?200:Number(init.status);if(!Number.isInteger(status)||status<200||status>599)throw RangeError(\"invalid response status\");if(body!=null&&[204,205,304].includes(status))throw TypeError(\"null body status\");const statusText=String(init.statusText??\"\");if(/[\\r\\n]/.test(statusText))throw TypeError(\"invalid status text\");const headers=new Headers(init.headers);if(body!=null&&!headers.has(\"content-type\")){const type=blobs.has(body)?blobState(body).type:typeof body===\"string\"?\"text/plain;charset=UTF-8\":\"\";if(type)headers.set(\"content-type\",type);}responses.set(this,{bytes:bodyBytes(body),used:false,status,statusText,headers,url:\"\",type:\"default\"});}\n"
" get status(){return rs(this).status;}get statusText(){return rs(this).statusText;}get ok(){return this.status>=200&&this.status<300;}get url(){return rs(this).url;}get type(){return rs(this).type;}get redirected(){return false;}get headers(){return rs(this).headers;}get bodyUsed(){return rs(this).used;}\n"
" async text(){return new TextDecoder().decode(consume(this));}async json(){return JSON.parse(await this.text());}async arrayBuffer(){return consume(this).slice().buffer;}async bytes(){return consume(this).slice();}async blob(){return new Blob([consume(this)],{type:this.headers.get(\"content-type\")??\"\"});}\n"
" clone(){const s=rs(this);if(s.used)throw TypeError(\"body used\");const r=new Response(s.bytes,{status:s.status||200,statusText:s.statusText,headers:s.headers});const t=rs(r);t.status=s.status;t.url=s.url;t.type=s.type;hs(t.headers).immutable=hs(s.headers).immutable;return r;}\n"
" static error(){const r=new Response();const s=rs(r);s.status=0;s.type=\"error\";hs(s.headers).immutable=true;return r;}\n"
" static json(data,init={}){const text=JSON.stringify(data);if(text===undefined)throw TypeError(\"invalid JSON body\");const headers=new Headers(init.headers);if(!headers.has(\"content-type\"))headers.set(\"content-type\",\"application/json\");return new Response(text,{...init,headers});}\n"
"}\n"
"function networkResponse(body,status,url,mime){const headers=new Headers();if(mime)headers.set(\"content-type\",mime);const r=new Response([204,205,304].includes(status)?null:body,{status,headers});const s=rs(r);s.url=url;s.type=\"basic\";hs(s.headers).immutable=true;return r;}\n"
"const requestsState=new WeakMap();\n"
"function rq(o){const s=requestsState.get(o);if(!s)throw TypeError(\"Request receiver\");return s;}\n"
"class Request {\n"
" constructor(input,init={}){const previous=requestsState.get(input),url=validated(previous?previous.url:input,base||undefined).href;const method=String(init.method??previous?.method??\"GET\").toUpperCase();if(method!==\"GET\"||init.body!=null)throw TypeError(\"only GET supported\");const credentials=init.credentials??previous?.credentials??\"omit\";if(credentials!==\"omit\")throw TypeError(\"only credential-free requests supported\");const headers=new Headers(init.headers??previous?.headers);const signal=init.signal??previous?.signal??new AbortController().signal;if(!signalState.has(signal))throw TypeError(\"AbortSignal required\");requestsState.set(this,{url,method,credentials,headers,signal});}\n"
" get url(){return rq(this).url;}get method(){return rq(this).method;}get headers(){return rq(this).headers;}get credentials(){return rq(this).credentials;}get signal(){return rq(this).signal;}get bodyUsed(){return false;}clone(){return new Request(this);}\n"
"}\n"
"Object.assign(globalThis,{Headers,Request,Response});\n"
"globalThis.fetch=(input,options={})=>new Promise((resolve,reject)=>{const r=new Request(input,options);if([...r.headers].length)throw TypeError(\"custom request headers unsupported\");const signal=r.signal;if(signal.aborted){reject(signal.reason);return;}const abort=()=>reject(signal.reason);signal.addEventListener(\"abort\",abort,{once:true});try{request(r.url,(ok,body,status,finalUrl,mime)=>{signal.removeEventListener(\"abort\",abort);if(signal.aborted)return;try{if(ok)resolve(networkResponse(body,status,finalUrl,mime));else reject(TypeError(\"network request failed\"));}catch(e){reject(e);}});}catch(e){signal.removeEventListener(\"abort\",abort);reject(e);}});\n"
"/* Browser-facing event constructors, DOMTokenList and timing entries. */\n"
"class UIEvent extends Event {constructor(type,init={}){super(type,init);this.view=init.view??null;this.detail=Number(init.detail??0)|0;}}\n"
"class MouseEvent extends UIEvent {constructor(type,init={}){super(type,init);for(const k of [\"screenX\",\"screenY\",\"clientX\",\"clientY\",\"movementX\",\"movementY\"])this[k]=Number(init[k]??0)||0;this.button=Number(init.button??0)|0;this.buttons=Number(init.buttons??0)>>>0;this.relatedTarget=init.relatedTarget??null;for(const k of [\"ctrlKey\",\"shiftKey\",\"altKey\",\"metaKey\"])this[k]=!!init[k];}get x(){return this.clientX;}get y(){return this.clientY;}getModifierState(k){return modifier(this,k);}}\n"
"function modifier(e,k){return !!e[({Control:\"ctrlKey\",Shift:\"shiftKey\",Alt:\"altKey\",Meta:\"metaKey\"})[k]];}\n"
"class KeyboardEvent extends UIEvent {constructor(type,init={}){super(type,init);this.key=String(init.key??\"\");this.code=String(init.code??\"\");this.location=Number(init.location??0)>>>0;for(const k of [\"ctrlKey\",\"shiftKey\",\"altKey\",\"metaKey\",\"repeat\",\"isComposing\"])this[k]=!!init[k];}getModifierState(k){return modifier(this,k);}}\n"
"class InputEvent extends UIEvent {constructor(type,init={}){super(type,init);this.data=init.data==null?null:String(init.data);this.inputType=String(init.inputType??\"\");this.isComposing=!!init.isComposing;this.dataTransfer=init.dataTransfer??null;}}\n"
"class FocusEvent extends UIEvent {constructor(type,init={}){super(type,init);this.relatedTarget=init.relatedTarget??null;}}\n"
"class WheelEvent extends MouseEvent {constructor(type,init={}){super(type,init);this.deltaX=Number(init.deltaX??0);this.deltaY=Number(init.deltaY??0);this.deltaZ=Number(init.deltaZ??0);this.deltaMode=Number(init.deltaMode??0)>>>0;}}\n"
"for(const [k,v] of Object.entries({DOM_DELTA_PIXEL:0,DOM_DELTA_LINE:1,DOM_DELTA_PAGE:2})){Object.defineProperty(WheelEvent,k,{value:v});Object.defineProperty(WheelEvent.prototype,k,{value:v});}\n"
"for(const [k,v] of Object.entries({DOM_KEY_LOCATION_STANDARD:0,DOM_KEY_LOCATION_LEFT:1,DOM_KEY_LOCATION_RIGHT:2,DOM_KEY_LOCATION_NUMPAD:3})){Object.defineProperty(KeyboardEvent,k,{value:v});Object.defineProperty(KeyboardEvent.prototype,k,{value:v});}\n"
"Object.assign(globalThis,{UIEvent,MouseEvent,KeyboardEvent,InputEvent,FocusEvent,WheelEvent});\n"
"const tokenLists=new WeakMap();\n"
"function tokenState(o){const s=tokenLists.get(o);if(!s)throw TypeError(\"DOMTokenList receiver\");return s;}\n"
"function tokenRead(o){const s=tokenState(o);return [...new Set((s.el.getAttribute(s.attr)||\"\").split(/[\\t\\n\\f\\r ]+/).filter(Boolean))];}\n"
"function tokenWrite(o,a){const s=tokenState(o);s.el.setAttribute(s.attr,a.join(\" \"));}\n"
"function tokenCheck(v){const s=String(v);if(!s)throw new DOMException(\"empty token\",\"SyntaxError\");if(/[\\t\\n\\f\\r ]/.test(s))throw new DOMException(\"whitespace in token\",\"InvalidCharacterError\");return s;}\n"
"class DOMTokenList {\n"
" constructor(){throw TypeError(\"Illegal constructor\");}\n"
" get length(){return tokenRead(this).length;}get value(){const s=tokenState(this);return s.el.getAttribute(s.attr)||\"\";}set value(v){const s=tokenState(this);s.el.setAttribute(s.attr,String(v));}\n"
" item(i){return tokenRead(this)[Number(i)>>>0]??null;}contains(v){return tokenRead(this).includes(String(v));}\n"
" add(...args){const vs=args.map(tokenCheck),a=tokenRead(this);for(const v of vs)if(!a.includes(v))a.push(v);tokenWrite(this,a);}\n"
" remove(...args){const vs=args.map(tokenCheck);tokenWrite(this,tokenRead(this).filter(x=>!vs.includes(x)));}\n"
" toggle(v,force){v=tokenCheck(v);const a=tokenRead(this),has=a.includes(v),on=arguments.length<2?!has:!!force;if(on!==has){if(on)a.push(v);else a.splice(a.indexOf(v),1);tokenWrite(this,a);}return on;}\n"
" replace(oldToken,newToken){oldToken=tokenCheck(oldToken);newToken=tokenCheck(newToken);const a=tokenRead(this),i=a.indexOf(oldToken);if(i<0)return false;const j=a.indexOf(newToken);if(j>=0&&j!==i){if(j<i)a.splice(i,1);else{a[i]=newToken;a.splice(j,1);}}else a[i]=newToken;tokenWrite(this,a);return true;}\n"
" *values(){yield* tokenRead(this);}*keys(){yield* tokenRead(this).keys();}*entries(){yield* tokenRead(this).entries();}[Symbol.iterator](){return this.values();}forEach(fn,self){tokenRead(this).forEach((v,i)=>fn.call(self,v,i,this));}toString(){return this.value;}\n"
"}\n"
"const tokenCache=new WeakMap();\n"
"function classTokens(el){let list=tokenCache.get(el);if(!list){const obj=Object.create(DOMTokenList.prototype);tokenLists.set(obj,{el,attr:\"class\"});list=new Proxy(obj,{get(t,k,r){if(typeof k===\"string\"&&/^(0|[1-9]\\d*)$/.test(k))return t.item(Number(k))??undefined;return Reflect.get(t,k,r);},has(t,k){return typeof k===\"string\"&&/^(0|[1-9]\\d*)$/.test(k)?Number(k)<t.length:Reflect.has(t,k);}});tokenLists.set(list,{el,attr:\"class\"});tokenCache.set(el,list);}return list;}\n"
"globalThis.DOMTokenList=DOMTokenList;\n"
"const performanceEntries=[];\n"
"function addTiming(name,type,start,duration,detail){const e=Object.freeze({name:String(name),entryType:type,startTime:start,duration,detail,toJSON(){return {name:this.name,entryType:this.entryType,startTime:this.startTime,duration:this.duration,detail:this.detail};}});if(performanceEntries.length>=256)performanceEntries.shift();performanceEntries.push(e);return e;}\n"
"function timingPoint(v){if(typeof v===\"number\"){if(!Number.isFinite(v)||v<0)throw TypeError(\"invalid time\");return v;}for(let i=performanceEntries.length-1;i>=0;i--){const e=performanceEntries[i];if(e.entryType===\"mark\"&&e.name===String(v))return e.startTime;}throw new DOMException(\"unknown mark\",\"SyntaxError\");}\n"
"function clearTiming(type,name){for(let i=performanceEntries.length-1;i>=0;i--)if(performanceEntries[i].entryType===type&&(name===undefined||performanceEntries[i].name===String(name)))performanceEntries.splice(i,1);}\n"
"Object.assign(globalThis.performance,{timeOrigin:Date.now(),mark(name,opts={}){const t=opts.startTime===undefined?now()-epoch:timingPoint(Number(opts.startTime));return addTiming(name,\"mark\",t,0,opts.detail??null);},measure(name,start,end){let a=0,b=now()-epoch,detail=null;if(start&&typeof start===\"object\"){detail=start.detail??null;const hasStart=start.start!==undefined,hasEnd=start.end!==undefined,hasDuration=start.duration!==undefined;if(hasDuration&&hasStart===hasEnd)throw TypeError(\"measure requires exactly one endpoint with duration\");if(hasStart)a=timingPoint(start.start);if(hasEnd)b=timingPoint(start.end);if(hasDuration){const d=timingPoint(Number(start.duration));if(hasStart)b=a+d;else a=b-d;}}else{if(start!==undefined)a=timingPoint(start);if(end!==undefined)b=timingPoint(end);}return addTiming(name,\"measure\",a,b-a,detail);},getEntries(){return performanceEntries.slice().sort((a,b)=>a.startTime-b.startTime);},getEntriesByType(type){return this.getEntries().filter(e=>e.entryType===String(type));},getEntriesByName(name,type){return this.getEntries().filter(e=>e.name===String(name)&&(type===undefined||e.entryType===String(type)));},clearMarks(name){clearTiming(\"mark\",name);},clearMeasures(name){clearTiming(\"measure\",name);}});\n"
"AbortSignal.timeout=function(ms){ms=Number(ms);if(!Number.isFinite(ms)||ms<0||ms>2147483647)throw RangeError(\"invalid timeout\");const c=new AbortController();schedule(()=>c.abort(new DOMException(\"The operation timed out\",\"TimeoutError\")),ms,false,[],false);return c.signal;};\n"
"class XMLHttpRequest extends EventTarget {constructor(){super();this.readyState=0;this.status=0;this.responseText=\"\";this.response=null;this._seq=0;}addEventListener(...args){add.apply(this,args);}removeEventListener(...args){remove.apply(this,args);}dispatchEvent(e){return dispatch.call(this,e);} _event(t){this.dispatchEvent(new Event(t));}\n"
" open(method,url,async=true){if(String(method).toUpperCase()!==\"GET\"||async===false)throw TypeError(\"only async GET\");this._seq++;this._url=String(url);this.readyState=1;this._event(\"readystatechange\");}\n"
" send(body=null){if(this.readyState!==1||body!==null)throw TypeError(\"invalid send\");const seq=++this._seq;this.readyState=2;this._event(\"readystatechange\");fetch(this._url).then(async r=>{const t=await r.text();if(seq!==this._seq)return;this.status=r.status;this.response=this.responseText=t;this.readyState=4;this._event(\"readystatechange\");this._event(\"load\");this._event(\"loadend\");},()=>{if(seq!==this._seq)return;this.readyState=4;this._event(\"readystatechange\");this._event(\"error\");this._event(\"loadend\");});}\n"
" abort(){this._seq++;this.readyState=0;this.status=0;this._event(\"abort\");this._event(\"loadend\");}}\n"
" globalThis.XMLHttpRequest=XMLHttpRequest;\n"
" return {pump(){mediaPump();const t=now();let n=0;for(const [id,v] of Array.from(timers)){if(n>=8)break;if(!timers.has(id)||v.due>t)continue;n++;if(v.repeat)v.due=t+v.ms;else timers.delete(id);try{v.fn.apply(globalThis,v.raf?[t-epoch]:v.args);}catch(e){reportError(e);}}},\n"
" dispatch(target,type){if(type===\"DOMContentLoaded\"){ready=\"interactive\";dispatchInternal(document,new Event(\"readystatechange\"),true);return dispatchInternal(document,new Event(type,{bubbles:true}),true);}if(type===\"load\"&&target===document){ready=\"complete\";dispatchInternal(document,new Event(\"readystatechange\"),true);return dispatchInternal(globalThis,new Event(type),true);}if(type===\"load\"||type===\"error\")return dispatchInternal(target,new Event(type),true);if(type===\"input\"||type===\"change\")return dispatchInternal(target,new Event(type,{bubbles:true}),true);return dispatchInternal(target,new Event(type,{bubbles:true,cancelable:true}),true);}};\n"
"})\n"
;
int web_api_install(web_script_t *s) {
    JSContext *ctx=s->ctx;
    JSValue f=JS_Eval(ctx,bootstrap,sizeof(bootstrap)-1,"web-api.js",JS_EVAL_TYPE_GLOBAL);
    if(JS_IsException(f))return -1;
    JSValue args[5]={JS_NewCFunction(ctx,now,"now",0),JS_NewCFunction(ctx,request,"request",2),JS_NewString(ctx,s->base?s->base:""),JS_NewCFunction(ctx,report,"report",2),JS_NewCFunction(ctx,parse_url,"parseURL",2)};
    int valid=1;
    for(unsigned i=0;i<5;i++) if(JS_IsException(args[i])) valid=0;
    JSValue result=valid?JS_Call(ctx,f,JS_UNDEFINED,5,args):JS_EXCEPTION;
    JS_FreeValue(ctx,f);for(unsigned i=0;i<5;i++)JS_FreeValue(ctx,args[i]);
    if(JS_IsException(result))return -1;
    s->pump=JS_GetPropertyStr(ctx,result,"pump");s->dispatch=JS_GetPropertyStr(ctx,result,"dispatch");JS_FreeValue(ctx,result);
    if(!JS_IsFunction(ctx,s->pump)||!JS_IsFunction(ctx,s->dispatch)) {
        if(!JS_IsException(s->pump)&&!JS_IsException(s->dispatch))
            JS_ThrowTypeError(ctx,"web API bootstrap did not return callbacks");
        return -1;
    }
    return 0;
}
