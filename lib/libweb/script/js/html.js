// The interfaces of HTML and SVG elements, forms, custom elements.
const attr=(e,n)=>e.getAttribute(n);
// Members that repeat an attribute: "name", "name:type", "name:type=default", "name@attribute". Types: s text, b flag, u address, i number, n number above 0, e(a|b) one of these words.
const reflectors={
    s:n=>[function(){return attr(this,n)??''},function(v){this.setAttribute(n,v)}],
    b:n=>[function(){return this.hasAttribute(n)},function(v){this.toggleAttribute(n,!!v)}],
    u:n=>[function(){const v=attr(this,n);return v===null?'':N.resolve(null,v)??v},function(v){this.setAttribute(n,v)}],
    i:(n,d=0)=>[function(){const v=parseInt(attr(this,n));return v===v?v:+d},function(v){this.setAttribute(n,num(v)|0)}],
    n:(n,d=0)=>[function(){const v=parseInt(attr(this,n));return v>=0?v:+d},function(v){this.setAttribute(n,num(v)>>>0)}],
    f:(n,d=0)=>[function(){return num(attr(this,n)??d,+d)},function(v){this.setAttribute(n,v)}],
    o:n=>[function(){return attr(this,n)},function(v){if(v===null)this.removeAttribute(n);else this.setAttribute(n,v)}],
};
function reflect(C,text){
    for(const w of text.split(' ')){
        const m=/^(\w+)(?::(\w)(?:\((.*?)\))?(?:=(.*?))?)?(?:@(.*))?$/.exec(w),name=m[1],a=m[5]??name.toLowerCase();let g,s;
        if(m[2]==='e'){const l=m[3].split('|'),d=m[4]??'';[g,s]=[function(){const v=attr(this,a)?.toLowerCase();return v!==undefined&&l.includes(v)?v:d},function(v){this.setAttribute(a,v)}]}else [g,s]=reflectors[m[2]??'s'](a,m[4]);
        defineProperty(C.prototype,name,{get:g,set:s,enumerable:true,configurable:true});
    }
}
// ---- custom elements ----
const defined=new Map,byClass=new Map,waiting=new Map;let upgrading=null;
function construct(target){
    if(upgrading){const e=upgrading;upgrading=null;if(target&&getPrototypeOf(e)!==target.prototype)setPrototypeOf(e,target.prototype);return e}
    const d=byClass.get(target);if(!d)illegal();
    const e=makeElement.call(D,d.base??d.name);if(d.base)e.setAttribute('is',d.name);setPrototypeOf(e,target.prototype);N.custom(e,true);return e;
}
function upgrade(e){
    const d=defined.get(e.getAttribute('is')??e.localName);if(!d||N.custom(e)||d.base&&d.base!==e.localName)return;
    N.custom(e,true);const attrs=e.getAttributeNames();upgrading=e;
    try{const r=new d.C;if(r!==e)throw new TypeError('The constructor of a custom element gave another object')}catch(x){upgrading=null;N.custom(e,false);failed.add(e);H.report(x);return}
    upgrading=null;
    if(d.changed)for(const a of attrs)if(d.seen.has(a)&&e.hasAttribute(a))react(e,d.changed,a,null,e.getAttribute(a),null);
    if(d.came&&e.isConnected)react(e,d.came);
}
const failed=new WeakSet,react=(e,f,...a)=>{try{f.apply(e,a)}catch(x){H.report(x)}};
H.reactions=(e,what,name,old,now)=>{
    if(!N.custom(e)){if(!what&&!failed.has(e))upgrade(e);return}
    const d=defined.get(e.getAttribute('is')??e.localName);if(!d)return;
    if(what===0){if(d.came&&e.isConnected)react(e,d.came)}else if(what===1){if(d.left&&!e.isConnected)react(e,d.left)}else if(d.changed&&d.seen.has(name))react(e,d.changed,name,old,now,null);
};
class CustomElementRegistry{
    constructor(k){if(k!==$key)illegal()}
    define(name,C,o){
        name=str(name);if(typeof C!=='function')throw new TypeError('The constructor is not a function');
        if(!/^[a-z][^\s\/>A-Z]*-[^\s\/>A-Z]*$/.test(name)||/^(annotation-xml|color-profile|font-face(-src|-uri|-format|-name)?|missing-glyph)$/.test(name))fail('SyntaxError',`'${name}' is not a name for a custom element`);
        if(defined.has(name))fail('NotSupportedError',`'${name}' is defined already`);if(byClass.has(C))fail('NotSupportedError','The constructor is used already');
        const p=C.prototype;if(typeof p!=='object')throw new TypeError('The prototype is not an object');
        const d={name,C,base:o?.extends,came:p.connectedCallback,left:p.disconnectedCallback,changed:p.attributeChangedCallback,seen:new Set};if(d.changed)d.seen=new Set([...C.observedAttributes??[]].map(a=>str(a)));d.form=!!C.formAssociated;
        if(!defined.size)N.watch(2,true);
        defined.set(name,d);byClass.set(C,d);
        for(const e of [...D.querySelectorAll(d.base?`${d.base}[is="${name}"]`:name)])upgrade(e);
        waiting.get(name)?.resolve(C);waiting.delete(name);
    }
    get(n){return defined.get(n)?.C}getName(C){return byClass.get(C)?.name??null}upgrade(r){for(const e of [r,...r.querySelectorAll?.('*')??[]])if(e.nodeType===1)upgrade(e)}
    whenDefined(n){if(defined.has(n))return Promise.resolve(defined.get(n).C);let w=waiting.get(n);if(!w)waiting.set(n,w=Promise.withResolvers());return w.promise}
}
const customElements=new CustomElementRegistry($key);
class CustomStateSet extends Set{}
class ElementInternals{
    #e;#v='';#m='';#f=null;constructor(e){if(!open_)illegal();open_=false;this.#e=e;this.states=new CustomStateSet}
    get shadowRoot(){return N.shadow(this.#e)}get form(){return this.#e.closest('form')}setFormValue(v){this.#f=v;internalValues.set(this.#e,v)}setValidity(f,m){this.#m=f&&Object.values(f).some(Boolean)?str(m??''):'';this.#v=f}get willValidate(){return true}get validity(){return {valid:!this.#m,...this.#v}}get validationMessage(){return this.#m}checkValidity(){return !this.#m}reportValidity(){return !this.#m}get labels(){return labelsOf(this.#e)}
}
const internalValues=new WeakMap;
// ---- HTMLElement ----
const dataName=n=>'data-'+n.replace(/[A-Z]/g,c=>'-'+c.toLowerCase());
const dataset=keep(e=>new Proxy(create(DOMStringMap.prototype),{
    get(t,k,r){return typeof k==='string'?attr(e,dataName(k))??Reflect.get(t,k,r):Reflect.get(t,k,r)},set(t,k,v){if(/-[a-z]/.test(k))fail('SyntaxError',`'${k}' is not a valid name`);e.setAttribute(dataName(k),v);return true},has(t,k){return typeof k==='string'&&e.hasAttribute(dataName(k))||k in t},deleteProperty(t,k){e.removeAttribute(dataName(k));return true},
    ownKeys(){return e.getAttributeNames().filter(n=>n.startsWith('data-')).map(n=>n.slice(5).replace(/-([a-z])/g,(m,c)=>c.toUpperCase()))},getOwnPropertyDescriptor(t,k){const v=typeof k==='string'?attr(e,dataName(k)):null;return v===null?undefined:{value:v,writable:true,enumerable:true,configurable:true}},defineProperty(t,k,d){e.setAttribute(dataName(k),d.value);return true}}));
class DOMStringMap{}
const editable=e=>{for(;e;e=e.parentElement){const v=attr(e,'contenteditable')?.toLowerCase();if(v===''||v==='true'||v==='plaintext-only')return true;if(v==='false')return false}return false};
const shownPopovers=new Set,aims=new WeakMap; // elements given by a script instead of an id
const aim=(e,n)=>{const i=attr(e,n);return i===null?null:i===''?aims.get(e)?.[n]??null:D.getElementById(i)},aimAt=(e,n,v)=>{if(!v){e.removeAttribute(n);return}e.setAttribute(n,'');aims.set(e,{...aims.get(e),[n]:v})};
const labelsOf=e=>{const l=[];if(e.id)for(const k of D.querySelectorAll('label[for]'))if(k.htmlFor===e.id)l.push(k);const p=e.closest('label');if(p&&!l.includes(p)&&!p.hasAttribute('for'))l.push(p);return N.listOf(...l)};
const Common={ // of HTML and SVG
    get dataset(){return dataset(this)},get style(){return inlineStyle(this)},set style(v){inlineStyle(this).cssText=v},get nonce(){return attr(this,'nonce')??''},set nonce(v){this.setAttribute('nonce',v)},
    get tabIndex(){const v=parseInt(attr(this,'tabindex'));return v===v?v:/^(a|area|button|input|select|textarea|iframe|summary)$/.test(this.localName)&&(!/^(a|area)$/.test(this.localName)||this.hasAttribute('href'))?0:-1},set tabIndex(v){this.setAttribute('tabindex',num(v)|0)},get autofocus(){return this.hasAttribute('autofocus')},set autofocus(v){this.toggleAttribute('autofocus',!!v)},
    focus(){N.focus(this)},blur(){N.blur(this)}};
class HTMLElement extends Element{
    constructor(){return construct(new.target)}
    get offsetParent(){return N.offsetParent(this)}get innerText(){return N.visibleText(this)}set innerText(v){const l=str(v).split(/\r\n|\n|\r/),f=D.createDocumentFragment();l.forEach((t,i)=>{if(i)f.append(D.createElement('br'));if(t)f.append(t)});this.replaceChildren(f)}get outerText(){return N.visibleText(this)}set outerText(v){this.replaceWith(str(v))}
    get contentEditable(){const v=attr(this,'contenteditable')?.toLowerCase();return v===''||v==='true'?'true':v==='false'||v==='plaintext-only'?v:'inherit'}set contentEditable(v){v=str(v).toLowerCase();if(v==='inherit')this.removeAttribute('contenteditable');else this.setAttribute('contenteditable',v)}get isContentEditable(){return editable(this)}
    get hidden(){return attr(this,'hidden')==='until-found'?'until-found':this.hasAttribute('hidden')}set hidden(v){if(v==='until-found')this.setAttribute('hidden',v);else this.toggleAttribute('hidden',!!v)}get draggable(){const v=attr(this,'draggable');return v===null?this.localName==='img'||this.localName==='a'&&this.hasAttribute('href'):v==='true'}set draggable(v){this.setAttribute('draggable',!!v)}get spellcheck(){return attr(this,'spellcheck')!=='false'}set spellcheck(v){this.setAttribute('spellcheck',!!v)}get translate(){return attr(this,'translate')!=='no'}set translate(v){this.setAttribute('translate',v?'yes':'no')}get accessKeyLabel(){return ''}
    attachInternals(){if(!N.custom(this)&&!upgrading&&!byClass.has(this.constructor))fail('NotSupportedError','Only a custom element has internals');open_=true;return new ElementInternals(this)}
    showPopover(){if(shownPopovers.has(this)){if(N.top(this))return;shownPopovers.delete(this)}if(!this.isConnected)fail('InvalidStateError','The element is not in the document');if(!this.hasAttribute('popover'))fail('NotSupportedError','The element is not a popover');if(!dispatch(this,new eventKinds.ToggleEvent('beforetoggle',{cancelable:true,oldState:'closed',newState:'open'}),true))return;if(this.popover==='auto')for(const p of [...shownPopovers])if(p.popover==='auto'&&!p.contains(this))p.hidePopover();shownPopovers.add(this);N.top(this,1);N.timer(()=>dispatch(this,new eventKinds.ToggleEvent('toggle',{oldState:'closed',newState:'open'}),true),0)}
    hidePopover(){if(!shownPopovers.delete(this))return;dispatch(this,new eventKinds.ToggleEvent('beforetoggle',{oldState:'open',newState:'closed'}),true);N.top(this,0);N.timer(()=>dispatch(this,new eventKinds.ToggleEvent('toggle',{oldState:'open',newState:'closed'}),true),0)}
    togglePopover(f){const on=f===undefined||typeof f==='object'?!shownPopovers.has(this):!!f;if(on)this.showPopover();else this.hidePopover();return on}
    get popover(){const v=attr(this,'popover');return v===null?null:v==='manual'||v==='hint'?v:'auto'}set popover(v){if(v==null)this.removeAttribute('popover');else this.setAttribute('popover',v)}
}
def(HTMLElement.prototype,N.HTML,Common);handlers(HTMLElement.prototype,onAll);
reflect(HTMLElement,'title lang dir:e(ltr|rtl|auto) accessKey inert:b enterKeyHint inputMode autocapitalize virtualKeyboardPolicy writingSuggestions');
const invoker=e=>{for(;e;e=e.parentElement??N.host(e.getRootNode()))if(e.hasAttribute('popovertarget')||e.hasAttribute('commandfor'))return aim(e,e.hasAttribute('commandfor')?'commandfor':'popovertarget');return null};
internal['-invoke']=b=>{
    const c=aim(b,'commandfor'),t=aim(b,'popovertarget');
    if(c){
        let k=attr(b,'command')??'';const own=k.startsWith('--');if(!own){k=k.toLowerCase();if(!/^((show|hide|toggle)-popover|show-modal|close|request-close)$/.test(k))return}
        if(!dispatch(c,new eventKinds.CommandEvent('command',{cancelable:true,source:b,command:k}),true)||own)return;
        if(k==='show-modal'){if(!c.open)c.showModal()}else if(k==='close'){c.close?.(b.value||undefined)}else if(k==='request-close')c.requestClose?.(b.value||undefined);else if(c.hasAttribute('popover'))k==='toggle-popover'?c.togglePopover():k==='show-popover'?c.showPopover():c.hidePopover();
    }else if(t?.hasAttribute('popover')){const on=shownPopovers.has(t),a=b.popoverTargetAction;if(a!=='hide'&&!on)t.showPopover();else if(a!=='show'&&on)t.hidePopover()}
};
// A press elsewhere closes popovers, except on the button that is about to do it.
internal['-dismiss']=n=>{const by=invoker(n.nodeType===1?n:n.parentElement);for(const p of [...shownPopovers].reverse()){if(p.popover==='manual')continue;let k=n;while(k&&k!==p)k=k.parentNode??N.host(k);if(k||by===p)break;p.hidePopover()}};
internal['-backdrop']=d=>{if(d.getAttribute('closedby')==='any'&&d===topDialog())d.requestClose()};
const topDialog=()=>{let d=null;for(const k of D.querySelectorAll('dialog[open]'))if(N.top(k)===2)d=k;return d};
internal['-escape']=()=>{const p=[...shownPopovers].pop();if(p&&p.popover!=='manual'){p.hidePopover();return}const d=topDialog();if(d&&d.getAttribute('closedby')!=='none')d.requestClose()};
class HTMLUnknownElement extends HTMLElement{}
const kinds={};
// An interface of some tags: what it repeats, what it does.
function html(name,tags,text,part,Base=HTMLElement){const C={[name]:class extends Base{}}[name];if(text)reflect(C,text);if(part)def(C.prototype,part);kinds[name]=C;for(const t of tags.split(' '))if(t)N.proto(t,C.prototype);return C}
const urlParts={get origin(){return this._url?.origin??''},toString(){return this.href}};
defineProperty(urlParts,'_url',{get(){const v=attr(this,'href');const u=v===null?null:N.resolve(null,v);return u?new URL(u):null}});
for(const k of ['protocol','username','password','host','hostname','port','pathname','search','hash'])defineProperty(urlParts,k,{get(){return this._url?.[k]??(k==='protocol'?':':'')},set(v){const u=this._url;if(u){u[k]=v;this.setAttribute('href',u.href)}}});
const textOf={get text(){return this.textContent},set text(v){this.textContent=v}};
html('HTMLHtmlElement','html','version');html('HTMLHeadElement','head');html('HTMLTitleElement','title','',textOf);html('HTMLBaseElement','base','target',{get href(){return N.resolve(info('url'),attr(this,'href')??'')??''},set href(v){this.setAttribute('href',v)}});
html('HTMLMetaElement','meta','name content media scheme httpEquiv@http-equiv');
html('HTMLLinkElement','link','href:u crossOrigin:o rel media integrity hreflang type imageSrcset imageSizes as charset rev target fetchPriority:e(high|low|auto)=auto referrerPolicy disabled:b',{get relList(){return relWords(this)},get sheet(){return sheetOf(this)},get sizes(){return sizeWords(this)}});
html('HTMLStyleElement','style','media type',{get sheet(){return sheetOf(this)},get disabled(){return sheetOf(this)?.disabled??false},set disabled(v){const s=sheetOf(this);if(s)s.disabled=v}});
html('HTMLScriptElement','script','src:u type noModule:b defer:b crossOrigin:o integrity charset event htmlFor@for referrerPolicy fetchPriority:e(high|low|auto)=auto',{...textOf,get async(){return this.hasAttribute('async')||!N.parsed(this)&&!N.opened(this)},set async(v){N.opened(this,!v);this.toggleAttribute('async',!!v)}}).supports=t=>t==='classic'||t==='module'||t==='importmap';
defineProperty(kinds.HTMLScriptElement.prototype,'text',Object.getOwnPropertyDescriptor(textOf,'text'));
const relWords=tokens('rel',['alternate','dns-prefetch','icon','manifest','modulepreload','next','preconnect','prefetch','preload','stylesheet','noopener','noreferrer','opener']),sizeWords=tokens('sizes'),sandboxWords=tokens('sandbox',[]),forWords=tokens('for'),anchorWords=tokens('rel',['noopener','noreferrer','opener']);
html('HTMLBodyElement','body','text link vLink aLink bgColor background');handlers(kinds.HTMLBodyElement.prototype,onWindow+' blur error focus load resize scroll',e=>e===D.body?G:e);
html('HTMLHeadingElement','h1 h2 h3 h4 h5 h6','align');html('HTMLParagraphElement','p','align');html('HTMLHRElement','hr','align color noShade:b size width');html('HTMLPreElement','pre listing xmp','width:i');html('HTMLQuoteElement','blockquote q','cite:u');html('HTMLDivElement','div center','align');html('HTMLSpanElement','span');html('HTMLBRElement','br','clear');html('HTMLModElement','ins del','cite:u dateTime');html('HTMLTimeElement','time','dateTime');html('HTMLDataElement','data','value');html('HTMLFontElement','font','color face size');html('HTMLDirectoryElement','dir','compact:b');html('HTMLMarqueeElement','marquee','behavior direction width height loop:i=-1',{start(){},stop(){}});
html('HTMLOListElement','ol','reversed:b start:i=1 type compact:b');html('HTMLUListElement','ul','compact:b type');html('HTMLLIElement','li','value:i type');html('HTMLDListElement','dl','compact:b');html('HTMLMenuElement','menu','compact:b');
html('HTMLAnchorElement','a','target download ping rel hreflang type referrerPolicy coords charset name rev shape href:u',{...textOf,get relList(){return anchorWords(this)},toString(){return this.href}});def(kinds.HTMLAnchorElement.prototype,urlParts);
html('HTMLAreaElement','area','alt coords shape target download ping rel referrerPolicy href:u noHref:b',{get relList(){return anchorWords(this)}});def(kinds.HTMLAreaElement.prototype,urlParts);
html('HTMLMapElement','map','name',{get areas(){return N.list(18,this)}});
const sizeOf=(e,w)=>{const r=N.rect(e);if(r[w?2:3])return Math.round(r[w?2:3]);if(e.isConnected&&N.computed(e,0,'display')!=='none')return 0;const v=parseInt(attr(e,w?'width':'height'));return v===v?v:N.picture(e)[w?2:3]};
html('HTMLImageElement','img','alt src:u srcset sizes crossOrigin:o useMap isMap:b referrerPolicy decoding:e(sync|async|auto)=auto loading:e(lazy|eager)=eager fetchPriority:e(high|low|auto)=auto name lowsrc:u align hspace:n vspace:n longDesc:u border',{
    get width(){return sizeOf(this,true)},set width(v){this.setAttribute('width',num(v)>>>0)},get height(){return sizeOf(this,false)},set height(v){this.setAttribute('height',num(v)>>>0)},get naturalWidth(){return Math.round(N.picture(this)[2])},get naturalHeight(){return Math.round(N.picture(this)[3])},get complete(){return N.picture(this)[1]!==0},get currentSrc(){return N.picture(this)[0]},get x(){return N.rect(this)[0]+info('scrollX')},get y(){return N.rect(this)[1]+info('scrollY')},
    decode(){const s=N.picture(this)[1],bad=()=>new DOMException('The picture can\'t be read','EncodingError');if(s===1)return Promise.resolve();if(s===2)return Promise.reject(bad());return new Promise((ok,no)=>{this.addEventListener('load',()=>ok(),{once:true});this.addEventListener('error',()=>no(bad()),{once:true})})}});
html('HTMLPictureElement','picture');html('HTMLSourceElement','source','src:u type srcset sizes media width:n height:n');html('HTMLTrackElement','track','kind src:u srclang label default:b',{get readyState(){return 0},get track(){return null}});
html('HTMLIFrameElement','iframe','src:u srcdoc name allow width height referrerPolicy loading:e(lazy|eager)=eager align scrolling frameBorder longDesc:u marginHeight marginWidth allowFullscreen:b credentialless:b',{get contentWindow(){return frameWindow(this)},get contentDocument(){const i=N.windowId(this),g=i?N.windowOf(i):null;return g?g.document:null},getSVGDocument(){return this.contentDocument},get sandbox(){return sandboxWords(this)},set sandbox(v){this.setAttribute('sandbox',v)}});
html('HTMLFrameSetElement','frameset','cols rows');html('HTMLFrameElement','frame','name src:u');html('HTMLEmbedElement','embed','src:u type width height align name');html('HTMLParamElement','param','name value type valueType');
html('HTMLObjectElement','object','data:u type name useMap width height align archive code declare:b hspace:n standby vspace:n codeBase:u codeType border',{get form(){return N.formOf(this)},get contentDocument(){return null},get contentWindow(){return null},checkValidity(){return true},reportValidity(){return true},setCustomValidity(){},get willValidate(){return false},get validationMessage(){return ''}});
html('HTMLTemplateElement','template','shadowRootMode shadowRootDelegatesFocus:b shadowRootClonable:b shadowRootSerializable:b',N.Template);
html('HTMLSlotElement','slot','name',{assignedNodes(o){const r=this.getRootNode(),h=r.nodeType===11?N.host(r):null;if(!h)return [];const name=this.name,l=[...h.childNodes].filter(n=>n.nodeType===1?(attr(n,'slot')??'')===name:n.nodeType===3&&!name);return !l.length&&o?.flatten?[...this.childNodes].filter(n=>n.nodeType===1||n.nodeType===3):l},assignedElements(o){return this.assignedNodes(o).filter(n=>n.nodeType===1)},assign(){}});
html('HTMLDetailsElement','details','open:b name');
html('HTMLDialogElement','dialog','open:b closedBy',{
    get returnValue(){return dialogs.get(this)??''},set returnValue(v){dialogs.set(this,str(v))},show(){if(this.open)return;this.setAttribute('open','');focusIn(this)},
    showModal(){if(this.open)fail('InvalidStateError','The dialog is open already');if(!this.isConnected)fail('InvalidStateError','The dialog is not in the document');this.setAttribute('open','');N.top(this,2);before_.set(this,D.activeElement);focusIn(this)},
    close(v){if(!this.open)return;this.removeAttribute('open');N.top(this,0);if(v!==undefined)dialogs.set(this,str(v));before_.get(this)?.focus?.();before_.delete(this);N.timer(()=>dispatch(this,new Event('close'),true),0)},requestClose(v){if(dispatch(this,new Event('cancel',{cancelable:true}),true))this.close(v)}});
const dialogs=new WeakMap,before_=new WeakMap,focusIn=e=>{(e.querySelector('[autofocus]')??[...e.querySelectorAll('button,input,select,textarea,a[href],[tabindex]')].find(k=>!k.disabled)??e).focus()};
// ---- tables ----
const at=(l,i)=>{if(i===-1)i=l.length;if(i<0||i>l.length)fail('IndexSizeError','There is no such place');return i};
html('HTMLTableCaptionElement','caption','align');html('HTMLTableColElement','col colgroup','span:n=1 align ch@char chOff@charoff vAlign width');
html('HTMLTableCellElement','td th','colSpan:n=1 rowSpan:n=1 headers abbr scope align axis height width ch@char chOff@charoff noWrap:b vAlign bgColor',{get cellIndex(){const r=this.parentElement;return r?.cells?[...r.cells].indexOf(this):-1}});
html('HTMLTableRowElement','tr','align ch@char chOff@charoff vAlign bgColor',{get cells(){return N.list(16,this)},get rowIndex(){const t=this.closest('table');return t?[...t.rows].indexOf(this):-1},get sectionRowIndex(){return [...this.parentElement?.rows??[]].indexOf(this)},insertCell(i=-1){const c=this.cells,e=D.createElement('td');this.insertBefore(e,c[at(c,i)]??null);return e},deleteCell(i){const c=this.cells;c[i===-1?c.length-1:at(c,i)]?.remove()}});
html('HTMLTableSectionElement','thead tbody tfoot','align ch@char chOff@charoff vAlign',{get rows(){return N.list(15,this)},insertRow(i=-1){const r=this.rows,e=D.createElement('tr');this.insertBefore(e,r[at(r,i)]??null);return e},deleteRow(i){const r=this.rows;r[i===-1?r.length-1:at(r,i)]?.remove()}});
const childOf=(t,n)=>[...t.children].find(e=>e.localName===n)??null;
html('HTMLTableElement','table','align border frame rules summary width bgColor cellPadding cellSpacing',{
    get caption(){return childOf(this,'caption')},set caption(v){this.caption?.remove();if(v)this.prepend(v)},get tHead(){return childOf(this,'thead')},set tHead(v){this.tHead?.remove();if(v)this.insertBefore(v,[...this.children].find(e=>e.localName!=='caption'&&e.localName!=='colgroup')??null)},get tFoot(){return childOf(this,'tfoot')},set tFoot(v){this.tFoot?.remove();if(v)this.append(v)},get tBodies(){return N.list(17,this)},
    get rows(){const l=[...N.list(15,this)],k=r=>r.parentElement.localName==='thead'?0:r.parentElement.localName==='tfoot'?2:1;if(!this.tHead&&!this.tFoot)return N.list(15,this);return N.listOf(...l.sort((a,b)=>k(a)-k(b)))},
    createCaption(){return this.caption??(this.caption=D.createElement('caption'),this.caption)},deleteCaption(){this.caption?.remove()},createTHead(){return this.tHead??(this.tHead=D.createElement('thead'),this.tHead)},deleteTHead(){this.tHead?.remove()},createTFoot(){return this.tFoot??(this.tFoot=D.createElement('tfoot'),this.tFoot)},deleteTFoot(){this.tFoot?.remove()},createTBody(){const b=D.createElement('tbody');this.insertBefore(b,[...this.tBodies].at(-1)?.nextSibling??null);return b},
    insertRow(i=-1){const r=this.rows,e=D.createElement('tr');at(r,i);if(!r.length)(this.tBodies[0]??this.createTBody()).append(e);else if(i===-1||i===r.length)r[r.length-1].parentElement.append(e);else r[i].before(e);return e},deleteRow(i){const r=this.rows;r[i===-1?r.length-1:at(r,i)]?.remove()}});
// ---- forms ----
class ValidityState{constructor(e){defineProperty(this,'_',{value:e})}get valid(){return !N.problem(this._)}}
for(const k of ['valueMissing','typeMismatch','patternMismatch','tooLong','tooShort','rangeUnderflow','rangeOverflow','stepMismatch','badInput','customError'])defineProperty(ValidityState.prototype,k,{get(){return N.problem(this._)?.[0]===k},enumerable:true,configurable:true});
const validity=keep(e=>new ValidityState(e));
const Checked={get form(){return N.formOf(this)},get labels(){return labelsOf(this)},get validity(){return validity(this)},get validationMessage(){return this.willValidate?N.problem(this)?.[1]??'':''},get willValidate(){return !N.disabled(this)&&!this.readOnly&&!/^(hidden|button|reset)$/.test(this.type)&&!/^(output|fieldset|object)$/.test(this.localName)},
    checkValidity(){if(!this.willValidate||!N.problem(this))return true;dispatch(this,new Event('invalid',{cancelable:true}),true);return false},reportValidity(){const ok=this.checkValidity();if(!ok)this.focus();return ok},setCustomValidity(t){N.customError(this,str(t))}};
const typed=/^(text|search|url|tel|password|)$/,types='hidden text search tel url email password date month week time datetime-local number range color checkbox radio file submit image reset button'.split(' ');
const textRange={
    get selectionStart(){return this._texts()?N.fieldRange(this)[0]:null},set selectionStart(v){const r=N.fieldRange(this);N.fieldRange(this,v,Math.max(r[1],v),r[2])},get selectionEnd(){return this._texts()?N.fieldRange(this)[1]:null},set selectionEnd(v){const r=N.fieldRange(this);N.fieldRange(this,Math.min(r[0],v),v,r[2])},get selectionDirection(){return this._texts()?N.fieldRange(this)[2]?'backward':'forward':null},set selectionDirection(v){const r=N.fieldRange(this);N.fieldRange(this,r[0],r[1],v==='backward')},
    setSelectionRange(a,b,d){if(!this._texts())fail('InvalidStateError','This type has no selection');const n=this.value.length;b=Math.min(num(b),n);a=Math.min(num(a),b);N.fieldRange(this,a,b,d==='backward');N.timer(()=>dispatch(this,new Event('select',{bubbles:true}),true),0)},select(){N.fieldRange(this,0,this.value.length,false);N.timer(()=>dispatch(this,new Event('select',{bubbles:true}),true),0)},
    setRangeText(t,a=this.selectionStart,b=this.selectionEnd,how='preserve'){if(!this._texts())fail('InvalidStateError','This type has no selection');const v=this.value,s=this.selectionStart,e=this.selectionEnd;t=str(t);this.value=v.slice(0,a)+t+v.slice(b);const z=a+t.length,d=t.length-(b-a);if(how==='select')this.setSelectionRange(a,z);else if(how==='start')this.setSelectionRange(a,a);else if(how==='end')this.setSelectionRange(z,z);else this.setSelectionRange(s>b?s+d:s>a?a:s,e>b?e+d:e>a?z:e)}};
hide(textRange,{_texts(){return this.localName==='textarea'||typed.test(this.type)}});
const dateTypes={date:v=>Date.parse(v),month:v=>Date.parse(v+'-01'),week:v=>{const m=/^(\d{4})-W(\d\d)$/.exec(v);if(!m)return NaN;const d=new Date(Date.UTC(+m[1],0,4));return d-((d.getUTCDay()||7)-1)*864e5+(m[2]-1)*6048e5},time:v=>Date.parse('1970-01-01T'+v+'Z'),'datetime-local':v=>Date.parse(v+'Z')};
const filesOf=new WeakMap;
html('HTMLInputElement','input','accept alt autocomplete defaultChecked:b@checked dirName disabled:b formAction:u formEnctype formMethod formNoValidate:b formTarget max min maxLength:i=-1 minLength:i=-1 multiple:b name pattern placeholder readOnly:b required:b size:n=20 src:u step defaultValue@value align useMap capture popoverTargetAction:e(show|hide|toggle)=toggle',{...getOwnPropertyDescriptors({}),
    get type(){const v=attr(this,'type')?.toLowerCase();return types.includes(v)?v:'text'},set type(v){this.setAttribute('type',v)},
    get value(){if(this.type==='file'){const f=this.files;return f.length?'C:\\fakepath\\'+f[0].name:''}return N.value(this)},set value(v){if(this.type==='file'){if(v==='')filesOf.delete(this);else fail('InvalidStateError','The value of a file field can only be emptied');return}N.setValue(this,v===null?'':str(v))},
    get checked(){return N.checked(this)},set checked(v){N.check(this,!!v)},get indeterminate(){return N.mixed(this)},set indeterminate(v){N.mixed(this,!!v)},
    get files(){if(this.type!=='file')return null;const t=N.files(this)??'',k=filesOf.get(this);if(k&&(k[0]===t||k[2]))return k[1];const l=new FileList($key,t.split('\n').filter(Boolean).map(p=>fileAt(p)));filesOf.set(this,[t,l]);return l},set files(v){if(v)filesOf.set(this,[null,v,true])},
    get valueAsNumber(){const t=this.type,v=this.value;return t==='number'||t==='range'?v===''?NaN:+v:dateTypes[t]?dateTypes[t](v):NaN},set valueAsNumber(v){if(dateTypes[this.type])this.valueAsDate=v===v?new Date(v):null;else this.value=v===v?v:''},
    get valueAsDate(){const f=dateTypes[this.type];if(!f||this.type==='datetime-local')return null;const d=f(this.value);return d===d?new Date(d):null},set valueAsDate(d){if(!d){this.value='';return}const s=d.toISOString();this.value=this.type==='date'?s.slice(0,10):this.type==='month'?s.slice(0,7):this.type==='time'?s.slice(11,16):s.slice(0,16)},
    stepUp(n=1){const s=num(this.step,1)||1,v=(num(this.value)||0)+s*n,d=(str(s).split('.')[1]??'').length;this.value=Math.max(num(this.min,-Infinity),Math.min(num(this.max===''?NaN:this.max,Infinity),v)).toFixed(d)},stepDown(n=1){this.stepUp(-n)},get list(){const i=attr(this,'list');return i?D.getElementById(i):null},get width(){return sizeOf(this,true)},get height(){return sizeOf(this,false)},
    showPicker(){this.click()},get popoverTargetElement(){return aim(this,'popovertarget')},set popoverTargetElement(v){aimAt(this,'popovertarget',v)},get webkitEntries(){return []},get webkitdirectory(){return this.hasAttribute('webkitdirectory')}});
def(kinds.HTMLInputElement.prototype,Checked,textRange);hide(kinds.HTMLInputElement.prototype,{_texts:textRange._texts});
html('HTMLTextAreaElement','textarea','autocomplete cols:n=20 dirName disabled:b maxLength:i=-1 minLength:i=-1 name placeholder readOnly:b required:b rows:n=2 wrap',{get type(){return 'textarea'},get defaultValue(){return this.textContent},set defaultValue(v){this.textContent=v},get value(){return N.value(this)},set value(v){N.setValue(this,v===null?'':str(v))},get textLength(){return this.value.length}});
def(kinds.HTMLTextAreaElement.prototype,Checked,textRange);hide(kinds.HTMLTextAreaElement.prototype,{_texts:textRange._texts});
html('HTMLButtonElement','button','disabled:b formAction:u formEnctype formMethod formNoValidate:b formTarget name value type:e(submit|reset|button)=submit popoverTargetAction:e(show|hide|toggle)=toggle command',{get popoverTargetElement(){return aim(this,'popovertarget')},set popoverTargetElement(v){aimAt(this,'popovertarget',v)},get commandForElement(){return aim(this,'commandfor')},set commandForElement(v){aimAt(this,'commandfor',v)}});def(kinds.HTMLButtonElement.prototype,Checked);
html('HTMLSelectElement','select','autocomplete disabled:b multiple:b name required:b size:n',{
    get type(){return this.multiple?'select-multiple':'select-one'},get options(){return optionsOf(this)},get length(){return this.options.length},set length(n){this.options.length=n},item(i){return this.options[i]??null},namedItem(n){return this.options.namedItem(n)},get selectedOptions(){return N.list(13,this)},
    get selectedIndex(){const o=this.multiple?this.selectedOptions[0]:N.chosen(this);return o?[...this.options].indexOf(o):-1},set selectedIndex(v){N.choose(this,this.options[v]??null,false)},get value(){const o=this.multiple?this.selectedOptions[0]:N.chosen(this);return o?o.value:''},set value(v){v=str(v);N.choose(this,[...this.options].find(o=>o.value===v)??null,false)},
    add(o,b=null){if(typeof b==='number')b=this.options[b]??null;(b?.parentNode??this).insertBefore(o,b)},remove(i){if(i===undefined)N.Child.remove.call(this);else this.options[i]?.remove()},showPicker(){},[Symbol.iterator](){return this.options[Symbol.iterator]()}});def(kinds.HTMLSelectElement.prototype,Checked);
// select[3], form[3], form.name_of_a_field: behind the members of the interface.
function through(C,get){const B=getPrototypeOf(C.prototype),p={};setPrototypeOf(p,new Proxy(B,{get(t,k,r){if(typeof k==='string'&&!(k in t)&&r?.nodeType===1)return get(r,k);return Reflect.get(t,k,r)},has(t,k){return k in t}}));setPrototypeOf(C.prototype,p)}
through(kinds.HTMLSelectElement,(e,k)=>optionsOf(e)[k]);
const optionsOf=keep(s=>{const l=N.list(12,s);optionOwner.set(l,s);return l});
html('HTMLOptGroupElement','optgroup','disabled:b label');html('HTMLDataListElement','datalist','',{get options(){return N.list(12,this)}});
html('HTMLOptionElement','option','disabled:b defaultSelected:b@selected',{get text(){return this.textContent.trim().replace(/[ \t\n\f\r]+/g,' ')},set text(v){this.textContent=v},get label(){return attr(this,'label')||this.text},set label(v){this.setAttribute('label',v)},get value(){return attr(this,'value')??this.text},set value(v){this.setAttribute('value',v)},get selected(){return N.optionOn(this)},set selected(v){const s=this.closest('select');if(!s)this.toggleAttribute('selected',!!v);else if(v)N.choose(s,this,s.multiple);else if(N.optionOn(this)){if(s.multiple){const l=[...s.selectedOptions].filter(o=>o!==this);N.choose(s,null,false);for(const o of l)N.choose(s,o,true)}else N.choose(s,s.options[0]??null,false)}},get index(){const s=this.closest('select');return s?[...s.options].indexOf(this):0},get form(){const s=this.closest('select');return s?N.formOf(s):null}});
html('HTMLLabelElement','label','htmlFor@for',{get control(){const f=attr(this,'for');return f!==null?D.getElementById(f):this.querySelector('button,input:not([type=hidden]),meter,output,progress,select,textarea')},get form(){const c=this.control;return c?N.formOf(c):null}});
html('HTMLFieldSetElement','fieldset','disabled:b name',{get type(){return 'fieldset'},get elements(){return N.list(14,this)}});def(kinds.HTMLFieldSetElement.prototype,Checked);html('HTMLLegendElement','legend','align',{get form(){return this.closest('form')}});
html('HTMLOutputElement','output','name',{get type(){return 'output'},get value(){return this.textContent},set value(v){this.textContent=v},get defaultValue(){return this.textContent},set defaultValue(v){this.textContent=v},get htmlFor(){return forWords(this)}});def(kinds.HTMLOutputElement.prototype,Checked);
html('HTMLProgressElement','progress','max:f=1',{get value(){return Math.min(num(attr(this,'value')??0),this.max)},set value(v){this.setAttribute('value',v)},get position(){return this.hasAttribute('value')?this.value/this.max:-1},get labels(){return labelsOf(this)}});
html('HTMLMeterElement','meter','min:f max:f=1 low:f high:f=1 optimum:f=0.5 value:f',{get labels(){return labelsOf(this)}});
const words=(e,n,l)=>{const v=attr(e,n)?.toLowerCase();return l.includes(v)?v:l[0]};
html('HTMLFormElement','form','acceptCharset@accept-charset autocomplete noValidate:b target name rel',{
    get action(){const v=attr(this,'action');return v?N.resolve(null,v)??v:info('url')},set action(v){this.setAttribute('action',v)},get method(){return words(this,'method',['get','post','dialog'])},set method(v){this.setAttribute('method',v)},get enctype(){return words(this,'enctype',['application/x-www-form-urlencoded','multipart/form-data','text/plain'])},set enctype(v){this.setAttribute('enctype',v)},get encoding(){return this.enctype},set encoding(v){this.enctype=v},
    get elements(){return elementsOf(this)},get length(){return this.elements.length},get relList(){return anchorWords(this)},submit(){N.submit(this,null,false)},requestSubmit(b){if(b&&N.formOf(b)!==this)fail('NotFoundError','The button belongs to another form');N.submit(this,b??null,true)},
    reset(){if(dispatch(this,new Event('reset',{bubbles:true,cancelable:true}),true))N.reset(this)},checkValidity(){let ok=true;for(const e of [...this.elements])if(e.checkValidity&&!e.checkValidity())ok=false;return ok},reportValidity(){let first=null;for(const e of [...this.elements])if(e.checkValidity&&!e.checkValidity())first??=e;first?.focus();return !first},[Symbol.iterator](){return this.elements[Symbol.iterator]()}});
const elementsOf=keep(f=>N.list(14,f));
through(kinds.HTMLFormElement,(e,k)=>elementsOf(e)[k]);
// ---- media: the state without a player ----
class TimeRanges{#l;constructor(k,l=[]){if(k!==$key)illegal();this.#l=l}get length(){return this.#l.length}start(i){return this.#l[i][0]}end(i){return this.#l[i][1]}}
class MediaError{constructor(c,m){this.code=c;this.message=m}}constants(MediaError,{MEDIA_ERR_ABORTED:1,MEDIA_ERR_NETWORK:2,MEDIA_ERR_DECODE:3,MEDIA_ERR_SRC_NOT_SUPPORTED:4});
class TextTrackList extends EventTarget{get length(){return 0}getTrackById(){return null}}
class HTMLMediaElement extends HTMLElement{
    get error(){return null}get networkState(){return this.currentSrc?3:0}get readyState(){return 0}get currentSrc(){return this.src||this.querySelector('source')?.src||''}get buffered(){return new TimeRanges($key)}get seekable(){return new TimeRanges($key)}get played(){return new TimeRanges($key)}get seeking(){return false}get currentTime(){return 0}set currentTime(v){}get duration(){return NaN}get paused(){return true}get ended(){return false}get srcObject(){return null}set srcObject(v){}
    get volume(){return volumes.get(this)??1}set volume(v){if(!(v>=0&&v<=1))fail('IndexSizeError','The volume is between 0 and 1');volumes.set(this,+v);N.timer(()=>dispatch(this,new Event('volumechange'),true),0)}get muted(){return mutes.get(this)??this.hasAttribute('muted')}set muted(v){mutes.set(this,!!v)}get playbackRate(){return 1}set playbackRate(v){}get defaultPlaybackRate(){return 1}set defaultPlaybackRate(v){}get preservesPitch(){return true}set preservesPitch(v){}get textTracks(){return new TextTrackList}get audioTracks(){return undefined}
    canPlayType(){return ''}load(){if(this.currentSrc)N.timer(()=>dispatch(this.querySelector('source')??this,new Event('error'),true),0)}play(){return Promise.reject(new DOMException('There is no decoder for this media','NotSupportedError'))}pause(){}addTextTrack(){return {mode:'hidden',cues:[],addCue:noop,removeCue:noop}}fastSeek(){}captureStream(){return null}setSinkId(){return Promise.resolve()}get sinkId(){return ''}setMediaKeys(){return Promise.resolve()}get mediaKeys(){return null}
}
const volumes=new WeakMap,mutes=new WeakMap;
constants(HTMLMediaElement,{NETWORK_EMPTY:0,NETWORK_IDLE:1,NETWORK_LOADING:2,NETWORK_NO_SOURCE:3,HAVE_NOTHING:0,HAVE_METADATA:1,HAVE_CURRENT_DATA:2,HAVE_FUTURE_DATA:3,HAVE_ENOUGH_DATA:4});
reflect(HTMLMediaElement,'src:u crossOrigin:o preload:e(none|metadata|auto)=metadata autoplay:b loop:b controls:b defaultMuted:b@muted');handlers(HTMLMediaElement.prototype,'encrypted waitingforkey');
html('HTMLAudioElement','audio','',null,HTMLMediaElement);html('HTMLVideoElement','video','width:n height:n poster:u playsInline:b disablePictureInPicture:b',{get videoWidth(){return 0},get videoHeight(){return 0},getVideoPlaybackQuality(){return {totalVideoFrames:0,droppedVideoFrames:0,corruptedVideoFrames:0,creationTime:N.now()}},requestPictureInPicture(){return Promise.reject(new DOMException('There are no such windows','NotSupportedError'))},requestVideoFrameCallback(){return 0},cancelVideoFrameCallback(){}},HTMLMediaElement);
// ---- SVG ----
class SVGAnimatedString{constructor(e,n){defineProperties(this,{_:{value:[e,n]}})}get baseVal(){return attr(this._[0],this._[1])??''}set baseVal(v){this._[0].setAttribute(this._[1],v)}get animVal(){return this.baseVal}}
class SVGLength{constructor(f,s){defineProperties(this,{_:{value:[f,s]}})}get value(){return lengthNumber(this._[0]())}set value(v){this._[1](str(v))}get valueInSpecifiedUnits(){return parseFloat(this._[0]())||0}get valueAsString(){return this._[0]()}set valueAsString(v){this._[1](v)}get unitType(){return /%$/.test(this._[0]())?2:/px$/.test(this._[0]())?5:1}convertToSpecifiedUnits(){}newValueSpecifiedUnits(t,v){this._[1](str(v)+({2:'%',3:'em',4:'ex',5:'px'}[t]??''))}}
const lengthNumber=t=>{const v=parseFloat(t)||0,u=/[a-z%]+$/i.exec(t)?.[0];return v*({px:1,pt:4/3,pc:16,cm:96/2.54,mm:96/25.4,in:96,em:16,rem:16,ex:8}[u]??1)};
class SVGAnimatedLength{constructor(e,n,d='0'){defineProperty(this,'baseVal',{value:new SVGLength(()=>attr(e,n)??d,v=>e.setAttribute(n,v)),enumerable:true})}get animVal(){return this.baseVal}}
class SVGElement extends Element{constructor(){illegal()}get ownerSVGElement(){return this.parentElement?.closest('svg')??null}get viewportElement(){return this.ownerSVGElement}get className(){return new SVGAnimatedString(this,'class')}set className(v){this.setAttribute('class',v)}}
def(SVGElement.prototype,Common);handlers(SVGElement.prototype,onAll);
const identity=()=>new DOMMatrix;
class SVGGraphicsElement extends SVGElement{
    getBBox(){const r=N.rect(this),m=this.getScreenCTM()?.inverse();if(!m)return new SVGRect_(0,0,0,0);const a=m.transformPoint({x:r[0],y:r[1]}),b=m.transformPoint({x:r[0]+r[2],y:r[1]+r[3]});return new SVGRect_(Math.min(a.x,b.x),Math.min(a.y,b.y),Math.abs(b.x-a.x),Math.abs(b.y-a.y))}
    getScreenCTM(){const o=this.closest('svg');if(!o)return null;const r=N.rect(o),v=(attr(o,'viewBox')??'').split(/[\s,]+/).map(Number);let m=new DOMMatrix([1,0,0,1,r[0],r[1]]);if(v.length===4&&v[2]>0&&v[3]>0){const k=Math.min(r[2]/v[2],r[3]/v[3]);m=m.translate((r[2]-v[2]*k)/2,(r[3]-v[3]*k)/2).scale(k).translate(-v[0],-v[1])}if(this===o)return m;const chain=[];for(let e=this;e&&e!==o;e=e.parentElement)chain.unshift(e);for(const e of chain){const t=attr(e,'transform');if(t)m=m.multiply(svgMatrix(t))}return m}
    getCTM(){return this.getScreenCTM()}get transform(){const e=this;return {baseVal:{get numberOfItems(){return attr(e,'transform')?1:0},getItem(){return {matrix:svgMatrix(attr(e,'transform')??''),type:1,angle:0}},consolidate(){return this.numberOfItems?this.getItem(0):null},appendItem(i){return i},clear(){e.removeAttribute('transform')},initialize(i){const m=i.matrix;e.setAttribute('transform',`matrix(${m.a} ${m.b} ${m.c} ${m.d} ${m.e} ${m.f})`);return i},createSVGTransformFromMatrix(m){return {matrix:m,type:1}}}}}get nearestViewportElement(){return this.ownerSVGElement}get farthestViewportElement(){let e=this.ownerSVGElement;while(e?.ownerSVGElement)e=e.ownerSVGElement;return e}get requiredExtensions(){return []}get systemLanguage(){return []}
}
const svgMatrix=t=>{let m=identity();for(const [,f,a] of t.matchAll(/(\w+)\s*\(([^)]*)\)/g)){const v=a.split(/[\s,]+/).filter(Boolean).map(Number);if(f==='matrix')m=m.multiply(new DOMMatrix(v));else if(f==='translate')m=m.translate(v[0],v[1]??0);else if(f==='scale')m=m.scale(v[0],v[1]??v[0]);else if(f==='rotate')m=m.translate(v[1]??0,v[2]??0).rotate(v[0]).translate(-(v[1]??0),-(v[2]??0));else if(f==='skewX')m=m.skewX(v[0]);else if(f==='skewY')m=m.skewY(v[0])}return m};
class SVGRect_{constructor(x,y,w,h){this.x=x;this.y=y;this.width=w;this.height=h}}
const lengths=(C,l)=>{for(const n of l.split(' '))defineProperty(C.prototype,n,{get(){return new SVGAnimatedLength(this,n)},enumerable:true,configurable:true})};
class SVGSVGElement extends SVGGraphicsElement{createSVGPoint(){return new DOMPoint}createSVGRect(){return new SVGRect_(0,0,0,0)}createSVGMatrix(){return identity()}createSVGNumber(){return {value:0}}createSVGLength(){return {value:0}}createSVGTransform(){return {matrix:identity(),setTranslate(x,y){this.matrix=identity().translate(x,y)},setScale(x,y){this.matrix=identity().scale(x,y)},setRotate(a,x,y){this.matrix=identity().translate(x,y).rotate(a).translate(-x,-y)},setMatrix(m){this.matrix=m}}}createSVGTransformFromMatrix(m){return {matrix:m,type:1}}get viewBox(){const e=this,v=(attr(e,'viewBox')??'').split(/[\s,]+/).map(Number),r=v.length===4?new SVGRect_(...v):null;return {baseVal:r??new SVGRect_(0,0,0,0),animVal:r}}get preserveAspectRatio(){return {baseVal:{align:6,meetOrSlice:1}}}get currentScale(){return 1}get currentTranslate(){return new DOMPoint}getElementById(i){return this.querySelector('#'+N.cssEscape(i))}suspendRedraw(){return 0}unsuspendRedraw(){}forceRedraw(){}pauseAnimations(){}unpauseAnimations(){}animationsPaused(){return false}getCurrentTime(){return N.now()/1000}setCurrentTime(){}getIntersectionList(){return N.listOf()}checkIntersection(){return false}deselectAll(){}}
lengths(SVGSVGElement,'x y width height');
class SVGGeometryElement extends SVGGraphicsElement{get pathLength(){return {baseVal:num(attr(this,'pathLength'))}}_d(){const g=n=>lengthNumber(attr(this,n)??'0');switch(this.localName){case 'path':return attr(this,'d')??'';case 'line':return `M${g('x1')} ${g('y1')}L${g('x2')} ${g('y2')}`;case 'rect':return `M${g('x')} ${g('y')}h${g('width')}v${g('height')}h${-g('width')}z`;case 'circle':case 'ellipse':{const a=this.localName==='circle'?g('r'):g('rx'),b=this.localName==='circle'?a:g('ry');return `M${g('cx')+a} ${g('cy')}A${a} ${b} 0 1 1 ${g('cx')-a} ${g('cy')}A${a} ${b} 0 1 1 ${g('cx')+a} ${g('cy')}z`}default:return 'M'+(attr(this,'points')??'0 0')+(this.localName==='polygon'?'z':'')}}getTotalLength(){return N.pathLength(this._d())}getPointAtLength(l){const p=N.pathPoint(this._d(),num(l));return new DOMPoint(p[0],p[1])}isPointInFill(p){return N.canvasTest(this._d(),p.x,p.y)}isPointInStroke(){return false}}
class SVGPathElement extends SVGGeometryElement{getPathData(){return []}}
class SVGImageElement extends SVGGraphicsElement{get href(){return new SVGAnimatedString(this,this.hasAttribute('href')?'href':'xlink:href')}}lengths(SVGImageElement,'x y width height');
const svgKinds={SVGElement,SVGGraphicsElement,SVGSVGElement,SVGGeometryElement,SVGPathElement,SVGImageElement,SVGAnimatedString,SVGAnimatedLength,SVGLength};
for(const [n,B,l] of [['SVGGElement',SVGGraphicsElement],['SVGDefsElement',SVGGraphicsElement],['SVGUseElement',SVGGraphicsElement,'x y width height'],['SVGTextContentElement',SVGGraphicsElement],['SVGForeignObjectElement',SVGGraphicsElement,'x y width height'],['SVGAElement',SVGGraphicsElement],['SVGSwitchElement',SVGGraphicsElement],['SVGRectElement',SVGGeometryElement,'x y width height rx ry'],['SVGCircleElement',SVGGeometryElement,'cx cy r'],['SVGEllipseElement',SVGGeometryElement,'cx cy rx ry'],['SVGLineElement',SVGGeometryElement,'x1 y1 x2 y2'],['SVGPolygonElement',SVGGeometryElement],['SVGPolylineElement',SVGGeometryElement],['SVGSymbolElement',SVGGraphicsElement],['SVGMarkerElement',SVGElement],['SVGMaskElement',SVGElement],['SVGPatternElement',SVGElement],['SVGClipPathElement',SVGElement],['SVGGradientElement',SVGElement],['SVGStopElement',SVGElement],['SVGFilterElement',SVGElement],['SVGStyleElement',SVGElement],['SVGScriptElement',SVGElement],['SVGTitleElement',SVGElement],['SVGDescElement',SVGElement],['SVGAnimationElement',SVGElement],['SVGMetadataElement',SVGElement],['SVGViewElement',SVGElement]]){const C={[n]:class extends B{}}[n];if(l)lengths(C,l);svgKinds[n]=C}
for(const [n,B] of [['SVGTextPositioningElement','SVGTextContentElement'],['SVGTextElement','SVGTextPositioningElement'],['SVGTSpanElement','SVGTextPositioningElement'],['SVGTextPathElement','SVGTextContentElement'],['SVGLinearGradientElement','SVGGradientElement'],['SVGRadialGradientElement','SVGGradientElement'],['SVGAnimateElement','SVGAnimationElement'],['SVGAnimateTransformElement','SVGAnimationElement'],['SVGAnimateMotionElement','SVGAnimationElement'],['SVGSetElement','SVGAnimationElement']])svgKinds[n]={[n]:class extends svgKinds[B]{}}[n];
def(svgKinds.SVGTextContentElement.prototype,{getComputedTextLength(){return N.rect(this)[2]},getNumberOfChars(){return this.textContent.length},getSubStringLength(a,n){const t=this.textContent.length;return t?this.getComputedTextLength()*n/t:0},selectSubString(){}});
def(svgKinds.SVGUseElement.prototype,{get href(){return new SVGAnimatedString(this,this.hasAttribute('href')?'href':'xlink:href')}});def(svgKinds.SVGAElement.prototype,{get href(){return new SVGAnimatedString(this,this.hasAttribute('href')?'href':'xlink:href')},get target(){return new SVGAnimatedString(this,'target')}});
const svgByName={};for(const n in svgKinds){const m=/^SVG(.+)Element$/.exec(n);if(m)svgByName[m[1].toLowerCase()]=svgKinds[n].prototype}
svgByName.svg=SVGSVGElement.prototype;
// An SVG element gets its class when a script first meets it.
N.proto(3,SVGElement.prototype);N.proto(17,SVGSVGElement.prototype);N.proto(18,SVGGraphicsElement.prototype);
N.svgNames(svgByName);
class MathMLElement extends Element{}def(MathMLElement.prototype,Common);handlers(MathMLElement.prototype,onAll);
html('HTMLCanvasElement','canvas','width:n=300 height:n=150',{getContext(t,o){return canvasContext(this,str(t),o)},toDataURL(){return canvasURL(this)},toBlob(f){const b=canvasBlob(this);N.timer(()=>f(b),0)},transferControlToOffscreen(){return offscreenOf(this)},captureStream(){return null}});
handlers(kinds.HTMLCanvasElement.prototype,'contextlost contextrestored');
N.proto(1,HTMLElement.prototype);N.proto(2,HTMLUnknownElement.prototype);
expose({CustomElementRegistry,CustomStateSet,ElementInternals,DOMStringMap,HTMLElement,HTMLUnknownElement,HTMLMediaElement,...kinds,ValidityState,TimeRanges,MediaError,TextTrackList,...svgKinds,SVGRect:SVGRect_,MathMLElement});
function Image_(w,h){const e=D.createElement('img');if(w!==undefined)e.width=w;if(h!==undefined)e.height=h;return e}
function Audio_(src){const e=D.createElement('audio');e.preload='auto';if(src!==undefined)e.src=src;return e}
function Option_(text='',value,chosen=false,on=false){const e=D.createElement('option');if(text!=='')e.append(str(text));if(value!==undefined)e.value=value;if(chosen)e.setAttribute('selected','');if(on)e.selected=true;return e}
for(const [n,f,t] of [['Image',Image_,'HTMLImageElement'],['Audio',Audio_,'HTMLAudioElement'],['Option',Option_,'HTMLOptionElement']]){defineProperty(f,'name',{value:n});f.prototype=kinds[t].prototype;defineProperty(G,n,{value:f,writable:true,configurable:true})}
