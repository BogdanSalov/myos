// The ground of the Web API: helpers, errors, events, abort signals, the
// console. N: functions in C (core.h), G: the global object, H: what C calls.
const natives=new Set(Reflect.ownKeys(G)),H={},$=Symbol('listeners'),noop=()=>{},{defineProperty,defineProperties,getOwnPropertyDescriptors,setPrototypeOf,getPrototypeOf,create}=Object,isArray=Array.isArray,own=Reflect.ownKeys;
const illegal=()=>{throw new TypeError('Illegal constructor')};
// Members of an interface are enumerable, unlike methods of a class.
function def(to,...parts){for(const p of parts){const d=getOwnPropertyDescriptors(p);for(const k of own(d)){if(k==='constructor')continue;d[k].enumerable=typeof k==='string';d[k].configurable=true;defineProperty(to,k,d[k])}}return to}
function hide(to,part){const d=getOwnPropertyDescriptors(part);for(const k of own(d)){d[k].enumerable=false;defineProperty(to,k,d[k])}return to}
// Puts classes on the window: their members become enumerable, the tag is set.
function expose(list){
    for(const n in list){const C=list[n];defineProperty(G,n,{value:C,writable:true,configurable:true});if(typeof C!=='function'||!C.prototype)continue;
        const p=C.prototype;for(const k of own(p))if(typeof k==='string'&&k!=='constructor'&&!/-|^Webkit/.test(k)){const d=Object.getOwnPropertyDescriptor(p,k);if(!d.enumerable){d.enumerable=true;defineProperty(p,k,d)}}
        if(!Object.hasOwn(p,Symbol.toStringTag))defineProperty(p,Symbol.toStringTag,{value:n,configurable:true});
    }
}
function constants(C,o){for(const t of [C,C.prototype])for(const k in o)defineProperty(t,k,{value:o[k],enumerable:true})}
// obj[3] for lists: the end of the prototype chain answers numbers.
const indexed=(p,get)=>setPrototypeOf(p,new Proxy(Object.prototype,{get(t,k,r){if(typeof k==='string'&&k>='0'&&k<=':'&&`${+k}`===k)return get.call(r,+k);return Reflect.get(t,k,r)},has(t,k){return k in t}}));
const listLike=p=>hide(p,{[Symbol.iterator]:Array.prototype.values,entries:Array.prototype.entries,keys:Array.prototype.keys,values:Array.prototype.values,forEach(f,t){for(let i=0;i<this.length;i++)f.call(t,this[i],i,this)}});
const str=v=>`${v}`,num=(v,d=0)=>{v=+v;return v===v&&v-v===0?v:d},need=(a,n,name)=>{if(a.length<n)throw new TypeError(`${name} needs ${n} argument${n>1?'s':''}, got ${a.length}`)};
const bytesOf=v=>v instanceof ArrayBuffer||G.SharedArrayBuffer&&v instanceof SharedArrayBuffer?new Uint8Array(v):ArrayBuffer.isView(v)?new Uint8Array(v.buffer,v.byteOffset,v.byteLength):null;
const info=N.info;

const codes={IndexSizeError:1,HierarchyRequestError:3,WrongDocumentError:4,InvalidCharacterError:5,NoModificationAllowedError:7,NotFoundError:8,NotSupportedError:9,InUseAttributeError:10,InvalidStateError:11,SyntaxError:12,InvalidModificationError:13,NamespaceError:14,InvalidAccessError:15,TypeMismatchError:17,SecurityError:18,NetworkError:19,AbortError:20,URLMismatchError:21,QuotaExceededError:22,TimeoutError:23,InvalidNodeTypeError:24,DataCloneError:25};
class DOMException{
    #m;#n;
    constructor(message='',name='Error'){this.#m=str(message);this.#n=str(typeof name==='object'&&name?name.name??'Error':name);defineProperty(this,'stack',{value:(new Error).stack?.split('\n').slice(1).join('\n'),writable:true,configurable:true})}
    get message(){return this.#m}get name(){return this.#n}get code(){return codes[this.#n]??0}
}
setPrototypeOf(DOMException.prototype,Error.prototype);
{const c={INDEX_SIZE_ERR:1,DOMSTRING_SIZE_ERR:2,HIERARCHY_REQUEST_ERR:3,WRONG_DOCUMENT_ERR:4,INVALID_CHARACTER_ERR:5,NO_DATA_ALLOWED_ERR:6,NO_MODIFICATION_ALLOWED_ERR:7,NOT_FOUND_ERR:8,NOT_SUPPORTED_ERR:9,INUSE_ATTRIBUTE_ERR:10,INVALID_STATE_ERR:11,SYNTAX_ERR:12,INVALID_MODIFICATION_ERR:13,NAMESPACE_ERR:14,INVALID_ACCESS_ERR:15,VALIDATION_ERR:16,TYPE_MISMATCH_ERR:17,SECURITY_ERR:18,NETWORK_ERR:19,ABORT_ERR:20,URL_MISMATCH_ERR:21,QUOTA_EXCEEDED_ERR:22,TIMEOUT_ERR:23,INVALID_NODE_TYPE_ERR:24,DATA_CLONE_ERR:25};constants(DOMException,c)}
const fail=(name,message)=>{throw new DOMException(message,name)};
H.dom_error=(m,n)=>new DOMException(m,n);

// ---- events ----
let es; // the inside of an event
class Event{
    #s;
    static{es=e=>e.#s}
    constructor(type,init){need(arguments,1,'Event');init??={};this.#s={type:str(type),bubbles:!!init.bubbles,cancelable:!!init.cancelable,composed:!!init.composed,target:null,current:null,phase:0,stop:0,prevented:false,passive:false,trusted:false,busy:false,time:N.now(),path:null}}
    get type(){return this.#s.type}get target(){return this.#s.target}get srcElement(){return this.#s.target}get currentTarget(){return this.#s.current}get eventPhase(){return this.#s.phase}
    get bubbles(){return this.#s.bubbles}get cancelable(){return this.#s.cancelable}get composed(){return this.#s.composed}get defaultPrevented(){return this.#s.prevented}get isTrusted(){return this.#s.trusted}get timeStamp(){return this.#s.time}
    get returnValue(){return !this.#s.prevented}set returnValue(v){if(!v)this.preventDefault()}get cancelBubble(){return this.#s.stop>0}set cancelBubble(v){if(v)this.stopPropagation()}
    preventDefault(){const s=this.#s;if(s.cancelable&&!s.passive)s.prevented=true}
    stopPropagation(){if(!this.#s.stop)this.#s.stop=1}stopImmediatePropagation(){this.#s.stop=2}
    composedPath(){const s=this.#s,c=s.current;if(!s.busy)return [];if(!s.path)return [c];if(!s.full){const t=s.first;if(t.nodeType){const l=N.path(t,s.composed,true);s.full=[];for(let i=0;i<l.length;i+=2)s.full.push(l[i]);if(s.full.at(-1)===D&&s.type!=='load')s.full.push(G)}else s.full=s.path.filter((_,i)=>!(i&1))}return s.full.slice()}
    initEvent(type,b=false,c=false){const s=this.#s;if(s.busy)return;s.type=str(type);s.bubbles=!!b;s.cancelable=!!c;s.stop=0;s.prevented=false}
}
constants(Event,{NONE:0,CAPTURING_PHASE:1,AT_TARGET:2,BUBBLING_PHASE:3});
const eventKinds={Event};
// A kind of event whose members only come from its dictionary.
function eventKind(name,Base,fields,more){
    const C={[name]:class extends Base{constructor(type,init){super(type,init);init??={};const s=es(this);for(const k in fields){const v=init[k],d=fields[k];s[k]=v===undefined?d:typeof d==='number'?+v:typeof d==='boolean'?!!v:typeof d==='string'?str(v):v}}}}[name];
    for(const k in fields)defineProperty(C.prototype,k,{get(){return es(this)[k]},enumerable:true,configurable:true});
    if(more)def(C.prototype,more);
    return eventKinds[name]=C;
}
const CustomEvent=eventKind('CustomEvent',Event,{detail:null},{initCustomEvent(t,b,c,d){this.initEvent(t,b,c);es(this).detail=d}});
const UIEvent=eventKind('UIEvent',Event,{view:null,detail:0,sourceCapabilities:null},{get which(){const s=es(this);return s.which??s.keyCode??0},initUIEvent(t,b,c,v,d){this.initEvent(t,b,c);es(this).detail=d}});
const mods={ctrlKey:false,shiftKey:false,altKey:false,metaKey:false,modifierAltGraph:false,modifierCapsLock:false,modifierNumLock:false};
const getModifierState=function(k){const s=es(this);return !!({Control:s.ctrlKey,Shift:s.shiftKey,Alt:s.altKey,Meta:s.metaKey}[k])};
const MouseEvent=eventKind('MouseEvent',UIEvent,{screenX:0,screenY:0,clientX:0,clientY:0,ctrlKey:false,shiftKey:false,altKey:false,metaKey:false,button:0,buttons:0,relatedTarget:null,movementX:0,movementY:0},{
    get x(){return es(this).clientX}, get y(){return es(this).clientY}, get pageX(){return es(this).clientX+info('scrollX')}, get pageY(){return es(this).clientY+info('scrollY')},
    get offsetX(){return offsetIn(this)[0]}, get offsetY(){return offsetIn(this)[1]}, get layerX(){return this.pageX}, get layerY(){return this.pageY}, get which(){return es(this).button+1}, get fromElement(){return es(this).relatedTarget}, get toElement(){return es(this).target}, getModifierState,
    initMouseEvent(t,b,c,v,d,sx,sy,cx,cy,ct,a,sh,m,bt,r){this.initEvent(t,b,c);Object.assign(es(this),{detail:d,screenX:sx,screenY:sy,clientX:cx,clientY:cy,ctrlKey:ct,altKey:a,shiftKey:sh,metaKey:m,button:bt,relatedTarget:r})}});
const offsetIn=e=>{const s=es(e),t=s.target;if(!t?.nodeType||t.nodeType!==1)return [s.clientX+info('scrollX'),s.clientY+info('scrollY')];const r=N.rect(t);return [s.clientX-r[0]-t.clientLeft,s.clientY-r[1]-t.clientTop]};
const PointerEvent=eventKind('PointerEvent',MouseEvent,{pointerId:0,width:1,height:1,pressure:0,tangentialPressure:0,tiltX:0,tiltY:0,twist:0,altitudeAngle:Math.PI/2,azimuthAngle:0,pointerType:'',isPrimary:false},{getCoalescedEvents(){return []},getPredictedEvents(){return []}});
const WheelEvent=eventKind('WheelEvent',MouseEvent,{deltaX:0,deltaY:0,deltaZ:0,deltaMode:0},{get wheelDelta(){return -es(this).deltaY*1.2||-es(this).deltaX*1.2},get wheelDeltaY(){return -es(this).deltaY*1.2},get wheelDeltaX(){return -es(this).deltaX*1.2}});
constants(WheelEvent,{DOM_DELTA_PIXEL:0,DOM_DELTA_LINE:1,DOM_DELTA_PAGE:2});
const DragEvent=eventKind('DragEvent',MouseEvent,{dataTransfer:null});
const keyCodes={Backspace:8,Tab:9,Enter:13,Shift:16,Control:17,Alt:18,Pause:19,CapsLock:20,Escape:27,' ':32,PageUp:33,PageDown:34,End:35,Home:36,ArrowLeft:37,ArrowUp:38,ArrowRight:39,ArrowDown:40,PrintScreen:44,Insert:45,Delete:46,Meta:91,ContextMenu:93,';':186,'=':187,',':188,'-':189,'.':190,'/':191,'`':192,'[':219,'\\':220,']':221,"'":222};
for(let i=1;i<13;i++)keyCodes['F'+i]=111+i;
const keyCode=(key,code)=>{if(/^(Key|Digit)/.test(code))return code.charCodeAt(code.length-1);if(/^Numpad\d$/.test(code))return 96+ +code[6];return keyCodes[key]??(key?.length===1?key.toUpperCase().charCodeAt(0):0)};
const KeyboardEvent=eventKind('KeyboardEvent',UIEvent,{key:'',code:'',location:0,ctrlKey:false,shiftKey:false,altKey:false,metaKey:false,repeat:false,isComposing:false,charCode:0,keyCode:0},{getModifierState,get which(){const s=es(this);return s.charCode||s.keyCode}});
constants(KeyboardEvent,{DOM_KEY_LOCATION_STANDARD:0,DOM_KEY_LOCATION_LEFT:1,DOM_KEY_LOCATION_RIGHT:2,DOM_KEY_LOCATION_NUMPAD:3});
const FocusEvent=eventKind('FocusEvent',UIEvent,{relatedTarget:null}),InputEvent=eventKind('InputEvent',UIEvent,{data:null,isComposing:false,inputType:'',dataTransfer:null},{getTargetRanges(){return []}}),CompositionEvent=eventKind('CompositionEvent',UIEvent,{data:''}),SubmitEvent=eventKind('SubmitEvent',Event,{submitter:null});
const TouchEvent=eventKind('TouchEvent',UIEvent,{touches:[],targetTouches:[],changedTouches:[],ctrlKey:false,shiftKey:false,altKey:false,metaKey:false});
const ErrorEvent=eventKind('ErrorEvent',Event,{message:'',filename:'',lineno:0,colno:0,error:undefined}),PromiseRejectionEvent=eventKind('PromiseRejectionEvent',Event,{promise:null,reason:undefined}),ProgressEvent=eventKind('ProgressEvent',Event,{lengthComputable:false,loaded:0,total:0});
const MessageEvent=eventKind('MessageEvent',Event,{data:null,origin:'',lastEventId:'',source:null,ports:[]},{initMessageEvent(t,b,c,d,o,i,s){this.initEvent(t,b,c);Object.assign(es(this),{data:d,origin:o,lastEventId:i,source:s})}}),CloseEvent=eventKind('CloseEvent',Event,{wasClean:false,code:0,reason:''}),PopStateEvent=eventKind('PopStateEvent',Event,{state:null,hasUAVisualTransition:false}),HashChangeEvent=eventKind('HashChangeEvent',Event,{oldURL:'',newURL:''});
const StorageEvent=eventKind('StorageEvent',Event,{key:null,oldValue:null,newValue:null,url:'',storageArea:null}),PageTransitionEvent=eventKind('PageTransitionEvent',Event,{persisted:false}),AnimationEvent=eventKind('AnimationEvent',Event,{animationName:'',elapsedTime:0,pseudoElement:''}),TransitionEvent=eventKind('TransitionEvent',Event,{propertyName:'',elapsedTime:0,pseudoElement:''});
eventKind('ClipboardEvent',Event,{clipboardData:null});eventKind('FormDataEvent',Event,{formData:null});eventKind('ToggleEvent',Event,{oldState:'',newState:'',source:null});eventKind('CommandEvent',Event,{source:null,command:''});eventKind('MediaQueryListEvent',Event,{media:'',matches:false});eventKind('FontFaceSetLoadEvent',Event,{fontfaces:null});eventKind('TrackEvent',Event,{track:null});eventKind('AnimationPlaybackEvent',Event,{currentTime:null,timelineTime:null});eventKind('SecurityPolicyViolationEvent',Event,{documentURI:'',referrer:'',blockedURI:'',violatedDirective:'',effectiveDirective:'',originalPolicy:'',disposition:'',sourceFile:'',statusCode:0,lineNumber:0,columnNumber:0});
eventKind('GamepadEvent',Event,{gamepad:null});eventKind('DeviceOrientationEvent',Event,{alpha:null,beta:null,gamma:null,absolute:false});eventKind('DeviceMotionEvent',Event,{acceleration:null,accelerationIncludingGravity:null,rotationRate:null,interval:0});eventKind('ContentVisibilityAutoStateChangeEvent',Event,{skipped:false});eventKind('WebGLContextEvent',Event,{statusMessage:''});eventKind('OfflineAudioCompletionEvent',Event,{renderedBuffer:null});
class BeforeUnloadEvent extends Event{get returnValue(){return es(this).text??''}set returnValue(v){es(this).text=str(v);this.preventDefault()}}
eventKinds.BeforeUnloadEvent=BeforeUnloadEvent;

let D; // the document
const native=t=>t===G||t.nodeType>0; // C looks whether somebody listens before it makes an event
function invoke(target,e,s,capture){ // the listeners of one object; capture undefined: at the target itself
    const list=target[$]?.get(s.type);
    if(!list){const old=s.trusted&&prefixed[s.type];if(old&&target[$])for(const t of [old,old.toLowerCase()])if(target[$].get(t)){const now=s.type;s.type=t===old?t:old;try{invokeList(target,e,s,capture,target[$].get(t))}finally{s.type=now}}return}
    invokeList(target,e,s,capture,list);
}
const prefixed={animationstart:'webkitAnimationStart',animationiteration:'webkitAnimationIteration',animationend:'webkitAnimationEnd',transitionend:'webkitTransitionEnd'},unprefixed=Object.fromEntries(Object.entries(prefixed).map(([a,b])=>[b.toLowerCase(),a]));
function invokeList(target,e,s,capture,list){
    s.current=target;
    for(const l of list.slice()){
        if(l.gone||(capture!==undefined&&l.capture!==capture))continue;
        if(l.once)forget(target,s.type,l);
        s.passive=l.passive;const keep=G.event;
        try{
            const f=l.f;
            if(l.handler){
                const g=l.compile?compiled(target,s.type,l):f;if(typeof g!=='function')continue;
                let r;if(s.type==='error'&&target===G&&e instanceof ErrorEvent){r=g.call(target,e.message,e.filename,e.lineno,e.colno,e.error);if(r===true)e.preventDefault()}
                else{G.event=e;r=g.call(target,e);if(s.type==='beforeunload'){if(r!=null){e.preventDefault();es(e).text??=str(r)}}else if(r===false)e.preventDefault()}
            }else{if(s.type!=='error'||target!==G)G.event=e;if(typeof f==='function')f.call(target,e);else f.handleEvent(e)}
        }catch(x){H.report(x)}
        G.event=keep;s.passive=false;if(s.stop===2)return;
    }
}
defineProperty(G,'event',{value:undefined,writable:true,configurable:true});
function dispatch(target,e,trusted){
    const s=es(e);s.trusted=!!trusted;s.busy=true;s.first=target;s.full=null;
    let path=target.nodeType?N.path(target,s.composed,false):target[up]?target[up]():null;
    if(path&&target.nodeType){const last=path[path.length-2];if(last===D&&s.type!=='load')path.push(G,path[path.length-1])}
    s.path=path;s.target=target;
    if(!path||path.length<4){s.phase=2;s.target=path?.[1]??target;invoke(target,e,s,true);if(s.stop<1)invoke(target,e,s,false)}
    else{
        for(let i=path.length-2;i>=0&&!s.stop;i-=2){const o=path[i],t=path[i+1];s.target=t;s.phase=o===t?2:1;if(o[$])invoke(o,e,s,true)}
        for(let i=0;i<path.length&&!s.stop;i+=2){const o=path[i],t=path[i+1];if(o!==t&&!s.bubbles)continue;s.target=t;s.phase=o===t?2:3;if(o[$])invoke(o,e,s,false)}
        s.target=path[path.length-1]; // what those outside may see
        if(!s.composed||path[path.length-1]===path[1])s.target=path[1];
    }
    s.phase=0;s.current=null;s.busy=false;s.stop=0;return !s.prevented;
}
const up=Symbol('path');
function remember(target,type,l){let m=target[$];if(!m)defineProperty(target,$,{value:m=new Map});let list=m.get(type);if(!list)m.set(type,list=[]);list.push(l);if(native(target))N.listen(unprefixed[type.toLowerCase()]??type,1);target[heard]?.(type,1)}
const heard=Symbol('heard');
function forget(target,type,l){if(l.gone)return;l.gone=true;const list=target[$].get(type),i=list.indexOf(l);if(i>=0)list.splice(i,1);if(native(target))N.listen(unprefixed[type.toLowerCase()]??type,-1);target[heard]?.(type,-1)}
const calm=new Set(['touchstart','touchmove','wheel','mousewheel']);
class EventTarget{
    addEventListener(type,f,o){
        const t=this??G;if(f==null)return;if(typeof f!=='function'&&typeof f!=='object')throw new TypeError('The listener is not an object');
        type=str(type);const c=typeof o==='object'&&o?!!o.capture:!!o,a=typeof o==='object'&&o?o:{};if(a.signal?.aborted)return;
        if(t[$]?.get(type)?.some(l=>l.f===f&&l.capture===c&&!l.handler))return;
        const l={f,capture:c,once:!!a.once,passive:a.passive!==undefined?!!a.passive:calm.has(type)&&(t===G||t===D||t===D?.documentElement||t===D?.body),gone:false};remember(t,type,l);
        if(a.signal)remember(a.signal,'abort',{f:()=>forget(t,type,l),capture:false,once:true,passive:false,gone:false});
    }
    removeEventListener(type,f,o){const t=this??G,c=typeof o==='object'&&o?!!o.capture:!!o,l=t[$]?.get(str(type))?.find(l=>l.f===f&&l.capture===c&&!l.handler);if(l)forget(t,str(type),l)}
    dispatchEvent(e){const t=this??G;if(!(e instanceof Event))throw new TypeError('The argument is not an Event');if(es(e).busy)fail('InvalidStateError','The event is being dispatched');return dispatch(t,e,false)}
}
// onclick and the like: one listener that keeps its place when the function changes.
function handlerOf(t,type){return t[$]?.get(type)?.find(l=>l.handler)}
function setHandler(t,type,f,compile){
    const l=handlerOf(t,type);if(f!==null&&typeof f!=='function'&&typeof f!=='object')f=null;
    if(l){if(f===null&&!compile)forget(t,type,l);else{l.f=f;l.compile=!!compile}}
    else if(f!==null||compile)remember(t,type,{f,capture:false,once:false,passive:false,gone:false,handler:true,compile:!!compile});
}
function compiled(t,type,l){l.compile=false;const e=t===G?D.body:t,text=e?.getAttribute('on'+type);l.f=null;if(text!=null)try{l.f=N.compile(text,type,type==='error'&&t===G?'event,source,lineno,colno,error':'event',e)}catch(x){H.report(x)}return l.f}
function handlers(to,names,target){for(const n of names.split(' ')){defineProperty(to,'on'+n,{get(){const t=target?target(this??G):this??G;if(!t)return null;const l=handlerOf(t,n);return l?(l.compile?compiled(t,n,l):l.f):null},set(f){const t=target?target(this??G):this??G;if(t)setHandler(t,n,f)},enumerable:true,configurable:true})}}
const onAll='search command scrollsnapchange scrollsnapchanging contentvisibilityautostatechange mousewheel webkitanimationend webkitanimationiteration webkitanimationstart webkittransitionend abort animationcancel animationend animationiteration animationstart auxclick beforeinput beforematch beforetoggle blur cancel canplay canplaythrough change click close contextlost contextmenu contextrestored copy cuechange cut dblclick drag dragend dragenter dragleave dragover dragstart drop durationchange emptied ended error focus formdata gotpointercapture input invalid keydown keypress keyup load loadeddata loadedmetadata loadstart lostpointercapture mousedown mouseenter mouseleave mousemove mouseout mouseover mouseup paste pause play playing pointercancel pointerdown pointerenter pointerleave pointermove pointerout pointerover pointerrawupdate pointerup progress ratechange reset resize scroll scrollend securitypolicyviolation seeked seeking select selectionchange selectstart slotchange stalled submit suspend timeupdate toggle touchcancel touchend touchmove touchstart transitioncancel transitionend transitionrun transitionstart volumechange waiting wheel';
const onWindow='afterprint beforeprint beforeunload hashchange languagechange message messageerror offline online pagehide pageshow popstate rejectionhandled storage unhandledrejection unload';
const toWindow=new Set(['blur','error','focus','load','resize','scroll',...onWindow.split(' ')]);
H.inline=(e,name)=>{const t=toWindow.has(name)&&(e===D.body||e.localName==='frameset')?G:e;if(t===G&&!('on'+name in G))return;setHandler(t,name,null,e.hasAttribute('on'+name))};
// From C.
const send=(t,e)=>!dispatch(t??G,e,true);
const keys=m=>({shiftKey:!!(m&1),ctrlKey:!!(m&2),altKey:!!(m&4),metaKey:!!(m&8)});
let lastX=0,lastY=0;
H.fire=(t,type,flags)=>{
    if(type[0]==='-'){internal[type]?.(t);return false}
    const o={bubbles:!!(flags&1),cancelable:!!(flags&2)};
    return send(t,type==='beforeunload'?new BeforeUnloadEvent(type,o):type==='pageshow'||type==='pagehide'?new PageTransitionEvent(type,o):type==='resize'&&!t?new UIEvent(type,{view:G}):type==='error'&&!t?new ErrorEvent(type,o):new Event(type,o));
};
const internal={};
H.mouse=(t,type,x,y,button,buttons,m,detail,related,dx,dy)=>{
    const quiet=/enter$|leave$/.test(type),o={bubbles:!quiet,cancelable:!quiet,composed:true,view:G,detail,clientX:x,clientY:y,screenX:x+G.screenX,screenY:y+(G.screenY+G.outerHeight-G.innerHeight),button,buttons,relatedTarget:related,movementX:x-lastX,movementY:y-lastY,...keys(m)};
    if(/move$/.test(type)){lastX=x;lastY=y}
    if(type==='wheel'){o.deltaX=dx;o.deltaY=dy;return send(t,new WheelEvent(type,o))}
    if(type.startsWith('pointer')||type==='click'||type==='auxclick'||type==='contextmenu'||type==='gotpointercapture'||type==='lostpointercapture'){o.pointerId=1;o.pointerType='mouse';o.isPrimary=true;o.pressure=buttons&&type!=='click'?0.5:0;if(type==='pointermove'&&button<=0)o.button=-1;if(captured&&type.startsWith('pointer')&&!/over$|out$|enter$|leave$/.test(type))t=captured;return send(t,new PointerEvent(type,o))}
    return send(t,/^drag|^drop$/.test(type)?new DragEvent(type,o):new MouseEvent(type,o));
};
let captured=null;
H.key=(t,type,key,code,m,repeat)=>{const k=type==='keypress'?0:keyCode(key,code);return send(t,new KeyboardEvent(type,{bubbles:true,cancelable:true,composed:true,view:G,key,code,repeat:!!repeat,keyCode:type==='keypress'?key==='Enter'?13:key.charCodeAt(0):k,charCode:type==='keypress'?key==='Enter'?13:key.charCodeAt(0):0,location:/Left$/.test(code)&&key!=='ArrowLeft'?1:/Right$/.test(code)&&key!=='ArrowRight'?2:/^Numpad/.test(code)?3:0,...keys(m)}))};
H.input=(t,type,inputType,data)=>send(t,new InputEvent(type,{bubbles:true,cancelable:type==='beforeinput',composed:true,view:G,inputType:inputType??'',data}));
H.focus=(t,type,relatedTarget)=>send(t,new FocusEvent(type,{bubbles:/^focus(in|out)$/.test(type),composed:true,view:G,relatedTarget}));
H.submit=(f,submitter)=>send(f,new SubmitEvent('submit',{bubbles:true,cancelable:true,submitter}));
H.named=(t,type,a,b,c)=>{
    if(type==='hashchange')return send(t,new HashChangeEvent(type,{oldURL:a,newURL:b}));
    if(type==='popstate'){const e=new PopStateEvent(type,{});es(e).state=history.state;return send(t,e)}
    if(type.startsWith('animation'))return send(t,new AnimationEvent(type,{bubbles:true,animationName:a,elapsedTime:+b,pseudoElement:c??''}));
    if(type.startsWith('transition'))return send(t,new TransitionEvent(type,{bubbles:true,cancelable:true,propertyName:a,elapsedTime:+b,pseudoElement:c??''}));
    if(type==='error')return send(t,new ErrorEvent(type,{cancelable:true,message:a??'',filename:b??''}));
    return send(t,new Event(type));
};
// ---- errors nobody caught ----
function placeOf(e){for(const l of str(e?.stack??'').split('\n')){const m=/\(?((?:https?|file|blob|data|about):[^\s()]*?):(\d+)(?::(\d+))?\)?$/.exec(l);if(m)return [m[1],+m[2],+(m[3]??0)]}return [e?.fileName??info('url')??'',+(e?.lineNumber??0),+(e?.columnNumber??0)]}
const describe=e=>{try{return e instanceof Error||e instanceof DOMException?`${e.name}: ${e.message}`:typeof e==='object'&&e?show(e):str(e)}catch{return 'an error'}};
let reporting=0;
H.report=e=>{
    if(reporting>2)return;
    reporting++;
    try{
        const text='Uncaught '+describe(e),[filename,lineno,colno]=placeOf(e);
        const ev=new ErrorEvent('error',{cancelable:true,message:text,filename,lineno,colno,error:e});if(dispatch(G,ev,true))N.log('error',text+(e?.stack?'\n'+e.stack:''));
    }finally{reporting--}
};
H.rejected=(promise,reason)=>{const e=new PromiseRejectionEvent('unhandledrejection',{cancelable:true,promise,reason});if(dispatch(G,e,true))N.log('error','Uncaught (in promise) '+describe(reason)+(reason?.stack?'\n'+reason.stack:''))};

// ---- abort ----
let abortIt,makeSignal;
class AbortSignal extends EventTarget{
    #a=false;#r;#deps=[];
    static{abortIt=(s,r)=>{if(s.#a)return;s.#a=true;s.#r=r===undefined?new DOMException('The operation was aborted','AbortError'):r;dispatch(s,new Event('abort'),true);for(const d of s.#deps)abortIt(d,s.#r)};makeSignal=()=>{open_=true;return new AbortSignal}}
    constructor(){if(!open_)illegal();open_=false;super()}
    get aborted(){return this.#a}get reason(){return this.#r}throwIfAborted(){if(this.#a)throw this.#r}
    static abort(r){const s=makeSignal();abortIt(s,r);return s}
    static timeout(ms){const s=makeSignal();N.timer(()=>abortIt(s,new DOMException('The time is over','TimeoutError')),ms);return s}
    static any(list){const s=makeSignal();for(const o of list){if(o.#a){abortIt(s,o.#r);break}o.#deps.push(s)}return s}
}
let open_=false; // constructors that only the prelude may call look at it
handlers(AbortSignal.prototype,'abort');
class AbortController{#s=makeSignal();get signal(){return this.#s}abort(r){abortIt(this.#s,r)}}

// ---- console ----
function show(v,depth=0,seen=[]){
    switch(typeof v){
    case 'string':return depth?JSON.stringify(v):v;case 'function':return v.prototype&&/^class/.test(Function.prototype.toString.call(v))?`class ${v.name}`:`ƒ ${v.name}()`;case 'symbol':return v.toString();case 'bigint':return v+'n';
    case 'object':break;default:return Object.is(v,-0)?'-0':str(v);
    }
    if(v===null)return 'null';
    if(seen.includes(v))return '[Circular]';
    try{
        if(v instanceof Error||v instanceof DOMException)return v.stack?`${v.name}: ${v.message}\n${v.stack}`:`${v.name}: ${v.message}`;
        if(v.nodeType===1)return `<${v.localName}${v.id?' id="'+v.id+'"':''}${v.className&&typeof v.className==='string'?' class="'+v.className+'"':''}>`;
        if(v.nodeType===3)return JSON.stringify(v.data);
        if(v===G)return 'Window';if(v.nodeType===9)return '#document';
        if(v instanceof Date)return isNaN(v)?'Invalid Date':v.toISOString();if(v instanceof RegExp)return str(v);if(v instanceof Promise)return 'Promise {}';
        const name=v.constructor?.name??'Object',next=seen.concat([v]);
        if(depth>2)return isArray(v)?`Array(${v.length})`:name+' {…}';
        if(v instanceof Map)return `Map(${v.size}) {${[...v].slice(0,50).map(([k,x])=>show(k,depth+1,next)+' => '+show(x,depth+1,next)).join(', ')}}`;
        if(v instanceof Set)return `Set(${v.size}) {${[...v].slice(0,50).map(x=>show(x,depth+1,next)).join(', ')}}`;
        if(isArray(v)||ArrayBuffer.isView(v)&&v.length!==undefined){const l=Array.from(v).slice(0,100).map(x=>show(x,depth+1,next));return (isArray(v)?'':`${name}(${v.length}) `)+'['+l.join(', ')+(v.length>100?', …':'')+']'}
        const k=Object.keys(v),b=k.slice(0,50).map(x=>{const d=Object.getOwnPropertyDescriptor(v,x);return x+': '+(d&&'value' in d?show(d.value,depth+1,next):'(…)')});
        return (name==='Object'?'':name+' ')+'{'+b.join(', ')+(k.length>50?', …':'')+'}';
    }catch{return '[object]'}
}
function format(a){
    if(typeof a[0]!=='string'||!a[0].includes('%'))return a.map(x=>show(x)).join(' ');
    let i=1;const t=a[0].replace(/%([sdifoOc%])/g,(m,k)=>{if(k==='%')return '%';if(i>=a.length)return m;const v=a[i++];return k==='s'?typeof v==='object'?show(v,1):str(v):k==='d'||k==='i'?str(typeof v==='symbol'?NaN:parseInt(v)):k==='f'?str(parseFloat(v)):k==='c'?'':show(v,1)});
    return [t,...a.slice(i).map(x=>show(x))].join(' ');
}
const counts=new Map,times=new Map;let indent='';
const say=(level,a)=>N.log(level,indent+format(a).replaceAll('\n','\n'+indent));
const console={
    log(...a){say('log',a)},info(...a){say('info',a)},debug(...a){say('debug',a)},warn(...a){say('warning',a)},error(...a){say('error',a)},
    assert(v,...a){if(!v)say('error',typeof a[0]==='string'?['Assertion failed: '+a[0],...a.slice(1)]:['Assertion failed',...a])},
    trace(...a){say('log',['Trace: '+format(a)+'\n'+(new Error).stack])},dir(o){say('log',[o])},dirxml(...a){say('log',a)},
    table(d){if(typeof d!=='object'||!d)return say('log',[d]);say('log',[Object.entries(d).map(([k,v])=>k+'\t'+(typeof v==='object'&&v?Object.entries(v).map(([a,b])=>a+'='+show(b,1)).join('\t'):show(v,1))).join('\n')])},
    group(...a){if(a.length)say('log',a);indent+='  '},groupCollapsed(...a){if(a.length)say('log',a);indent+='  '},groupEnd(){indent=indent.slice(2)},
    count(l='default'){l=str(l);counts.set(l,(counts.get(l)??0)+1);say('info',[`${l}: ${counts.get(l)}`])},countReset(l='default'){counts.delete(str(l))},
    time(l='default'){times.set(str(l),N.now())},timeLog(l='default',...a){if(times.has(str(l)))say('info',[`${l}: ${(N.now()-times.get(str(l))).toFixed(3)} ms`,...a])},timeEnd(l='default'){this===undefined?console.timeLog(l):console.timeLog(l);times.delete(str(l))},
    clear(){},profile(){},profileEnd(){},timeStamp(){},context(){return console},memory:{jsHeapSizeLimit:1073741824,totalJSHeapSize:33554432,usedJSHeapSize:16777216}};
defineProperty(console,Symbol.toStringTag,{value:'console',configurable:true});
defineProperty(G,'console',{value:console,writable:true,configurable:true});
expose({EventTarget,...eventKinds,DOMException,AbortSignal,AbortController});
