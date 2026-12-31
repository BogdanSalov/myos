/* Native asynchronous HTTP transport. A worker owns only C data; JS values are
 * created and consumed exclusively on the owning thread. */
#include "script.h"
#include "../network/session.h"
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/random.h>
#include <errno.h>
#include <mbedtls/md.h>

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
/* Web Crypto uses the kernel CSPRNG, never Math.random or a user-space
 * pseudo-random fallback. Hashes reuse the already linked mbedTLS provider. */
static JSValue random_bytes(JSContext *ctx,JSValueConst self,int argc,JSValueConst *argv){
    (void)self;uint32_t n=0;
    if(!argc||JS_ToUint32(ctx,&n,argv[0]))return JS_EXCEPTION;
    if(n>65536)return JS_ThrowRangeError(ctx,"random byte quota");
    uint8_t *buf=js_malloc(ctx,n?n:1);if(!buf)return JS_EXCEPTION;
    size_t off=0;
    while(off<n){
        ssize_t rc=getrandom(buf+off,n-off,GRND_NONBLOCK);
        if(rc<0&&errno==EINTR)continue;
        if(rc<=0){js_free(ctx,buf);return JS_ThrowInternalError(ctx,"kernel randomness unavailable");}
        off+=(size_t)rc;
    }
    JSValue result=JS_NewArrayBufferCopy(ctx,buf,n);js_free(ctx,buf);return result;
}
static JSValue digest_bytes(JSContext *ctx,JSValueConst self,int argc,JSValueConst *argv){
    (void)self;if(argc!=2)return JS_ThrowTypeError(ctx,"digest arguments");
    int32_t bits=0;if(JS_ToInt32(ctx,&bits,argv[0]))return JS_EXCEPTION;
    size_t n=0;uint8_t *bytes=JS_GetArrayBuffer(ctx,&n,argv[1]);
    if(!bytes)return JS_EXCEPTION;
    mbedtls_md_type_t alg=bits==1?MBEDTLS_MD_SHA1:bits==256?MBEDTLS_MD_SHA256:bits==384?MBEDTLS_MD_SHA384:bits==512?MBEDTLS_MD_SHA512:MBEDTLS_MD_NONE;
    const mbedtls_md_info_t *info=mbedtls_md_info_from_type(alg);
    if(!info)return JS_ThrowTypeError(ctx,"unsupported digest");
    unsigned char result[64];
    if(mbedtls_md(info,bytes,n,result))return JS_ThrowInternalError(ctx,"digest failed");
    return JS_NewArrayBufferCopy(ctx,result,mbedtls_md_get_size(info));
}
static JSValue now(JSContext *ctx,JSValueConst self,int argc,JSValueConst *argv) {
    (void)self;(void)argc;(void)argv;
    return JS_NewFloat64(ctx,(double)web_script_now());
}
static void *download(void *opaque) {
    web_js_request_t *r=opaque;
    const char *url=r->url;char *next=NULL;
    web_http_options_t options={.method=r->method,.headers=r->headers,.body=r->body,.body_size=r->body_size,.response_headers=&r->response_headers};
    for(unsigned hop=0;hop<=8;hop++){
        if(__atomic_load_n(&r->cancel,__ATOMIC_ACQUIRE))break;
        if(web_fetch_http(url,&r->cancel,&r->response,&options))break;
        if(!r->response.url||!web_same_origin(r->base,r->response.url))break;
        long status=r->response.status;
        if(status==301||status==302||status==303||status==307||status==308){
            if(hop==8||!r->response.redirect||!web_same_origin(r->base,r->response.redirect)||
               !web_csp_allow(r->csp,CSP_CONNECT,r->base,r->response.redirect,NULL,0,NULL,0))break;
            free(next);next=r->response.redirect;r->response.redirect=NULL;
            web_response_free(&r->response);free(r->response_headers);r->response_headers=NULL;
            url=next;r->redirected=1;
            if((status==303&&strcmp(options.method,"HEAD"))||((status==301||status==302)&&!strcmp(options.method,"POST"))){
                options.method="GET";options.body=NULL;options.body_size=0;
            }
            continue;
        }
        r->ok=status>=200&&status<600;break;
    }
    free(next);__atomic_store_n(&r->done,1,__ATOMIC_RELEASE);return NULL;
}
static int forbidden_header(const char *p,size_t n){
    static const char *names[]={"host","cookie","cookie2","content-length","connection","transfer-encoding","upgrade","origin","referer","te","trailer","expect","keep-alive","via","access-control-request-method","access-control-request-headers","accept-encoding","user-agent"};
    if(n>=4&&!strncasecmp(p,"sec-",4))return 1;
    if(n>=6&&!strncasecmp(p,"proxy-",6))return 1;
    for(unsigned i=0;i<sizeof(names)/sizeof(*names);i++)if(strlen(names[i])==n&&!strncasecmp(p,names[i],n))return 1;
    return 0;
}
static int header_block_valid(const char *p,size_t n){
    if(n>65536||memchr(p,0,n)||memchr(p,'\r',n))return 0;
    const char *end=p+n;
    while(p<end){
        const char *line=memchr(p,'\n',(size_t)(end-p));if(!line)line=end;
        const char *colon=memchr(p,':',(size_t)(line-p));
        if(!colon||colon==p||forbidden_header(p,(size_t)(colon-p)))return 0;
        for(const char *q=p;q<colon;q++)if(!((*q>='a'&&*q<='z')||(*q>='A'&&*q<='Z')||(*q>='0'&&*q<='9')||strchr("!#$%&'*+-.^_`|~",*q)))return 0;
        for(const char *q=colon+1;q<line;q++)if(((unsigned char)*q<32&&*q!='\t')||*q==127)return 0;
        p=line<end?line+1:end;
    }
    return 1;
}
static void free_request_data(JSContext *ctx,web_js_request_t *r){
    js_free(ctx,r->url);js_free(ctx,r->headers);js_free(ctx,r->body);
    free(r->response_headers);web_response_free(&r->response);
}
/* Queue requests in submission order. Only active transfers occupy a
 * worker slot; pending requests and their URLs use the runtime allocator.
 * There is no lifetime request quota. */
static void start_requests(web_script_t *s){
    if(s->suspended)return;
    for(unsigned i=0;i<WEB_JS_REQUESTS&&s->network_head;i++){
        if(s->network[i].active)continue;
        web_js_request_t *q=s->network_head;
        s->network_head=q->next;if(!s->network_head)s->network_tail=NULL;
        web_js_request_t *r=&s->network[i];*r=*q;r->next=NULL;r->active=1;
        js_free(s->ctx,q);
        if(pthread_create(&r->thread,NULL,download,r)){
            r->ok=0;__atomic_store_n(&r->done,1,__ATOMIC_RELEASE);
        }else r->started=1;
    }
}
static JSValue request(JSContext *ctx,JSValueConst self,int argc,JSValueConst *argv) {
    (void)self;
    web_script_t *s=JS_GetContextOpaque(ctx);
    if(argc!=5||!JS_IsFunction(ctx,argv[4])||!s->base||s->suspended)
        return JS_ThrowTypeError(ctx,"request unavailable");
    size_t n=0;const char *raw=JS_ToCStringLen(ctx,&n,argv[0]);
    if(!raw)return JS_EXCEPTION;
    char *url=n<=WEB_URL_MAX&&!memchr(raw,0,n)?web_url(s->base,raw):NULL;
    JS_FreeCString(ctx,raw);
    if(!url||!web_same_origin(s->base,url)){free(url);return JS_ThrowTypeError(ctx,"same-origin requests only");}
    if(!web_csp_allow(s->csp,CSP_CONNECT,s->base,url,NULL,0,NULL,0)){free(url);return JS_ThrowTypeError(ctx,"connect-src blocked request");}
    web_js_request_t *r=js_mallocz(ctx,sizeof(*r));
    if(!r){free(url);return JS_EXCEPTION;}
    size_t len=strlen(url)+1;r->url=js_malloc(ctx,len);
    if(!r->url){free(url);js_free(ctx,r);return JS_EXCEPTION;}
    memcpy(r->url,url,len);free(url);
    const char *method=JS_ToCString(ctx,argv[1]);size_t hn=0;
    const char *headers=JS_ToCStringLen(ctx,&hn,argv[3]);
    int method_ok=method&&(!strcmp(method,"GET")||!strcmp(method,"HEAD")||!strcmp(method,"POST")||!strcmp(method,"PUT")||!strcmp(method,"PATCH")||!strcmp(method,"DELETE")||!strcmp(method,"OPTIONS"));
    if(!method_ok||!headers||!header_block_valid(headers,hn)){
        if(method)JS_FreeCString(ctx,method);if(headers)JS_FreeCString(ctx,headers);
        free_request_data(ctx,r);js_free(ctx,r);return JS_ThrowTypeError(ctx,"invalid HTTP request");
    }
    strcpy(r->method,method);JS_FreeCString(ctx,method);
    r->headers=js_malloc(ctx,hn+1);
    if(r->headers)memcpy(r->headers,headers,hn+1);
    JS_FreeCString(ctx,headers);
    if(!r->headers){free_request_data(ctx,r);js_free(ctx,r);return JS_EXCEPTION;}
    if(!JS_IsNull(argv[2])){
        size_t bn=0;uint8_t *bytes=JS_GetArrayBuffer(ctx,&bn,argv[2]);
        if(!bytes||bn>WEB_RESOURCE_BODY_MAX||!strcmp(r->method,"GET")||!strcmp(r->method,"HEAD")){
            free_request_data(ctx,r);js_free(ctx,r);return JS_ThrowTypeError(ctx,"invalid HTTP request body");
        }
        r->body=js_malloc(ctx,bn?bn:1);
        if(!r->body){free_request_data(ctx,r);js_free(ctx,r);return JS_EXCEPTION;}
        if(bn)memcpy(r->body,bytes,bn);r->body_size=bn;
    }
    r->base=s->base;r->csp=s->csp;
    r->callback=JS_DupValue(ctx,argv[4]);r->id=++s->request_serial;
    uint64_t id=r->id;
    if(s->network_tail)s->network_tail->next=r;else s->network_head=r;
    s->network_tail=r;start_requests(s);s->wake_at=0;
    return JS_NewFloat64(ctx,(double)id);
}
static void release_pending(web_script_t *s,web_js_request_t *r){
    JS_FreeValue(s->ctx,r->callback);free_request_data(s->ctx,r);js_free(s->ctx,r);
}
static JSValue cancel_request(JSContext *ctx,JSValueConst self,int argc,JSValueConst *argv){
    (void)self;web_script_t *s=JS_GetContextOpaque(ctx);double id=0;
    if(!argc||JS_ToFloat64(ctx,&id,argv[0]))return JS_UNDEFINED;
    if(!(id>0&&id<9007199254740992.0))return JS_UNDEFINED;
    web_js_request_t *prev=NULL,*r=s->network_head;
    while(r){
        if(r->id==(uint64_t)id){
            if(prev)prev->next=r->next;else s->network_head=r->next;
            if(s->network_tail==r)s->network_tail=prev;
            release_pending(s,r);return JS_UNDEFINED;
        }
        prev=r;r=r->next;
    }
    for(unsigned i=0;i<WEB_JS_REQUESTS;i++)if(s->network[i].active&&s->network[i].id==(uint64_t)id)
        __atomic_store_n(&s->network[i].cancel,1,__ATOMIC_RELEASE);
    return JS_UNDEFINED;
}
void web_api_network_poll(web_script_t *s) {
    JSContext *ctx=s->ctx;
    for(unsigned i=0;i<WEB_JS_REQUESTS;i++){
        if(web_script_budget_expired(s))break;
        web_js_request_t *r=&s->network[i];
        if(!r->active||!__atomic_load_n(&r->done,__ATOMIC_ACQUIRE))continue;
        if(r->started)pthread_join(r->thread,NULL);
        JSValue cb=r->callback;int cancelled=__atomic_load_n(&r->cancel,__ATOMIC_ACQUIRE);
        JSValue args[7];
        if(!cancelled){
            args[0]=JS_NewBool(ctx,r->ok);
            args[1]=JS_NewArrayBufferCopy(ctx,(const uint8_t *)(r->ok&&r->response.body?r->response.body:""),r->ok?r->response.size:0);
            args[2]=JS_NewInt32(ctx,(int)r->response.status);
            args[3]=JS_NewString(ctx,r->response.url?r->response.url:"");
            args[4]=JS_NewString(ctx,r->response.mime?r->response.mime:"");
            args[5]=JS_NewString(ctx,r->response_headers?r->response_headers:"");args[6]=JS_NewBool(ctx,r->redirected);
        }
        free_request_data(ctx,r);*r=(web_js_request_t){0};
        start_requests(s);
        if(!cancelled){
            int valid=1;for(unsigned j=0;j<7;j++)if(JS_IsException(args[j]))valid=0;
            JSValue v=valid?JS_Call(ctx,cb,JS_UNDEFINED,7,args):JS_EXCEPTION;
            if(JS_IsException(v)){JSValue e=JS_GetException(ctx);JS_FreeValue(ctx,e);}
            JS_FreeValue(ctx,v);for(unsigned j=0;j<7;j++)JS_FreeValue(ctx,args[j]);
        }
        JS_FreeValue(ctx,cb);
        break; /* one network completion is one task */
    }
    start_requests(s);
}
void web_api_network_cancel_all(web_script_t *s){
    while(s->network_head){web_js_request_t *r=s->network_head;s->network_head=r->next;release_pending(s,r);}
    s->network_tail=NULL;
    for(unsigned i=0;i<WEB_JS_REQUESTS;i++)if(s->network[i].active)
        __atomic_store_n(&s->network[i].cancel,1,__ATOMIC_RELEASE);
}
void web_api_destroy(web_script_t *s) {
    web_api_network_cancel_all(s);
    for(unsigned i=0;i<WEB_JS_REQUESTS;i++){
        web_js_request_t *r=&s->network[i];if(!r->active)continue;
        if(r->started)pthread_join(r->thread,NULL);
        JS_FreeValue(s->ctx,r->callback);free_request_data(s->ctx,r);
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
"(function(now,request,base,report,parseURL,cancelRequest,randomBytes,digestBytes){\n"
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
"for(const i of [3,6,7])Object.defineProperty(constructors[i].prototype,\"value\",{get(){return this.__formValue?? (this.localName===\"textarea\"?this.textContent:this.getAttribute(\"value\")?? (this.localName===\"input\"&&[\"checkbox\",\"radio\"].includes(this.type.toLowerCase())?\"on\":\"\"));},set(v){v=v===null&&this.localName!==\"select\"?\"\":scalarString(v);if(!this.__setFormValue(v)){if(this.localName===\"textarea\")this.textContent=v;else this.setAttribute(\"value\",v);}},configurable:true});\n"
"for(const i of [5,8])reflected(constructors[i].prototype,\"value\");\n"
"Object.defineProperty(constructors[7].prototype,\"selectedIndex\",{get(){return this.__formSelected;},set(v){this.__formSelected=v;},configurable:true});\n"
"\n"
"reflected(constructors[2].prototype,\"href\");\n"
"Object.defineProperty(constructors[3].prototype,\"checked\",{get(){return this.__formChecked?? this.hasAttribute(\"checked\");},set(v){if(!this.__setFormChecked(!!v)){if(v)this.setAttribute(\"checked\",\"\");else this.removeAttribute(\"checked\");}},configurable:true});\n"
"for(const i of [3,5,6,7,8])for(const n of [\"disabled\",\"required\",\"multiple\"])Object.defineProperty(constructors[i].prototype,n,{get(){return this.hasAttribute(n);},set(v){if(v)this.setAttribute(n,\"\");else this.removeAttribute(n);}});\n"
"const domRevision=globalThis.__webDOMRevision;delete globalThis.__webDOMRevision;\n"
"const collectionStates=new WeakMap(),collectionCache=new WeakMap();\n"
"function collectionState(o){const s=collectionStates.get(o);if(!s)throw TypeError(\"collection receiver\");return s;}\n"
"function collectionRead(o){const s=collectionState(o);if(s.read){const r=domRevision();if(s.revision!==r){const nodes=s.read();s.nodes=nodes;s.revision=r;}}return s.nodes;}\n"
"function collectionIndex(k){return typeof k===\"string\"&&/^(0|[1-9]\\d*)$/.test(k)&&Number(k)<4294967295;}\n"
"function namedNode(o,k){k=String(k);return k?collectionRead(o).find(n=>n.id===k||(n.namespaceURI===\"http://www.w3.org/1999/xhtml\"&&n.getAttribute(\"name\")===k))??null:null;}\n"
"class NodeList {constructor(){throw TypeError(\"Illegal constructor\");}get length(){return collectionRead(this).length;}item(i){return collectionRead(this)[Number(i)>>>0]??null;}*values(){for(let i=0;i<this.length;i++)yield this[i];}*keys(){for(let i=0;i<this.length;i++)yield i;}*entries(){for(let i=0;i<this.length;i++)yield [i,this[i]];}[Symbol.iterator](){return this.values();}forEach(fn,self){if(typeof fn!==\"function\")throw TypeError(\"callback required\");for(let i=0;i<this.length;i++)fn.call(self,this[i],i,this);}}\n"
"class HTMLCollection {constructor(){throw TypeError(\"Illegal constructor\");}get length(){return collectionRead(this).length;}item(i){return collectionRead(this)[Number(i)>>>0]??null;}namedItem(k){return namedNode(this,k);}*[Symbol.iterator](){for(let i=0;i<this.length;i++)yield this[i];}}\n"
"Object.defineProperty(NodeList.prototype,Symbol.toStringTag,{value:\"NodeList\",configurable:true});Object.defineProperty(HTMLCollection.prototype,Symbol.toStringTag,{value:\"HTMLCollection\",configurable:true});Object.assign(globalThis,{NodeList,HTMLCollection});\n"
"function collection(nodes,read,named){const target=Object.create(named?HTMLCollection.prototype:NodeList.prototype);const state={nodes,read,revision:-1};const proxy=new Proxy(target,{get(t,k,r){if(collectionIndex(k))return collectionRead(r)[Number(k)];if(Reflect.has(t,k))return Reflect.get(t,k,r);if(named&&typeof k===\"string\")return namedNode(r,k)??undefined;},has(t,k){return Reflect.has(t,k)||(collectionIndex(k)?Number(k)<collectionRead(proxy).length:named&&typeof k===\"string\"&&namedNode(proxy,k)!==null);},ownKeys(t){const a=collectionRead(proxy),keys=a.map((_,i)=>String(i));if(named)for(const n of a)for(const k of [n.id,n.namespaceURI===\"http://www.w3.org/1999/xhtml\"?n.getAttribute(\"name\"):null])if(k&&!Reflect.has(t,k)&&!keys.includes(k))keys.push(k);return [...new Set([...keys,...Reflect.ownKeys(t)])];},getOwnPropertyDescriptor(t,k){const d=Reflect.getOwnPropertyDescriptor(t,k);if(d)return d;const v=collectionIndex(k)?collectionRead(proxy)[Number(k)]:named&&typeof k===\"string\"&&!Reflect.has(t,k)?namedNode(proxy,k)??undefined:undefined;return v===undefined?undefined:{value:v,writable:false,enumerable:collectionIndex(k),configurable:true};},set(t,k,v,r){if(collectionIndex(k)||named&&typeof k===\"string\"&&namedNode(proxy,k))return false;return Reflect.set(t,k,v,r);}});collectionStates.set(proxy,state);return proxy;}\n"
"function listSnapshot(nodes){return collection(Array.from(nodes),null,false);}\n"
"function liveCollection(owner,key,read,named){let cache=collectionCache.get(owner);if(!cache){cache=new Map();collectionCache.set(owner,cache);}if(!cache.has(key))cache.set(key,collection([],read,named));return cache.get(key);}\n"
"function descendants(root,test){const out=[];let n=root.firstChild;while(n){if(n.nodeType===1&&test(n))out.push(n);if(n.firstChild){n=n.firstChild;continue;}while(n!==root&&!n.nextSibling)n=n.parentNode;n=n===root?null:n.nextSibling;}return out;}\n"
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
"Document.prototype.getElementsByName=function(name){name=String(name);return collection([],()=>descendants(this,n=>n.namespaceURI===\"http://www.w3.org/1999/xhtml\"&&n.getAttribute(\"name\")===name),false);};\n"
"Object.defineProperty(Document.prototype,\"referrer\",{get(){return \"\";}});\n"
"\n"
"proto.querySelectorAll=function(s){return listSnapshot(nativeAll.call(this,s));};\n"
"const nativeChildren=Object.getOwnPropertyDescriptor(proto,\"children\").get,nativeChildNodes=Object.getOwnPropertyDescriptor(proto,\"childNodes\").get;\n"
"Object.defineProperties(proto,{children:{get(){return liveCollection(this,\"children\",()=>nativeChildren.call(this),true);},configurable:true},childNodes:{get(){return liveCollection(this,\"childNodes\",()=>nativeChildNodes.call(this),false);},configurable:true}});\n"
"proto.getElementsByTagName=function(tag){tag=String(tag);return collection([],()=>descendants(this,n=>tag===\"*\"||(n.namespaceURI===\"http://www.w3.org/1999/xhtml\"?n.localName===tag.toLowerCase():n.tagName===tag)),true);};\n"
"proto.getElementsByClassName=function(names){const tokens=String(names).trim().split(/[\\t\\n\\f\\r ]+/).filter(Boolean);return collection([],()=>tokens.length?descendants(this,n=>{const list=(n.getAttribute(\"class\")||\"\").split(/[\\t\\n\\f\\r ]+/);return tokens.every(t=>list.includes(t));}):[],true);};\n"
"for(const [name,selector] of Object.entries({images:\"img\",forms:\"form\",scripts:\"script\",links:\"a[href],area[href]\",embeds:\"embed\"}))Object.defineProperty(Document.prototype,name,{get(){return liveCollection(this,name,()=>nativeAll.call(this,selector),true);}});\n"
"Object.defineProperty(Document.prototype,\"plugins\",{get(){return this.embeds;}});\n"
"Object.defineProperty(constructors[4].prototype,\"elements\",{get(){return liveCollection(this,\"elements\",()=>nativeAll.call(this,\"input,button,textarea,select\"),true);}});\n"
"Object.defineProperty(constructors[7].prototype,\"options\",{get(){return liveCollection(this,\"options\",()=>nativeAll.call(this,\"option\"),true);}});\n"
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
"const secureContext=typeof base===\"string\"&&(/^https:\\/\\//i.test(base)||/^http:\\/\\/(localhost|127\\.0\\.0\\.1|\\[::1\\])(?=[:/]|$)/i.test(base));\n"
"const cryptoKey={},subtleKey={};\n"
"class SubtleCrypto {constructor(key){if(key!==subtleKey)throw TypeError(\"Illegal constructor\");}async digest(algorithm,data){const name=String(typeof algorithm===\"object\"&&algorithm!==null?algorithm.name:algorithm).toUpperCase();const bits={\"SHA-1\":1,\"SHA-256\":256,\"SHA-384\":384,\"SHA-512\":512}[name];if(!bits)throw new DOMException(\"unsupported digest\",\"NotSupportedError\");const bytes=bytesOf(data);return digestBytes(bits,bytes.slice().buffer);}}\n"
"class Crypto {constructor(key){if(key!==cryptoKey)throw TypeError(\"Illegal constructor\");}getRandomValues(array){if(![Int8Array,Uint8Array,Uint8ClampedArray,Int16Array,Uint16Array,Int32Array,Uint32Array,BigInt64Array,BigUint64Array].some(C=>array instanceof C))throw new DOMException(\"integer TypedArray required\",\"TypeMismatchError\");if(array.byteLength>65536)throw new DOMException(\"random byte quota\",\"QuotaExceededError\");new Uint8Array(array.buffer,array.byteOffset,array.byteLength).set(new Uint8Array(randomBytes(array.byteLength)));return array;}}\n"
"const cryptoObject=new Crypto(cryptoKey);\n"
"if(secureContext){const subtle=new SubtleCrypto(subtleKey);Object.defineProperty(Crypto.prototype,\"subtle\",{get(){return subtle;},configurable:true});Object.defineProperty(Crypto.prototype,\"randomUUID\",{value:function(){const b=new Uint8Array(randomBytes(16));b[6]=(b[6]&15)|64;b[8]=(b[8]&63)|128;const h=Array.from(b,v=>v.toString(16).padStart(2,\"0\")).join(\"\");return h.slice(0,8)+\"-\"+h.slice(8,12)+\"-\"+h.slice(12,16)+\"-\"+h.slice(16,20)+\"-\"+h.slice(20);},writable:true,configurable:true});globalThis.SubtleCrypto=SubtleCrypto;}\n"
"Object.defineProperties(globalThis,{Crypto:{value:Crypto,writable:true,configurable:true},crypto:{get(){return cryptoObject;},configurable:true},isSecureContext:{get(){return secureContext;},configurable:true}});\n"
"const formDataState=new WeakMap();\n"
"function fdState(o){const a=formDataState.get(o);if(!a)throw TypeError(\"FormData receiver\");return a;}\n"
"function fdValue(v,filename,hasFilename){if(blobs.has(v)){if(v instanceof File&&!hasFilename)return v;return new File([v],hasFilename?scalarString(filename):\"blob\",{type:v.type,lastModified:v instanceof File?v.lastModified:Date.now()});}if(hasFilename)throw TypeError(\"filename requires Blob\");return scalarString(v);}\n"
"function formDisabled(el){if(el.disabled)return true;for(let p=el.parentElement;p;p=p.parentElement)if(p.localName===\"fieldset\"&&p.hasAttribute(\"disabled\")){const legend=Array.from(p.children).find(x=>x.localName===\"legend\");if(!legend||!legend.contains(el))return true;}return false;}\n"
"class FormData {\n"
" constructor(form,submitter){formDataState.set(this,[]);if(form===undefined){if(submitter!==undefined)throw TypeError(\"form required\");return;}if(!(form instanceof HTMLFormElement))throw TypeError(\"form required\");if(submitter!==undefined&&submitter!==null){const t=(submitter.getAttribute?.(\"type\")||(submitter.localName===\"button\"?\"submit\":\"\")).toLowerCase();if(![\"submit\",\"image\"].includes(t)||!Array.from(form.elements).includes(submitter))throw new DOMException(\"invalid submitter\",\"NotFoundError\");}for(const el of form.elements){const name=el.getAttribute(\"name\");if(!name||formDisabled(el))continue;const tag=el.localName,type=(el.getAttribute(\"type\")||(tag===\"button\"?\"submit\":\"text\")).toLowerCase();if(tag===\"button\"||[\"submit\",\"image\",\"reset\",\"button\"].includes(type)){if(el!==submitter||![\"submit\",\"image\"].includes(type))continue;if(type===\"image\"){this.append(name+\".x\",\"0\");this.append(name+\".y\",\"0\");continue;}}if([\"checkbox\",\"radio\"].includes(type)&&!el.checked)continue;if(type===\"file\"){this.append(name,new File([],\"\",{type:\"application/octet-stream\"}));continue;}if(tag===\"select\"){if(el.selectedIndex<0)continue;const selected=el.options.item(el.selectedIndex);if(selected&&!selected.disabled)this.append(name,selected.getAttribute(\"value\")??selected.textContent);continue;}this.append(name,el.value??el.getAttribute(\"value\")??\"\");}}\n"
" append(name,value,filename){fdState(this).push([scalarString(name),fdValue(value,filename,arguments.length>=3)]);}\n"
" set(name,value,filename){name=scalarString(name);const v=fdValue(value,filename,arguments.length>=3),a=fdState(this),i=a.findIndex(e=>e[0]===name);if(i<0)a.push([name,v]);else{a[i][1]=v;for(let j=a.length-1;j>i;j--)if(a[j][0]===name)a.splice(j,1);}}\n"
" delete(name){name=scalarString(name);const a=fdState(this);for(let i=a.length-1;i>=0;i--)if(a[i][0]===name)a.splice(i,1);}get(name){name=scalarString(name);return fdState(this).find(e=>e[0]===name)?.[1]??null;}getAll(name){name=scalarString(name);return fdState(this).filter(e=>e[0]===name).map(e=>e[1]);}has(name){name=scalarString(name);return fdState(this).some(e=>e[0]===name);}\n"
" *entries(){for(const e of fdState(this))yield [e[0],e[1]];}*keys(){for(const [k] of this)yield k;}*values(){for(const [,v] of this)yield v;}[Symbol.iterator](){return this.entries();}forEach(fn,self){if(typeof fn!==\"function\")throw TypeError(\"callback required\");for(const [k,v] of this)fn.call(self,v,k,this);}}\n"
"Object.defineProperty(FormData.prototype,Symbol.toStringTag,{value:\"FormData\",configurable:true});globalThis.FormData=FormData;\n"
"function normalizeCRLF(s){return s.replace(/\\r\\n|\\r|\\n/g,\"\\r\\n\");}\n"
"function multipartName(s){return normalizeCRLF(s).replace(/\\r/g,\"%0D\").replace(/\\n/g,\"%0A\").replace(/\"/g,\"%22\");}\n"
"function multipart(form){const boundary=\"----MyOSForm\"+Array.from(new Uint8Array(randomBytes(24)),b=>b.toString(16).padStart(2,\"0\")).join(\"\"),chunks=[];for(const [k,v] of form){let head=\"--\"+boundary+\"\\r\\nContent-Disposition: form-data; name=\\\"\"+multipartName(k)+\"\\\"\";if(v instanceof File){head+=\"; filename=\\\"\"+multipartName(v.name)+\"\\\"\\r\\nContent-Type: \"+(v.type||\"application/octet-stream\")+\"\\r\\n\\r\\n\";chunks.push(head,v,\"\\r\\n\");}else chunks.push(head+\"\\r\\n\\r\\n\",normalizeCRLF(v),\"\\r\\n\");}chunks.push(\"--\"+boundary+\"--\\r\\n\");return new Blob(chunks,{type:\"multipart/form-data; boundary=\"+boundary});}\n"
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
" get status(){return rs(this).status;}get statusText(){return rs(this).statusText;}get ok(){return this.status>=200&&this.status<300;}get url(){return rs(this).url;}get type(){return rs(this).type;}get redirected(){return !!rs(this).redirected;}get headers(){return rs(this).headers;}get bodyUsed(){return rs(this).used;}\n"
" async text(){return new TextDecoder().decode(consume(this));}async json(){return JSON.parse(await this.text());}async arrayBuffer(){return consume(this).slice().buffer;}async bytes(){return consume(this).slice();}async blob(){return new Blob([consume(this)],{type:this.headers.get(\"content-type\")??\"\"});}\n"
" clone(){const s=rs(this);if(s.used)throw TypeError(\"body used\");const r=new Response(s.bytes,{status:s.status||200,statusText:s.statusText,headers:s.headers});const t=rs(r);t.status=s.status;t.url=s.url;t.type=s.type;t.redirected=s.redirected;hs(t.headers).immutable=hs(s.headers).immutable;return r;}\n"
" static error(){const r=new Response();const s=rs(r);s.status=0;s.type=\"error\";hs(s.headers).immutable=true;return r;}\n"
" static json(data,init={}){const text=JSON.stringify(data);if(text===undefined)throw TypeError(\"invalid JSON body\");const headers=new Headers(init.headers);if(!headers.has(\"content-type\"))headers.set(\"content-type\",\"application/json\");return new Response(text,{...init,headers});}\n"
"}\n"
"function networkResponse(body,status,url,mime,raw,redirected,head){const headers=new Headers();for(const line of String(raw).split(\"\\r\\n\")){const i=line.indexOf(\":\");if(i>0)try{headers.append(line.slice(0,i),line.slice(i+1));}catch{}}if(mime&&!headers.has(\"content-type\"))headers.set(\"content-type\",mime);const r=new Response(head||[204,205,304].includes(status)?null:body,{status,headers});const s=rs(r);s.url=url;s.type=\"basic\";s.redirected=!!redirected;hs(s.headers).immutable=true;return r;}\n"
"const requestsState=new WeakMap();\n"
"function rq(o){const s=requestsState.get(o);if(!s)throw TypeError(\"Request receiver\");return s;}\n"
"class Request {\n"
" constructor(input,init={}){const previous=requestsState.get(input),url=validated(previous?previous.url:input,base||undefined).href;const method=String(init.method??previous?.method??\"GET\").toUpperCase();if(![\"GET\",\"HEAD\",\"POST\",\"PUT\",\"PATCH\",\"DELETE\",\"OPTIONS\"].includes(method))throw TypeError(\"unsupported method\");const credentials=init.credentials??previous?.credentials??\"omit\";if(credentials!==\"omit\")throw TypeError(\"only credential-free requests supported\");const headers=new Headers(init.headers??previous?.headers);const signal=init.signal??previous?.signal??new AbortController().signal;if(!signalState.has(signal))throw TypeError(\"AbortSignal required\");let raw=init.body===undefined?previous?.body:init.body;if(formDataState.has(raw))raw=multipart(raw);const body=bodyBytes(raw);if(body&&[\"GET\",\"HEAD\"].includes(method))throw TypeError(\"body forbidden for GET/HEAD\");if(body&&!headers.has(\"content-type\")){const type=raw instanceof URLSearchParams?\"application/x-www-form-urlencoded;charset=UTF-8\":blobs.has(raw)?blobState(raw).type:typeof raw===\"string\"?\"text/plain;charset=UTF-8\":\"\";if(type)headers.set(\"content-type\",type);}requestsState.set(this,{url,method,credentials,headers,signal,body,used:false});}\n"
" get url(){return rq(this).url;}get method(){return rq(this).method;}get headers(){return rq(this).headers;}get credentials(){return rq(this).credentials;}get signal(){return rq(this).signal;}get bodyUsed(){return rq(this).used;}clone(){if(this.bodyUsed)throw TypeError(\"body used\");return new Request(this);}async arrayBuffer(){const s=rq(this);if(s.used)throw TypeError(\"body used\");s.used=!!s.body;return (s.body??new Uint8Array()).slice().buffer;}async text(){return new TextDecoder().decode(await this.arrayBuffer());}async json(){return JSON.parse(await this.text());}\n"
"}\n"
"Object.assign(globalThis,{Headers,Request,Response});\n"
"globalThis.fetch=(input,options={})=>new Promise((resolve,reject)=>{const r=new Request(input,options),s=rq(r);if(input instanceof Request&&input.bodyUsed)throw TypeError(\"body used\");const signal=r.signal;if(signal.aborted){reject(signal.reason);return;}let id=0;const abort=()=>{if(id)cancelRequest(id);reject(signal.reason);};signal.addEventListener(\"abort\",abort,{once:true});try{id=request(r.url,r.method,s.body?s.body.buffer:null,Array.from(r.headers,([k,v])=>k+\": \"+v).join(\"\\n\"),(ok,body,status,finalUrl,mime,headers,redirected)=>{signal.removeEventListener(\"abort\",abort);if(signal.aborted)return;try{if(ok)resolve(networkResponse(body,status,finalUrl,mime,headers,redirected,r.method===\"HEAD\"));else reject(TypeError(\"network request failed\"));}catch(e){reject(e);}});if(input instanceof Request&&rq(input).body)rq(input).used=true;}catch(e){signal.removeEventListener(\"abort\",abort);reject(e);}});\n"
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
"/* Geometry is supplied by the layout engine, not CSS property guesses. */\n"
"const geometry=globalThis.__webGeometry;delete globalThis.__webGeometry;\n"
"const rectData=new WeakMap();\n"
"function rectState(o){const r=rectData.get(o);if(!r)throw TypeError(\"DOMRect receiver\");return r;}\n"
"class DOMRectReadOnly {\n"
" constructor(x=0,y=0,width=0,height=0){rectData.set(this,[Number(x),Number(y),Number(width),Number(height)]);}\n"
" get x(){return rectState(this)[0];}get y(){return rectState(this)[1];}get width(){return rectState(this)[2];}get height(){return rectState(this)[3];}\n"
" get top(){return Math.min(this.y,this.y+this.height);}get right(){return Math.max(this.x,this.x+this.width);}get bottom(){return Math.max(this.y,this.y+this.height);}get left(){return Math.min(this.x,this.x+this.width);}\n"
" toJSON(){return {x:this.x,y:this.y,width:this.width,height:this.height,top:this.top,right:this.right,bottom:this.bottom,left:this.left};}\n"
" static fromRect(r={}){return new DOMRectReadOnly(r.x??0,r.y??0,r.width??0,r.height??0);}\n"
"}\n"
"class DOMRect extends DOMRectReadOnly {\n"
" static fromRect(r={}){return new DOMRect(r.x??0,r.y??0,r.width??0,r.height??0);}\n"
"}\n"
"for(const [i,k] of [\"x\",\"y\",\"width\",\"height\"].entries())Object.defineProperty(DOMRect.prototype,k,{get(){return rectState(this)[i];},set(v){rectState(this)[i]=Number(v);},configurable:true});\n"
"Object.assign(globalThis,{DOMRect,DOMRectReadOnly});\n"
"Element.prototype.getBoundingClientRect=function(){return new DOMRect(...geometry(this).slice(0,4));};\n"
"/* CSSOM View and the single supported top-level browsing context. */\n"
"const windowMetrics=globalThis.__webWindowMetrics,boxMetrics=globalThis.__webBoxMetrics,requestScroll=globalThis.__webScroll;\n"
"delete globalThis.__webWindowMetrics;delete globalThis.__webBoxMetrics;delete globalThis.__webScroll;\n"
"const globalWindow=globalThis;\n"
"for(const name of [\"window\",\"self\",\"top\",\"parent\",\"frames\"])Object.defineProperty(globalWindow,name,{get(){return globalWindow;},configurable:name!==\"top\",enumerable:true});\n"
"Object.defineProperties(globalWindow,{frameElement:{get(){return null;},configurable:true,enumerable:true},opener:{value:null,writable:true,configurable:true,enumerable:true},length:{get(){return 0;},configurable:true,enumerable:true},closed:{get(){return false;},configurable:true,enumerable:true},name:{value:\"\",writable:true,configurable:true,enumerable:true}});\n"
"const metricNames={innerWidth:0,innerHeight:1,outerWidth:2,outerHeight:3,screenX:4,screenY:5,screenLeft:4,screenTop:5,devicePixelRatio:11,scrollX:12,scrollY:13,pageXOffset:12,pageYOffset:13};\n"
"for(const [k,i] of Object.entries(metricNames))Object.defineProperty(globalWindow,k,{get(){return windowMetrics()[i];},configurable:true,enumerable:true});\n"
"const Screen=iface(\"Screen\",EventTarget),screenObject=Object.create(Screen.prototype);\n"
"for(const [k,i] of Object.entries({width:6,height:7,availWidth:8,availHeight:9,colorDepth:10,pixelDepth:10}))Object.defineProperty(Screen.prototype,k,{get(){return windowMetrics()[i];},configurable:true,enumerable:true});\n"
"Object.defineProperty(globalWindow,\"screen\",{get(){return screenObject;},configurable:true,enumerable:true});\n"
"const VisualViewport=iface(\"VisualViewport\",EventTarget),visual=Object.create(VisualViewport.prototype);\n"
"for(const [k,i] of Object.entries({width:0,height:1,pageLeft:12,pageTop:13}))Object.defineProperty(VisualViewport.prototype,k,{get(){return windowMetrics()[i];},configurable:true,enumerable:true});\n"
"Object.defineProperties(VisualViewport.prototype,{offsetLeft:{get(){return 0;},configurable:true},offsetTop:{get(){return 0;},configurable:true},scale:{get(){return 1;},configurable:true}});\n"
"Object.defineProperty(globalWindow,\"visualViewport\",{get(){return visual;},configurable:true,enumerable:true});\n"
"Object.defineProperty(Document.prototype,\"scrollingElement\",{get(){return this.compatMode===\"BackCompat\"?this.body:this.documentElement;},configurable:true,enumerable:true});\n"
"const boxNames=[\"offsetLeft\",\"offsetTop\",\"offsetWidth\",\"offsetHeight\",\"clientLeft\",\"clientTop\",\"clientWidth\",\"clientHeight\",\"scrollLeft\",\"scrollTop\",\"scrollWidth\",\"scrollHeight\",\"offsetParent\"];\n"
"for(let i=0;i<boxNames.length;i++){const k=boxNames[i],proto=i<4||i===12?HTMLElement.prototype:Element.prototype;const descriptor={get(){const v=boxMetrics(this)[i];return i===12?v:Math.round(v);},configurable:true,enumerable:true};if(i===8||i===9)descriptor.set=function(v){requestScroll(this,i-8,Number(v));};Object.defineProperty(proto,k,descriptor);}\n"
"function scrollCoordinates(x,y){return x!==null&&typeof x===\"object\"?[x.left,x.top]:[x,y];}\n"
"function scrollRequest(target,x,y,relative){const a=scrollCoordinates(x,y);for(let i=0;i<2;i++){if(a[i]===undefined)continue;let v=Number(a[i]);if(!Number.isFinite(v))v=0;if(relative)v+=target?boxMetrics(target)[8+i]:windowMetrics()[12+i];requestScroll(target,i,v);}}\n"
"globalWindow.scroll=globalWindow.scrollTo=function(x,y){scrollRequest(null,x,y,false);};\n"
"globalWindow.scrollBy=function(x,y){scrollRequest(null,x,y,true);};\n"
"Element.prototype.scroll=Element.prototype.scrollTo=function(x,y){scrollRequest(this,x,y,false);};\n"
"Element.prototype.scrollBy=function(x,y){scrollRequest(this,x,y,true);};\n"
"/* Queue mutation records from successful native DOM operations. The native\n"
" * methods remain responsible for CSP, resource limits and tree validity. */\n"
"const mutationStates=new WeakMap(),mutationActive=new Set();\n"
"const nodeContains=proto.contains;\n"
"const mutationJob=Promise.resolve(),thenMutation=Promise.prototype.then;\n"
"let mutationScheduled=false;\n"
"function ms(o){const s=mutationStates.get(o);if(!s)throw TypeError(\"MutationObserver receiver\");return s;}\n"
"function matching(target,type,name){const matches=[];\n"
" for(const obs of mutationActive){const s=ms(obs);let found=false,old=false;for(const [node,opt] of s.targets){if(node!==target&&(!opt.subtree||!nodeContains.call(node,target)))continue;\n"
" if(!opt[type]||(type===\"attributes\"&&opt.filter&&!opt.filter.has(name)))continue;found=true;if(type===\"attributes\"&&opt.attributeOldValue||type===\"characterData\"&&opt.characterDataOldValue)old=true;}\n"
" if(found)matches.push([obs,old]);}return matches;}\n"
"function mutationList(a){return listSnapshot(a);}\n"
"function enqueueMutation(matches,type,target,added=[],removed=[],previous=null,next=null,name=null,oldValue=null){\n"
" if(!matches.length)return;\n"
" for(const [observer,old] of matches){const s=ms(observer);if(s.records.length>=256)continue;\n"
" const record=Object.create(MutationRecord.prototype);mutationRecordState.set(record,{type,target,addedNodes:mutationList(added),removedNodes:mutationList(removed),previousSibling:previous,nextSibling:next,attributeName:name,attributeNamespace:null,oldValue:old?oldValue:null});s.records.push(record);}\n"
" if(!mutationScheduled){mutationScheduled=true;thenMutation.call(mutationJob,deliverMutations);}\n"
"}\n"
"function deliverMutations(){mutationScheduled=false;const batch=[];for(const obs of mutationActive){const s=ms(obs);if(s.records.length){batch.push([obs,s.records]);s.records=[];}}\n"
" for(const [obs,records] of batch){const s=ms(obs);try{s.callback.call(obs,records,obs);}catch(e){reportError(e);}}}\n"
"const mutationRecordState=new WeakMap();\n"
"class MutationRecord {constructor(){throw TypeError(\"Illegal constructor\");}}\n"
"for(const k of [\"type\",\"target\",\"addedNodes\",\"removedNodes\",\"previousSibling\",\"nextSibling\",\"attributeName\",\"attributeNamespace\",\"oldValue\"])Object.defineProperty(MutationRecord.prototype,k,{get(){const s=mutationRecordState.get(this);if(!s)throw TypeError(\"MutationRecord receiver\");return s[k];},configurable:true});\n"
"class MutationObserver {\n"
" constructor(callback){if(typeof callback!==\"function\")throw TypeError(\"callback required\");mutationStates.set(this,{callback,targets:new Map(),records:[]});}\n"
" observe(target,options){if(!(target instanceof Node)||options==null)throw TypeError(\"target and options required\");const s=ms(this);\n"
" const opt={childList:!!options.childList,subtree:!!options.subtree,attributes:options.attributes===undefined?(options.attributeOldValue!==undefined||options.attributeFilter!==undefined):!!options.attributes,characterData:options.characterData===undefined?options.characterDataOldValue!==undefined:!!options.characterData,attributeOldValue:!!options.attributeOldValue,characterDataOldValue:!!options.characterDataOldValue,filter:null};\n"
" if(options.attributeFilter!==undefined){const filter=new Set();for(const name of options.attributeFilter){if(filter.size>=128)throw RangeError(\"attribute filter budget\");filter.add(String(name));}opt.filter=filter;}\n"
" if(!opt.childList&&!opt.attributes&&!opt.characterData||!opt.attributes&&(opt.attributeOldValue||opt.filter)||!opt.characterData&&opt.characterDataOldValue)throw TypeError(\"invalid observation options\");\n"
" if(!mutationActive.has(this)&&mutationActive.size>=64||!s.targets.has(target)&&s.targets.size>=32)throw RangeError(\"observer budget\");s.targets.set(target,opt);mutationActive.add(this);}\n"
" disconnect(){const s=ms(this);s.targets.clear();s.records=[];mutationActive.delete(this);}\n"
" takeRecords(){const s=ms(this),out=s.records;s.records=[];return out;}\n"
"}\n"
"Object.assign(globalThis,{MutationObserver,MutationRecord});\n"
"const nativeSetAttribute=proto.setAttribute,nativeRemoveAttribute=proto.removeAttribute,nativeGetAttribute=proto.getAttribute;\n"
"function mutationAttrName(target,name){name=String(name);return target.namespaceURI===\"http://www.w3.org/1999/xhtml\"?name.toLowerCase():name;}\n"
"proto.setAttribute=function(name,value){if(!mutationActive.size)return nativeSetAttribute.apply(this,arguments);if(arguments.length<2)return nativeSetAttribute.apply(this,arguments);\n"
" const key=mutationAttrName(this,name),matches=matching(this,\"attributes\",key),old=matches.length?nativeGetAttribute.call(this,key):null;\n"
" const result=nativeSetAttribute.call(this,key,value);enqueueMutation(matches,\"attributes\",this,[],[],null,null,key,old);return result;};\n"
"proto.removeAttribute=function(name){if(!mutationActive.size||!arguments.length)return nativeRemoveAttribute.apply(this,arguments);\n"
" const key=mutationAttrName(this,name),matches=matching(this,\"attributes\",key),old=matches.length?nativeGetAttribute.call(this,key):null;\n"
" const result=nativeRemoveAttribute.call(this,key);if(old!==null)enqueueMutation(matches,\"attributes\",this,[],[],null,null,key,old);return result;};\n"
"function wrapContentSetter(key){const d=Object.getOwnPropertyDescriptor(proto,key);Object.defineProperty(proto,key,{...d,set(value){\n"
" if(!mutationActive.size)return d.set.call(this,value);\n"
" const character=this.nodeType===3||this.nodeType===8,type=character?\"characterData\":\"childList\",matches=matching(this,type,null);\n"
" if(!matches.length)return d.set.call(this,value);\n"
" const removed=character?[]:Array.from(nativeChildNodes.call(this)),old=character?d.get.call(this):null;\n"
" const result=d.set.call(this,value),added=character?[]:Array.from(nativeChildNodes.call(this));if(character||removed.length||added.length)enqueueMutation(matches,type,this,added,removed,null,null,null,old);return result;}});}\n"
"wrapContentSetter(\"textContent\");wrapContentSetter(\"innerHTML\");\n"
"const childOperations={appendChild:proto.appendChild,insertBefore:proto.insertBefore,removeChild:proto.removeChild,replaceChild:proto.replaceChild};\n"
"for(const key of Object.keys(childOperations)){const native=childOperations[key];proto[key]=function(child,other){\n"
" if(!mutationActive.size||!(child instanceof Node)||key===\"replaceChild\"&&child===other||key===\"insertBefore\"&&child===other)return native.apply(this,arguments);\n"
" const removing=key===\"removeChild\",replacing=key===\"replaceChild\",old=replacing?other:removing?child:null;\n"
" const matches=matching(this,\"childList\",null),oldParent=removing?null:child.parentNode;\n"
" const added=removing?[]:child.nodeType===11?Array.from(nativeChildNodes.call(child)):[child];\n"
" const moved=oldParent?matching(oldParent,\"childList\",null):child.nodeType===11?matching(child,\"childList\",null):[];\n"
" const prev=child.previousSibling,next=child.nextSibling,oldPrev=old?.previousSibling??null,oldNext=old?.nextSibling??null;\n"
" const result=native.apply(this,arguments);\n"
" if(oldParent&&moved.length)enqueueMutation(moved,\"childList\",oldParent,[],[child],prev,next);\n"
" else if(child.nodeType===11&&moved.length&&added.length)enqueueMutation(moved,\"childList\",child,[],added);\n"
" if(added.length||old){const p=added.length?added[0].previousSibling:oldPrev,n=added.length?added[added.length-1].nextSibling:oldNext;enqueueMutation(matches,\"childList\",this,added,old?[old]:[],p,n);}\n"
" return result;};}\n"
"/* Intersection checks run on the UI/layout tick and report threshold crossings. */\n"
"const intersectionStates=new WeakMap(),intersectionActive=new Set(),intersectionEntries=new WeakMap();\n"
"let intersectionTargets=0;\n"
"function ios(o){const s=intersectionStates.get(o);if(!s)throw TypeError(\"IntersectionObserver receiver\");return s;}\n"
"function marginTokens(input){const parts=String(input??\"0px\").trim().split(/\\s+/);if(parts.length<1||parts.length>4)throw new DOMException(\"invalid rootMargin\",\"SyntaxError\");\n"
" const out=parts.map(p=>{const m=/^([+-]?(?:\\d+(?:\\.\\d*)?|\\.\\d+))(px|%)$/i.exec(p);if(!m||!Number.isFinite(Number(m[1])))throw new DOMException(\"invalid rootMargin\",\"SyntaxError\");return [Number(m[1]),m[2].toLowerCase()];});\n"
" if(out.length===1)out.push(out[0],out[0],out[0]);else if(out.length===2)out.push(out[0],out[1]);else if(out.length===3)out.push(out[1]);return out;}\n"
"function rectIntersect(a,b){const x=Math.max(a.left,b.left),y=Math.max(a.top,b.top),right=Math.min(a.right,b.right),bottom=Math.min(a.bottom,b.bottom);return {touch:right>=x&&bottom>=y,rect:right>=x&&bottom>=y?new DOMRectReadOnly(x,y,right-x,bottom-y):new DOMRectReadOnly()};}\n"
"class IntersectionObserverEntry {constructor(){throw TypeError(\"Illegal constructor\");}}\n"
"for(const k of [\"time\",\"target\",\"rootBounds\",\"boundingClientRect\",\"intersectionRect\",\"isIntersecting\",\"intersectionRatio\"])Object.defineProperty(IntersectionObserverEntry.prototype,k,{get(){const s=intersectionEntries.get(this);if(!s)throw TypeError(\"IntersectionObserverEntry receiver\");return s[k];},configurable:true});\n"
"class IntersectionObserver {\n"
" constructor(callback,options={}){if(typeof callback!==\"function\")throw TypeError(\"callback required\");const root=options.root??null;if(root!==null&&root!==document&&!(root instanceof Element))throw TypeError(\"invalid root\");\n"
" const margin=marginTokens(options.rootMargin),input=options.threshold??0,thresholds=[];for(const t of typeof input===\"number\"?[input]:input){const v=Number(t);if(!Number.isFinite(v)||v<0||v>1)throw RangeError(\"invalid threshold\");if(thresholds.length>=128)throw RangeError(\"threshold budget\");thresholds.push(v);}if(!thresholds.length)thresholds.push(0);thresholds.sort((a,b)=>a-b);\n"
" intersectionStates.set(this,{callback,root,margin,thresholds:Object.freeze(thresholds),targets:new Map(),records:[]});}\n"
" get root(){return ios(this).root;}get rootMargin(){return ios(this).margin.map(a=>a.join(\"\")).join(\" \");}get thresholds(){return ios(this).thresholds;}\n"
" observe(target){if(!(target instanceof Element))throw TypeError(\"element required\");const s=ios(this);if(s.targets.has(target))return;if(intersectionTargets>=128||!intersectionActive.has(this)&&intersectionActive.size>=64)throw RangeError(\"intersection observer budget\");\n"
" s.targets.set(target,{index:-1,intersecting:false});intersectionTargets++;intersectionActive.add(this);}\n"
" unobserve(target){const s=ios(this);if(s.targets.delete(target))intersectionTargets--;if(!s.targets.size&&!s.records.length)intersectionActive.delete(this);}\n"
" disconnect(){const s=ios(this);intersectionTargets-=s.targets.size;s.targets.clear();s.records=[];intersectionActive.delete(this);}\n"
" takeRecords(){const s=ios(this),records=s.records;s.records=[];if(!s.targets.size)intersectionActive.delete(this);return records;}\n"
"}\n"
"Object.assign(globalThis,{IntersectionObserver,IntersectionObserverEntry});\n"
"let nextIntersectionCheck=0;\n"
"function intersectionPump(){\n"
" if(!intersectionActive.size||now()<nextIntersectionCheck)return;nextIntersectionCheck=now()+100;\n"
" const viewportGeometry=geometry(null),view=new DOMRectReadOnly(0,0,viewportGeometry[9],viewportGeometry[10]);\n"
" const cache=new Map();const get=el=>{if(!cache.has(el))cache.set(el,geometry(el));return cache.get(el);};const time=now()-epoch;\n"
" const notify=[];\n"
" for(const obs of intersectionActive){const s=ios(obs);let root=view,rootPresent=true;\n"
" if(s.root&&s.root!==document){const g=get(s.root);root=new DOMRectReadOnly(...g.slice(0,4));rootPresent=!!g[8];}\n"
" const [t,r,b,l]=s.margin.map(a=>a[1]===\"%\"?a[0]*root.width/100:a[0]);const bounds=new DOMRectReadOnly(root.x-l,root.y-t,Math.max(0,root.width+l+r),Math.max(0,root.height+t+b));\n"
" for(const [target,last] of s.targets){const g=get(target),rect=new DOMRectReadOnly(...g.slice(0,4));let intersection=new DOMRectReadOnly(),intersecting=false;\n"
" if(rootPresent&&g[8]&&(!s.root||s.root===document||s.root!==target&&nodeContains.call(s.root,target))){const v=rectIntersect(rect,bounds);\n"
" if(v.touch){if(g[8]===2){const clipped=rectIntersect(new DOMRectReadOnly(...g.slice(4,8)),bounds);intersection=clipped.rect;intersecting=clipped.touch;}else if(rect.width===0||rect.height===0){intersection=v.rect;intersecting=true;}}}\n"
" const area=rect.width*rect.height,ratio=area>0?Math.min(1,intersection.width*intersection.height/area):intersecting?1:0;\n"
" let index=s.thresholds.findIndex(t=>t>ratio);if(index<0)index=s.thresholds.length;\n"
" if(index!==last.index||intersecting!==last.intersecting){last.index=index;last.intersecting=intersecting;const entry=Object.create(IntersectionObserverEntry.prototype);intersectionEntries.set(entry,{time,target,rootBounds:bounds,boundingClientRect:rect,intersectionRect:intersection,isIntersecting:intersecting,intersectionRatio:ratio});if(s.records.length<256)s.records.push(entry);}\n"
" }\n"
" if(s.records.length)notify.push(obs);}\n"
" for(const obs of notify){const s=ios(obs),records=obs.takeRecords();if(records.length)try{s.callback.call(obs,records,obs);}catch(e){reportError(e);}}\n"
"}\n"
"const xhrState=new WeakMap();function xs(o){const s=xhrState.get(o);if(!s)throw TypeError(\"XHR receiver\");return s;}\n"
"class XMLHttpRequest extends EventTarget {\n"
" constructor(){super();xhrState.set(this,{ready:0,status:0,statusText:\"\",url:\"\",headers:new Headers(),responseHeaders:null,response:null,text:\"\",type:\"\",timeout:0,credentials:false,sent:false,seq:0,controller:null,timer:0});}\n"
" get readyState(){return xs(this).ready;}get status(){return xs(this).status;}get statusText(){return xs(this).statusText;}get responseURL(){return xs(this).url;}get response(){return xs(this).response;}get responseText(){const s=xs(this);if(s.type!==\"\"&&s.type!==\"text\")throw new DOMException(\"responseType is not text\",\"InvalidStateError\");return s.text;}\n"
" get responseType(){return xs(this).type;}set responseType(v){const s=xs(this);if(s.ready>=3)throw new DOMException(\"response already received\",\"InvalidStateError\");v=String(v);if([\"\",\"text\",\"json\",\"arraybuffer\",\"blob\"].includes(v))s.type=v;}get timeout(){return xs(this).timeout;}set timeout(v){xs(this).timeout=Number(v)>>>0;}get withCredentials(){return xs(this).credentials;}set withCredentials(v){const s=xs(this);if(s.sent||s.ready>1)throw new DOMException(\"request started\",\"InvalidStateError\");s.credentials=!!v;}\n"
" _event(t){dispatchInternal(this,new Event(t),true);} _state(v){xs(this).ready=v;this._event(\"readystatechange\");}\n"
" open(method,url,async=true,user=null,password=null){const s=xs(this);if(async===false||user!==null||password!==null)throw new DOMException(\"synchronous or authenticated XHR unsupported\",\"NotSupportedError\");method=String(method).toUpperCase();if(![\"GET\",\"HEAD\",\"POST\",\"PUT\",\"PATCH\",\"DELETE\",\"OPTIONS\"].includes(method))throw new DOMException(\"unsupported method\",\"SecurityError\");const target=validated(url,base||undefined).href;s.seq++;if(s.controller)s.controller.abort();if(s.timer)clearTimeout(s.timer);Object.assign(s,{method,target,status:0,statusText:\"\",url:\"\",headers:new Headers(),responseHeaders:null,response:null,text:\"\",sent:false,controller:null,timer:0});this._state(1);}\n"
" setRequestHeader(name,value){const s=xs(this);if(s.ready!==1||s.sent)throw new DOMException(\"request not open\",\"InvalidStateError\");s.headers.append(name,value);}\n"
" getResponseHeader(name){const s=xs(this);return s.ready<2||!s.responseHeaders?null:s.responseHeaders.get(name);}\n"
" getAllResponseHeaders(){const s=xs(this);return s.ready<2||!s.responseHeaders?\"\":Array.from(s.responseHeaders,([k,v])=>k+\": \"+v+\"\\r\\n\").join(\"\");}\n"
" _fail(seq,type){const s=xs(this);if(seq!==s.seq||!s.sent)return;s.sent=false;if(s.timer)clearTimeout(s.timer);s.timer=0;s.status=0;s.statusText=s.url=s.text=\"\";s.response=s.responseHeaders=null;s.controller=null;this._state(4);this._event(type);this._event(\"loadend\");}\n"
" send(body=null){const s=xs(this);if(s.ready!==1||s.sent)throw new DOMException(\"invalid send\",\"InvalidStateError\");s.sent=true;const seq=++s.seq,controller=new AbortController();s.controller=controller;if([\"GET\",\"HEAD\"].includes(s.method))body=null;this._event(\"loadstart\");if(seq!==s.seq||!s.sent)return;if(s.timeout)s.timer=setTimeout(()=>{if(seq!==s.seq||!s.sent)return;controller.abort();this._fail(seq,\"timeout\");},s.timeout);fetch(s.target,{method:s.method,headers:s.headers,body,credentials:s.credentials?\"include\":\"omit\",signal:controller.signal}).then(async r=>{if(seq!==s.seq||!s.sent)return;s.status=r.status;s.statusText=r.statusText;s.url=r.url;s.responseHeaders=r.headers;this._state(2);if(seq!==s.seq||!s.sent)return;this._state(3);if(seq!==s.seq||!s.sent)return;let value;switch(s.type){case \"arraybuffer\":value=await r.arrayBuffer();break;case \"blob\":value=await r.blob();break;case \"json\":try{value=await r.json();}catch{value=null;}break;default:value=await r.text();}if(seq!==s.seq||!s.sent)return;if(s.type===\"\"||s.type===\"text\")s.text=value;s.response=value;s.sent=false;s.controller=null;if(s.timer)clearTimeout(s.timer);s.timer=0;this._state(4);this._event(\"load\");this._event(\"loadend\");}).catch(()=>this._fail(seq,\"error\"));}\n"
" abort(){const s=xs(this);if(s.sent){const seq=s.seq;s.controller?.abort();this._fail(seq,\"abort\");}s.seq++;s.ready=0;s.status=0;s.response=null;s.text=\"\";}\n"
"}\n"
"for(const [k,v] of Object.entries({UNSENT:0,OPENED:1,HEADERS_RECEIVED:2,LOADING:3,DONE:4})){Object.defineProperty(XMLHttpRequest,k,{value:v});Object.defineProperty(XMLHttpRequest.prototype,k,{value:v});}\n"
" globalThis.XMLHttpRequest=XMLHttpRequest;\n"
" return {pump(){mediaPump();intersectionPump();const t=now();let n=0;if(timers.size)for(const [id,v] of Array.from(timers)){if(n>=1)break;if(!timers.has(id)||v.due>t)continue;n++;if(v.repeat)v.due=t+v.ms;else timers.delete(id);try{v.fn.apply(globalThis,v.raf?[t-epoch]:v.args);}catch(e){reportError(e);}}let wake=intersectionActive.size?nextIntersectionCheck:Infinity;for(const v of timers.values())if(v.due<wake)wake=v.due;return Number.isFinite(wake)?wake:null;},\n"
" dispatch(target,type){if(type===\"DOMContentLoaded\"){ready=\"interactive\";dispatchInternal(document,new Event(\"readystatechange\"),true);return dispatchInternal(document,new Event(type,{bubbles:true}),true);}if(type===\"load\"&&target===document){ready=\"complete\";dispatchInternal(document,new Event(\"readystatechange\"),true);return dispatchInternal(globalThis,new Event(type),true);}if(type===\"load\"||type===\"error\")return dispatchInternal(target,new Event(type),true);if(type===\"input\"||type===\"change\")return dispatchInternal(target,new Event(type,{bubbles:true}),true);return dispatchInternal(target,new Event(type,{bubbles:true,cancelable:true}),true);}};\n"
"})\n"
;
int web_api_install(web_script_t *s) {
    JSContext *ctx=s->ctx;
    JSValue f=JS_Eval(ctx,bootstrap,sizeof(bootstrap)-1,"web-api.js",JS_EVAL_TYPE_GLOBAL);
    if(JS_IsException(f))return -1;
    JSValue args[8]={JS_NewCFunction(ctx,now,"now",0),JS_NewCFunction(ctx,request,"request",5),JS_NewString(ctx,s->base?s->base:""),JS_NewCFunction(ctx,report,"report",2),JS_NewCFunction(ctx,parse_url,"parseURL",2),JS_NewCFunction(ctx,cancel_request,"cancelRequest",1),JS_NewCFunction(ctx,random_bytes,"randomBytes",1),JS_NewCFunction(ctx,digest_bytes,"digestBytes",2)};
    int valid=1;
    for(unsigned i=0;i<8;i++) if(JS_IsException(args[i])) valid=0;
    JSValue result=valid?JS_Call(ctx,f,JS_UNDEFINED,8,args):JS_EXCEPTION;
    JS_FreeValue(ctx,f);for(unsigned i=0;i<8;i++)JS_FreeValue(ctx,args[i]);
    if(JS_IsException(result))return -1;
    s->pump=JS_GetPropertyStr(ctx,result,"pump");s->dispatch=JS_GetPropertyStr(ctx,result,"dispatch");JS_FreeValue(ctx,result);
    if(!JS_IsFunction(ctx,s->pump)||!JS_IsFunction(ctx,s->dispatch)) {
        if(!JS_IsException(s->pump)&&!JS_IsException(s->dispatch))
            JS_ThrowTypeError(ctx,"web API bootstrap did not return callbacks");
        return -1;
    }
    return 0;
}
