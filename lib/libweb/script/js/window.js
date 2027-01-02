// The window: its frames, timers, address, history, navigator, screen,
// measuring of time, the observers, drag data and messages between pages.
class Window extends EventTarget{constructor(){illegal()}}
setPrototypeOf(Window.prototype,N.named(EventTarget.prototype));constants(Window,{TEMPORARY:0,PERSISTENT:1});
setPrototypeOf(G,Window.prototype);
// ---- other windows ----
const remotes=new Map,frameNumbers=new Map;
// A page of another origin: almost nothing of it can be touched.
function remoteWindow(id){
    let w=remotes.get(id);if(w)return w;
    const no=k=>{if(typeof k==='symbol'||k==='then')return undefined;fail('SecurityError',`A page from another origin can't be touched (${k})`)};
    const place=new Proxy({},{get:(t,k)=>k==='replace'?u=>{N.navigate(N.resolve(null,str(u)),id,true)}:no(k),set(t,k,v){if(k!=='href')no(k);N.navigate(N.resolve(null,str(v)),id,false);return true}});
    const t={postMessage(d,o,x){postTo(id,d,o,x)},close:noop,focus:noop,blur:noop,closed:false,get length(){return N.frameIds(id).length},opener:null,get location(){return place},get parent(){return windowFor(N.windowId(3,id))},get top(){return windowFor(N.windowId(2))}};t.self=t.window=t.frames=0;
    w=new Proxy(t,{get(t,k){if(k==='self'||k==='window'||k==='frames')return w;if(k in t)return t[k];if(typeof k==='string'&&/^\d+$/.test(k))return windowFor(N.frameIds(id)[+k]??0);if(typeof k==='string'&&k){const f=N.frameIds(id,k)[0];if(f)return windowFor(f)}return no(k)},set(t,k,v){if(k!=='location')no(k);N.navigate(N.resolve(null,str(v)),id,false);return true},getPrototypeOf:()=>null,ownKeys:()=>[],getOwnPropertyDescriptor:()=>undefined});
    remotes.set(id,w);return w;
}
const windowFor=id=>id?id===N.windowId(0)?G:N.windowOf(id)??remoteWindow(id):null,frameWindow=e=>windowFor(N.windowId(e));
H.window=windowFor;
// The one who asks is the page whose script runs, not the one whose function this is.
function postTo(id,d,o,x){let origin='/';if(typeof o==='string'){origin=o}else if(o&&!isArray(o)){x=o.transfer;origin=o.targetOrigin??'/'}origin=str(origin);if(origin!=='*'&&origin!=='/'){const u=N.split(N.resolve('about:blank#',origin)??'about:blank');if(!/^[a-z][a-z\d+.-]*:/i.test(origin)||!u)fail('SyntaxError',`'${origin}' is not an origin`);origin=u[ORIGIN]}const l=transferOf(x),c=clone(d,l),from=N.caller();N.task(()=>N.post(id,[c,l.filter(p=>tagOf(p)==='MessagePort')],origin,from))}
H.message=(d,origin,from)=>{let data;try{data=clone(d[0],[])}catch{data=d[0]}dispatch(G,new MessageEvent('message',{data,origin,source:windowFor(from),ports:[...d[1]]}),true)};
// ---- timers ----
const timer=(f,ms,a,again)=>N.timer(typeof f==='function'?f:str(f),num(ms),a.length?a:undefined,again),setTimeout=(f,ms=0,...a)=>timer(f,ms,a,false),setInterval=(f,ms=0,...a)=>timer(f,ms,a,true),clearTimeout=i=>{if(i!==undefined)N.clear(+i)},clearInterval=i=>{if(i!==undefined)N.clear(+i)};
let frames=new Map,frameId=0;
const requestAnimationFrame=f=>{if(typeof f!=='function')throw new TypeError('The argument is not a function');frames.set(++frameId,f);N.wantFrame();return frameId},cancelAnimationFrame=i=>{frames.delete(+i)};
H.frame=now=>{now=N.now();for(const a of [...running])a._tick();if(running.size)N.wantFrame();const f=frames;frames=new Map;const ids=[...f.keys()];for(const i of ids){const g=f.get(i);if(g)try{g.call(G,now)}catch(e){H.report(e)}}if(frames.size)N.wantFrame();for(const f of placed)f()};const placed=new Set;
const idle=new Map;
const requestIdleCallback=(f,o)=>{const end=N.now()+(o?.timeout??50),i=N.timer(()=>{const t=N.now();f({didTimeout:false,timeRemaining:()=>Math.max(0,t+Math.min(50,end-t>0?50:10)-N.now())})},1);return i},cancelIdleCallback=i=>N.clear(+i);
class TaskSignal extends AbortSignal{}class TaskController extends AbortController{}
class Scheduler{postTask(f,o){return new Promise((ok,no)=>{const s=o?.signal;if(s?.aborted)return no(s.reason);s?.addEventListener('abort',()=>no(s.reason),{once:true});N.timer(()=>{if(s?.aborted)return;try{ok(f())}catch(e){no(e)}},o?.delay??0)})}yield(){return new Promise(r=>later(r))}}
// ---- address and history ----
const go=(u,replace)=>{const t=N.resolve(null,str(u));if(t===null)fail('SyntaxError',`'${u}' is not a valid URL`);N.navigate(t,null,replace)};
class Location{
    constructor(k){if(k!==$key)illegal();const me=this;const p={};const part=n=>({get(){return new URL(info('url'))[n]},set(v){const u=new URL(info('url'));u[n]=v;go(u.href,false)}});
        for(const n of ['protocol','host','hostname','port','pathname','search','hash'])p[n]={...part(n),enumerable:true};p.href={get:()=>info('url'),set:v=>go(v,false),enumerable:true};p.origin={get:()=>info('origin'),enumerable:true};p.ancestorOrigins={get:()=>[],enumerable:true};
        p.assign={value:u=>go(u,false),enumerable:true};p.replace={value:u=>go(u,true),enumerable:true};p.reload={value:()=>N.reload(),enumerable:true};p.toString={value:()=>info('url'),enumerable:true};defineProperties(me,p)}
}
const location=new Location($key);
const states=new Map;let stateId=0,restoration='auto';
const stateOf=t=>{if(!t)return null;if(!states.has(t)){let v=null;try{v=JSON.parse(t)[1]}catch{}states.set(t,v??null)}return states.get(t)};
class History{
    constructor(k){if(k!==$key)illegal()}get length(){return info('history')}get state(){return stateOf(info('state'))}get scrollRestoration(){return restoration}set scrollRestoration(v){if(v==='auto'||v==='manual')restoration=v}
    go(n=0){n=num(n)|0;n?N.step(n):N.reload()}back(){N.step(-1)}forward(){N.step(1)}pushState(v,t,u){this.#put(v,u,false)}replaceState(v,t,u){this.#put(v,u,true)}
    #put(v,u,replace){const s=clone(v);let j;try{j=JSON.stringify(s,(k,x)=>typeof x==='bigint'?str(x):x)}catch{}const t=`[${++stateId}${Math.random().toString().slice(1)},${j??'null'}]`;let url=null;if(u!=null){url=N.resolve(null,str(u));if(url===null)fail('SecurityError','Not a valid URL')}if(url!==null&&!(info('origin')==='null'?url.split(/[?#]/)[0]===info('url').split(/[?#]/)[0]:N.split(url)?.[ORIGIN]===info('origin')))fail('SecurityError',`The address ${url} is of another origin`);states.set(t,s);N.pushState(t,url,replace)}
}
const history=new History($key);
// ---- what this computer and browser are ----
const only=(C,o)=>{def(C.prototype,o);const k=C.prototype;return create(k)};
class PluginArray{constructor(){illegal()}}class MimeTypeArray{constructor(){illegal()}}class Plugin{constructor(){illegal()}}class MimeType{constructor(){illegal()}}
const nothing=C=>{listLike(C.prototype);return only(C,{get length(){return 0},item(){return null},namedItem(){return null},refresh(){}})},plugins=nothing(PluginArray),mimeTypes=nothing(MimeTypeArray);
class Clipboard extends EventTarget{async writeText(t){if(!N.copy(str(t)))fail('NotAllowedError','The text can only be copied after a click')}async write(l){for(const i of l)if(i.types.includes('text/plain')){const b=await i.getType('text/plain');N.copy(await b.text());return}fail('NotAllowedError','Only text can be copied')}async readText(){fail('NotAllowedError','Pages can\'t read the clipboard')}async read(){fail('NotAllowedError','Pages can\'t read the clipboard')}}
class ClipboardItem{#d;constructor(d){this.#d=d}get types(){return Object.keys(this.#d)}async getType(t){const v=await this.#d[t];if(v===undefined)fail('NotFoundError','There is no such type');return v instanceof Blob?v:new Blob([v],{type:t})}static supports(t){return t==='text/plain'}}
class PermissionStatus extends EventTarget{constructor(k,n,s){if(k!==$key)illegal();super();defineProperties(this,{name:{value:n,enumerable:true},state:{value:s,enumerable:true}})}}handlers(PermissionStatus.prototype,'change');
class Permissions{async query(d){const n=str(d?.name);if(!/^(geolocation|notifications|push|midi|camera|microphone|clipboard-read|clipboard-write|persistent-storage|background-sync|accelerometer|gyroscope|magnetometer|screen-wake-lock|storage-access|local-fonts|window-management|payment-handler|idle-detection|display-capture|nfc)$/.test(n))throw new TypeError(`The permission '${n}' is not known`);return new PermissionStatus($key,n,n==='clipboard-write'?'granted':'denied')}}
class GeolocationPositionError{get code(){return 1}get message(){return 'The position of this computer is not known'}}constants(GeolocationPositionError,{PERMISSION_DENIED:1,POSITION_UNAVAILABLE:2,TIMEOUT:3});
class Geolocation{getCurrentPosition(ok,no){if(typeof no==='function')later(()=>no(new GeolocationPositionError))}watchPosition(ok,no){this.getCurrentPosition(ok,no);return 1}clearWatch(){}}
class MediaDevices extends EventTarget{async enumerateDevices(){return []}async getUserMedia(){fail('NotFoundError','There is no camera or microphone for pages')}async getDisplayMedia(){fail('NotAllowedError','Pages can\'t see the screen')}getSupportedConstraints(){return {}}}handlers(MediaDevices.prototype,'devicechange');
class StorageManager{async estimate(){return {quota:10485760,usage:0}}async persist(){return false}async persisted(){return false}}
class Lock{}class LockManager{#held=new Map;request(n,o,f){if(typeof o==='function'){f=o;o={}}n=str(n);const q=this.#held.get(n);if(o.ifAvailable&&q)return Promise.resolve(f(null));const p=(q??Promise.resolve()).then(()=>{const l=new Lock;defineProperties(l,{name:{value:n},mode:{value:o.mode??'exclusive'}});return f(l)}),end=p.then(noop,noop);this.#held.set(n,end);end.then(()=>{if(this.#held.get(n)===end)this.#held.delete(n)});return p}async query(){return {held:[...this.#held.keys()].map(name=>({name,mode:'exclusive'})),pending:[]}}}
class UserActivation{get hasBeenActive(){return info('activated')}get isActive(){return info('activated')}}
class Navigator{constructor(){illegal()}}
const navigator=only(Navigator,{get userAgent(){return info('agent')},get appVersion(){return info('agent').replace(/^Mozilla\//,'')},get appName(){return 'Netscape'},get appCodeName(){return 'Mozilla'},get product(){return 'Gecko'},get productSub(){return '20030107'},get vendor(){return ''},get vendorSub(){return ''},get platform(){return 'MyOS x86_64'},get oscpu(){return undefined},
    get language(){return info('languages').split(',')[0].split(';')[0].trim()},get languages(){return languages??=Object.freeze(info('languages').split(',').map(t=>t.split(';')[0].trim()))},get onLine(){return true},get cookieEnabled(){return !info('opaque')},get hardwareConcurrency(){return info('processors')},get deviceMemory(){return info('memory')},get maxTouchPoints(){return 0},get webdriver(){return false},get doNotTrack(){return null},get globalPrivacyControl(){return false},get pdfViewerEnabled(){return false},get plugins(){return plugins},get mimeTypes(){return mimeTypes},
    get clipboard(){return info('secure')?gadgets.clipboard:undefined},get permissions(){return gadgets.permissions},get geolocation(){return gadgets.geolocation},get mediaDevices(){return info('secure')?gadgets.mediaDevices:undefined},get storage(){return info('secure')?gadgets.storage:undefined},get locks(){return info('secure')?gadgets.locks:undefined},get userActivation(){return gadgets.activation},
    javaEnabled(){return false},getGamepads(){return []},vibrate(){return false},sendBeacon(u,d){const t=N.resolve(null,str(u));if(!t||!/^https?:/.test(t))throw new TypeError('Not a valid URL');const [b,type]=packed(d);return N.beacon(t,type?`content-type: ${type}\n`:'',b??new Uint8Array)},registerProtocolHandler(s,u){protocolArgs(s,u)},unregisterProtocolHandler(s,u){protocolArgs(s,u)}});
let languages;const gadgets={clipboard:new Clipboard,permissions:new Permissions,geolocation:new Geolocation,mediaDevices:new MediaDevices,storage:new StorageManager,locks:new LockManager,activation:new UserActivation};
{const d=Object.getOwnPropertyDescriptor(Navigator.prototype,'oscpu');if(d)delete Navigator.prototype.oscpu}
class ScreenOrientation extends EventTarget{get type(){const s=info('screen');return s[4]>=s[5]?'landscape-primary':'portrait-primary'}get angle(){return 0}async lock(){fail('NotSupportedError','The screen does not turn')}unlock(){}}handlers(ScreenOrientation.prototype,'change');
class Screen extends EventTarget{#o=new ScreenOrientation;get width(){return info('screen')[4]}get height(){return info('screen')[5]}get availWidth(){return info('screen')[6]}get availHeight(){return info('screen')[7]}get availLeft(){return 0}get availTop(){return 0}get colorDepth(){return 24}get pixelDepth(){return 24}get orientation(){return this.#o}get isExtended(){return false}}
const screen=new Screen;
class VisualViewport extends EventTarget{get width(){return info('width')}get height(){return info('height')}get scale(){return 1}get offsetLeft(){return 0}get offsetTop(){return 0}get pageLeft(){return info('scrollX')}get pageTop(){return info('scrollY')}}handlers(VisualViewport.prototype,'resize scroll scrollend');
const visualViewport=new VisualViewport;
class BarProp{get visible(){return true}}
// ---- measuring of time ----
class PerformanceEntry{#e;constructor(k,e){if(k!==$key)illegal();this.#e=e}get name(){return this.#e.name}get entryType(){return this.#e.type}get startTime(){return this.#e.start}get duration(){return this.#e.length??0}get detail(){return this.#e.detail??null}toJSON(){const o={};for(const k in this)if(typeof this[k]!=='function')o[k]=this[k];return o}static _(e){return e.#e}}
const entryOf=PerformanceEntry._;delete PerformanceEntry._;
class PerformanceMark extends PerformanceEntry{constructor(n,o){super($key,{name:str(n),type:'mark',start:o?.startTime??N.now(),detail:o?.detail===undefined?null:clone(o.detail)})}}class PerformanceMeasure extends PerformanceEntry{}class PerformancePaintTiming extends PerformanceEntry{}
class PerformanceResourceTiming extends PerformanceEntry{}
for(const k of ['initiatorType','nextHopProtocol','workerStart','redirectStart','redirectEnd','fetchStart','domainLookupStart','domainLookupEnd','connectStart','connectEnd','secureConnectionStart','requestStart','responseStart','responseEnd','transferSize','encodedBodySize','decodedBodySize','responseStatus','renderBlockingStatus'])defineProperty(PerformanceResourceTiming.prototype,k,{get(){return entryOf(this)[k]??(/Type|Protocol|Status$/.test(k)&&k!=='responseStatus'?'':0)},enumerable:true,configurable:true});
class PerformanceNavigationTiming extends PerformanceResourceTiming{}
for(const k of ['domInteractive','domContentLoadedEventStart','domContentLoadedEventEnd','domComplete','loadEventStart','loadEventEnd','unloadEventStart','unloadEventEnd','redirectCount','activationStart','type'])defineProperty(PerformanceNavigationTiming.prototype,k,{get(){return entryOf(this).times[k]??(k==='type'?'navigate':0)},enumerable:true,configurable:true});
const origin_=Date.now()-N.now(),stamps={},pageEntry=new PerformanceNavigationTiming($key,{name:info('url'),type:'navigation',start:0,get length(){return stamps.loadEventEnd??0},times:stamps,initiatorType:'navigation',nextHopProtocol:'http/1.1',responseEnd:N.now(),responseStart:N.now(),responseStatus:info('status')});
let entries=[pageEntry];const watchers=new Set,addEntry=e=>{entries.push(e);if(entries.length>20000)entries.splice(1,5000);for(const w of watchers)w._take(e)};
class PerformanceTiming{}for(const k of ['navigationStart','unloadEventStart','unloadEventEnd','redirectStart','redirectEnd','fetchStart','domainLookupStart','domainLookupEnd','connectStart','connectEnd','secureConnectionStart','requestStart','responseStart','responseEnd','domLoading','domInteractive','domContentLoadedEventStart','domContentLoadedEventEnd','domComplete','loadEventStart','loadEventEnd'])defineProperty(PerformanceTiming.prototype,k,{get(){if(/^(unload|redirect|secure)/.test(k))return 0;const v=k in stamps?stamps[k]:/^(dom|load)/.test(k)&&k!=='domLoading'?-1:/^response|domLoading/.test(k)?pageEntry.responseEnd:0;return v<0?0:Math.round(origin_+v)},enumerable:true,configurable:true});
class PerformanceNavigation{get type(){return 0}get redirectCount(){return 0}}
const pick=(n,t)=>entries.filter(e=>(n===undefined||e.name===n)&&(t===undefined||e.entryType===t)).sort((a,b)=>a.startTime-b.startTime);
class Performance extends EventTarget{
    #t=new PerformanceTiming;#n=new PerformanceNavigation;constructor(k){if(k!==$key)illegal();super()}now(){return N.now()}get timeOrigin(){return origin_}get timing(){return this.#t}get navigation(){return this.#n}get memory(){return console.memory}toJSON(){return {timeOrigin:origin_,timing:{},navigation:{type:0,redirectCount:0}}}
    mark(n,o){const e=new PerformanceMark(n,o);addEntry(e);return e}
    measure(n,a,b){const at=v=>{if(typeof v==='number')return v;const e=entries.filter(e=>e.entryType==='mark'&&e.name===v).at(-1);if(e)return e.startTime;if(v in stamps)return stamps[v];if(v==='navigationStart')return 0;fail('SyntaxError',`There is no mark '${v}'`)},o=typeof a==='object'&&a?a:{start:a,end:b};let end=o.end!==undefined?at(o.end):o.start!==undefined&&o.duration!==undefined?at(o.start)+o.duration:N.now(),start=o.start!==undefined?at(o.start):o.duration!==undefined?end-o.duration:0;const e=new PerformanceMeasure($key,{name:str(n),type:'measure',start,length:end-start,detail:o.detail===undefined?null:clone(o.detail)});addEntry(e);return e}
    clearMarks(n){entries=entries.filter(e=>e.entryType!=='mark'||n!==undefined&&e.name!==n)}clearMeasures(n){entries=entries.filter(e=>e.entryType!=='measure'||n!==undefined&&e.name!==n)}clearResourceTimings(){entries=entries.filter(e=>e.entryType!=='resource')}setResourceTimingBufferSize(){}getEntries(){return pick()}getEntriesByType(t){return pick(undefined,str(t))}getEntriesByName(n,t){return pick(str(n),t)}
}
handlers(Performance.prototype,'resourcetimingbufferfull');
const performance=new Performance($key);
const entryTypes=Object.freeze(['mark','measure','navigation','paint','resource']);
class PerformanceObserverEntryList{#l;constructor(k,l){if(k!==$key)illegal();this.#l=l}getEntries(){return this.#l.slice()}getEntriesByType(t){return this.#l.filter(e=>e.entryType===t)}getEntriesByName(n,t){return this.#l.filter(e=>e.name===n&&(t===undefined||e.entryType===t))}}
class PerformanceObserver{#f;#t=new Set;#l=[];#on=false;constructor(f){this.#f=f}observe(o){const t=o?.entryTypes??[o?.type];for(const k of t)if(entryTypes.includes(k)){this.#t.add(k);if(o.buffered)for(const e of entries)if(e.entryType===k)this._take(e)}watchers.add(this)}disconnect(){watchers.delete(this);this.#t.clear();this.#l=[]}takeRecords(){const l=this.#l;this.#l=[];return l}_take(e){if(!this.#t.has(e.entryType))return;this.#l.push(e);if(this.#on)return;this.#on=true;later(()=>{this.#on=false;const l=this.takeRecords();if(l.length)this.#f.call(this,new PerformanceObserverEntryList($key,l),this,{})})}static get supportedEntryTypes(){return entryTypes}}
// ---- observers of size and place ----
const sizeWatch=new Set,placeWatch=new Set,watchPlaces=()=>N.wantObserve(sizeWatch.size+placeWatch.size>0);
class ResizeObserverSize{constructor(k,i,b){if(k!==$key)illegal();defineProperties(this,{inlineSize:{value:i,enumerable:true},blockSize:{value:b,enumerable:true}})}}
class ResizeObserverEntry{constructor(k,target,s){if(k!==$key)illegal();const r=window_.devicePixelRatio,z=(a,b)=>Object.freeze([new ResizeObserverSize($key,a,b)]);const o={target,contentRect:new DOMRectReadOnly(s[4],s[5],s[0],s[1]),contentBoxSize:z(s[0],s[1]),borderBoxSize:z(s[2],s[3]),devicePixelContentBoxSize:z(Math.round(s[0]*r),Math.round(s[1]*r))};for(const k in o)defineProperty(this,k,{value:o[k],enumerable:true})}}
const window_=G,depthOf=e=>{let d=0;while((e=e.parentNode??e.host))d++;return d};
class ResizeObserver{
    #f;#t=new Map;constructor(f){if(typeof f!=='function')throw new TypeError('The argument is not a function');this.#f=f}observe(e,o){if(!(e instanceof Element))throw new TypeError('The argument is not an element');this.#t.set(e,{box:o?.box==='border-box'?2:0,w:0,h:0,fresh:true});sizeWatch.add(this);watchPlaces()}unobserve(e){this.#t.delete(e);if(!this.#t.size)this.disconnect()}disconnect(){this.#t.clear();sizeWatch.delete(this);watchPlaces()}
    _look(depth){const l=[];let least=Infinity;for(const [e,k] of this.#t){const s=N.size(e);if(s[k.box]===k.w&&s[k.box+1]===k.h)continue;const d=depthOf(e);if(d<=depth)continue;k.w=s[k.box];k.h=s[k.box+1];k.fresh=false;least=Math.min(least,d);l.push(new ResizeObserverEntry($key,e,s))}return l.length?[this,l,least]:null}_call(l){this.#f.call(this,l,this)}
}
class IntersectionObserverEntry{constructor(k,o){if(k!==$key)illegal();for(const n in o)defineProperty(this,n,{value:o[n],enumerable:true})}}
class IntersectionObserver{
    #f;#r;#m;#e;#t=new Map;#l=[];
    constructor(f,o){if(typeof f!=='function')throw new TypeError('The first argument is not a function');this.#f=f;this.#r=o?.root??null;const m=str(o?.rootMargin??'0px').trim().split(/\s+/).map(t=>{const x=/^(-?[\d.]+)(px|%)$/.exec(t)??(/^-?0$/.test(t)?[0,0,'px']:null);if(!x)fail('SyntaxError','rootMargin is in pixels or percent');return [+x[1],x[2]]});this.#m=[m[0],m[1]??m[0],m[2]??m[0],m[3]??m[1]??m[0]];const t=o?.threshold??0;this.#e=(isArray(t)?t.length?[...t].map(Number):[0]:[+t]).sort((a,b)=>a-b);if(this.#e.some(x=>!(x>=0&&x<=1)))throw new RangeError('threshold is between 0 and 1')}
    get root(){return this.#r}get rootMargin(){return this.#m.map(m=>m[0]+m[1]).join(' ')}get scrollMargin(){return '0px 0px 0px 0px'}get thresholds(){return this.#e.slice()}observe(e){if(!(e instanceof Element))throw new TypeError('The argument is not an element');if(this.#t.has(e))return;this.#t.set(e,-1);placeWatch.add(this);watchPlaces()}unobserve(e){this.#t.delete(e);if(!this.#t.size){placeWatch.delete(this);watchPlaces()}}disconnect(){this.#t.clear();this.#l=[];placeWatch.delete(this);watchPlaces()}takeRecords(){const l=this.#l;this.#l=[];return l}
    _look(){const m=this.#m.flatMap(x=>[x[0],x[1]==='%'?1:0]),r=this.#r?.nodeType===9?null:this.#r;
        for(const [e,was] of this.#t){const v=N.seen(e,r,...m),touch=!!v[12],area=v[2]*v[3],seen=v[6]*v[7],ratio=touch?area?Math.min(1,seen/area):1:0;let step=0;if(touch){step=this.#e.findIndex(t=>t>ratio);if(step<0)step=this.#e.length;step=step===0?0.5:step}if(step===was)continue;this.#t.set(e,step);
            this.#l.push(new IntersectionObserverEntry($key,{time:N.now(),target:e,isIntersecting:step>=1,isVisible:false,intersectionRatio:ratio,boundingClientRect:new DOMRectReadOnly(v[0],v[1],v[2],v[3]),intersectionRect:new DOMRectReadOnly(v[4],v[5],v[6],v[7]),rootBounds:new DOMRectReadOnly(v[8],v[9],v[10],v[11])}))}
        if(this.#l.length)later(()=>{const l=this.takeRecords();if(l.length)this.#f.call(this,l,this)})}
}
H.observe=()=>{
    for(let depth=-1,i=0;i<20;i++){const l=[];let least=Infinity;for(const o of [...sizeWatch]){const r=o._look(depth);if(r){l.push(r);least=Math.min(least,r[2])}}if(!l.length)break;depth=least;for(const [o,e] of l)try{o._call(e)}catch(x){H.report(x)}}
    for(const o of [...placeWatch])o._look();if(!stamps.painted&&D.body&&N.info('painted')){stamps.painted=N.now();for(const n of ['first-paint','first-contentful-paint'])addEntry(new PerformancePaintTiming($key,{name:n,type:'paint',start:stamps.painted}))}
};
const matchMedia=q=>{need([q],1,'matchMedia');return new MediaQueryList($key,N.mediaText(str(q)))};
// ---- dragged and copied data ----
class DataTransferItem{#k;#d;constructor(k,t,d){if(k!==$key)illegal();this.#k=t;this.#d=d}get kind(){return this.#d instanceof Blob?'file':'string'}get type(){return this.#k}getAsString(f){if(f&&this.kind==='string')later(f,this.#d)}getAsFile(){return this.kind==='file'?this.#d:null}webkitGetAsEntry(){return null}}
class DataTransferItemList{#m;constructor(k,m){if(k!==$key)illegal();this.#m=m}get length(){return this.#m.size}add(d,t){t=d instanceof Blob?d.type:str(t).toLowerCase();this.#m.set(t,d);return new DataTransferItem($key,t,d)}remove(i){const k=[...this.#m.keys()][i];if(k!==undefined)this.#m.delete(k)}clear(){this.#m.clear()}item(i){const p=[...this.#m][i];return p&&new DataTransferItem($key,p[0],p[1])}}
indexed(DataTransferItemList.prototype,function(i){return this.item(i)});hide(DataTransferItemList.prototype,{[Symbol.iterator]:Array.prototype.values});
const plainType=t=>{t=str(t).toLowerCase();return t==='text'?'text/plain':t==='url'?'text/uri-list':t};
class DataTransfer{#m=new Map;#i=new DataTransferItemList($key,this.#m);constructor(){this.dropEffect='none';this.effectAllowed='none'}get items(){return this.#i}get types(){return [...this.#m].map(([k,v])=>v instanceof Blob?'Files':k)}get files(){return new FileList($key,[...this.#m.values()].filter(v=>v instanceof Blob))}getData(t){const v=this.#m.get(plainType(t));return typeof v==='string'?v:''}setData(t,v){this.#m.set(plainType(t),str(v))}clearData(t){t===undefined?this.#m.clear():this.#m.delete(plainType(t))}setDragImage(){}}
// ---- the page lives ----
const dialogClosed=(d,v)=>{N.top(d,0);if(v!=null)dialogs.set(d,v);before_.get(d)?.focus?.();before_.delete(d);later(()=>dispatch(d,new Event('close'),true))};
const named_=H.named;H.named=(t,type,a,b,c)=>type==='-close'?(dialogClosed(t,a),false):type==='-paste'||type==='-copy'||type==='-cut'?clipboardEvent(t,type.slice(1),a):named_(t,type,a,b,c);
function clipboardEvent(t,type,text){const d=new DataTransfer;if(type==='paste')d.setData('text/plain',text??'');const e=new eventKinds.ClipboardEvent(type,{bubbles:true,cancelable:true,composed:true,clipboardData:d}),stop=!dispatch(t??D.body??D,e,true);if(stop&&type!=='paste'&&d.types.length)N.copy(d.getData('text'));return stop}
const ready=()=>dispatch(D,new Event('readystatechange'),true);
internal['-interactive']=()=>{stamps.domInteractive=N.now();ready()};
internal['-content']=()=>{stamps.domContentLoadedEventStart=N.now();dispatch(D,new Event('DOMContentLoaded',{bubbles:true}),true);stamps.domContentLoadedEventEnd=N.now()};
internal['-complete']=()=>{stamps.domComplete=stamps.loadEventStart=N.now();ready();later(()=>{stamps.loadEventEnd=N.now();addEntryOnce()})};
const addEntryOnce=()=>{for(const w of watchers)w._take(pageEntry)};
internal['-visible']=()=>{dispatch(D,new Event('visibilitychange',{bubbles:true}),true)};
// ---- the members of the window ----
D=info('document');selection=new Selection($key);
const replaced=(o)=>{const d=getOwnPropertyDescriptors(o);for(const k in d)defineProperty(G,k,{get:d[k].get,set(v){defineProperty(G,k,{value:v,writable:true,enumerable:true,configurable:true})},enumerable:true,configurable:true})};
for(const k of ['window','document','location','top'])defineProperty(G,k,{get:k==='window'?()=>G:k==='document'?()=>D:k==='top'?()=>windowFor(N.windowId(2)):()=>location,set:k==='location'?v=>go(v,false):undefined,enumerable:true,configurable:!!N.scope()});
const bar=new BarProp;let name_=null,opener=null;
replaced({get self(){return G},get frames(){return G},get parent(){return windowFor(N.windowId(1))},get length(){return N.frameIds().length},get innerWidth(){return Math.round(info('width'))},get innerHeight(){return Math.round(info('height'))},get outerWidth(){return info('screen')[2]},get outerHeight(){return info('screen')[3]},get screenX(){return info('screen')[0]},get screenY(){return info('screen')[1]},get screenLeft(){return info('screen')[0]},get screenTop(){return info('screen')[1]},
    get scrollX(){return info('scrollX')},get scrollY(){return info('scrollY')},get pageXOffset(){return info('scrollX')},get pageYOffset(){return info('scrollY')},get devicePixelRatio(){return info('scale')},get screen(){return screen},get visualViewport(){return visualViewport},get performance(){return performance},get origin(){return info('origin')},get locationbar(){return bar},get menubar(){return bar},get personalbar(){return bar},get scrollbars(){return bar},get statusbar(){return bar},get toolbar(){return bar},get external(){return external_},get scheduler(){return scheduler},get opener(){return opener}});
// Nothing here starts for a mailto: link, but the arguments are checked like everywhere.
const protocolArgs=(s,u)=>{
    if(u===undefined)throw new TypeError('2 arguments required');
    s=str(s).toLowerCase();u=str(u);if(!/^(web\+[a-z]+|bitcoin|cabal|dat|did|doi|dweb|ethereum|ftp|ftps|geo|hyper|im|ipfs|ipns|irc|ircs|magnet|mailto|matrix|mms|news|nntp|openpgp4fpr|sftp|sip|sms|smsto|ssb|ssh|tel|urn|webcal|wtai|xmpp)$/.test(s))fail('SecurityError',`The scheme '${s}' is not allowed`);
    const t=N.resolve(null,u);if(!u.includes('%s')||t===null)fail('SyntaxError','The address has no %s or is not valid');if(new URL(t).origin!==info('origin'))fail('SecurityError','The address is of another site');
};
// There is no place for notifications in the system yet, so every page is refused.
class Notification extends EventTarget{
    #a;constructor(title,o={}){if(title===undefined)throw new TypeError("Failed to construct 'Notification': 1 argument required, but only 0 present.");super();this.#a={title:str(title),body:str(o?.body??''),tag:str(o?.tag??''),icon:str(o?.icon??''),badge:str(o?.badge??''),lang:str(o?.lang??''),dir:o?.dir??'auto',data:o?.data??null,silent:o?.silent??null,requireInteraction:!!o?.requireInteraction};setTimeout(()=>this.dispatchEvent(new Event('error')),0)}
    static{for(const k of ['title','body','tag','icon','badge','lang','dir','data','silent','requireInteraction'])defineProperty(this.prototype,k,{get(){return this.#a[k]},enumerable:true,configurable:true})}
    static get permission(){return 'denied'}static get maxActions(){return 2}static async requestPermission(f){if(typeof f==='function')f('denied');return 'denied'}close(){}
}
def(Navigator.prototype,{get mediaSession(){return mediaSession},get mediaCapabilities(){return mediaCapabilities}});
handlers(Notification.prototype,'click show error close');if(info('secure'))expose({Notification});
class External{AddSearchProvider(){}IsSearchProviderInstalled(){}}const external_=new External,scheduler=new Scheduler;
def(G,{get navigator(){return navigator},get clientInformation(){return navigator},get history(){return history},get customElements(){return customElements},get crypto(){return crypto},get isSecureContext(){return info('secure')},get crossOriginIsolated(){return false},get closed(){return false},get frameElement(){return N.frameElement()},get name(){return name_??=N.windowName()},set name(v){name_=str(v);N.windowName(name_)},get status(){return ''},set status(v){},
    setTimeout,setInterval,clearTimeout,clearInterval,requestAnimationFrame,cancelAnimationFrame,webkitRequestAnimationFrame(f){return requestAnimationFrame(f)},webkitCancelAnimationFrame(i){cancelAnimationFrame(i)},requestIdleCallback,cancelIdleCallback,queueMicrotask(f){if(typeof f!=='function')throw new TypeError('The argument is not a function');queue(()=>{try{f()}catch(e){H.report(e)}})},structuredClone,atob,btoa,fetch,matchMedia,getComputedStyle,getSelection(){return selection},reportError(e){H.report(e)},
    alert(t=''){N.dialog(0,str(t))},confirm(t=''){return N.dialog(1,str(t))},prompt(t='',d=''){return N.dialog(2,str(t),str(d))},print(){N.print()},stop(){},focus(){},blur(){},close(){N.closeTab()},moveTo(){},moveBy(){},resizeTo(){},resizeBy(){},captureEvents(){},releaseEvents(){},postMessage(d,o,x){postTo(N.windowId(0),d,o,x)},
    open(u='',t='_blank'){const url=u===''?'about:blank':N.resolve(null,str(u));if(url===null)fail('SyntaxError',`'${u}' is not a valid URL`);t=str(t);if(/^_(self|parent|top)$/i.test(t)||t!==''&&N.targetOf(t)){N.navigate(url,t,false);return windowFor(N.targetOf(t))}if(url!=='about:blank')N.openTab(url);return null},
    scrollTo(...a){const [x,y]=scrollArgs(a);N.scrollTo(D,x,y)},scroll(...a){G.scrollTo(...a)},scrollBy(...a){const [x,y]=scrollArgs(a,0,0);N.scrollTo(D,info('scrollX')+x,info('scrollY')+y)},find(t,exact,back,wrap){return N.find(String(t??''),(back?1:0)|(wrap?0:2)|(exact?4:0))}});
handlers(G,onAll+' '+onWindow+' pagereveal pageswap appinstalled beforeinstallprompt devicemotion deviceorientation deviceorientationabsolute gamepadconnected gamepaddisconnected');
// window[0]: the frames by their number
{const frame=i=>{const l=N.frameIds();return i<l.length?windowFor(l[i]):undefined};setPrototypeOf(EventTarget.prototype,Object.prototype);for(let i=0;i<32;i++)defineProperty(Window.prototype,i,{get(){return frame(i)},set(v){defineProperty(G,i,{value:v,writable:true,enumerable:true,configurable:true})},enumerable:false,configurable:true})}
defineProperty(G,Symbol.toStringTag,{value:'Window',configurable:true});
expose({Window,Location,History,Navigator,PluginArray,MimeTypeArray,Plugin,MimeType,Clipboard,ClipboardItem,PermissionStatus,Permissions,Geolocation,GeolocationPositionError,MediaDevices,StorageManager,Lock,LockManager,UserActivation,ScreenOrientation,Screen,VisualViewport,BarProp,External,Scheduler,TaskSignal,TaskController,Performance,PerformanceEntry,PerformanceMark,PerformanceMeasure,PerformancePaintTiming,PerformanceResourceTiming,PerformanceNavigationTiming,PerformanceTiming,PerformanceNavigation,PerformanceObserver,PerformanceObserverEntryList,ResizeObserver,ResizeObserverEntry,ResizeObserverSize,IntersectionObserver,IntersectionObserverEntry,DataTransfer,DataTransferItem,DataTransferItemList});
