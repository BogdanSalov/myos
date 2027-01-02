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
html('HTMLPictureElement','picture');html('HTMLSourceElement','source','src:u type srcset sizes media width:n height:n');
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
const dateTypes={date:1,month:2,week:3,time:4,'datetime-local':5},steps={date:[1,864e5],month:[1,1],week:[1,6048e5],time:[60,1e3],'datetime-local':[60,1e3],number:[1,1],range:[1,1]}; /* the step without an attribute and its unit */
const readOf=(t,v)=>{if(dateTypes[t])return N.dateRead(dateTypes[t],v);return /^-?(\d+(\.\d+)?|\.\d+)(e[-+]?\d+)?$/i.test(v)?+v:NaN},writeOf=(t,v)=>dateTypes[t]?N.dateWrite(dateTypes[t],v):str(v);
const stepBy=(e,k)=>{
    const t=e.type,u=steps[t],a=attr(e,'step');if(!u||a?.toLowerCase()==='any')fail('InvalidStateError','This form element does not have an allowed value step.');
    const s=(+a>0?+a:u[0])*u[1],min=readOf(t,attr(e,'min')??(t==='range'?'0':'')),max=readOf(t,attr(e,'max')??(t==='range'?'100':'')),ends=t==='time'?[0,86399999]:t==='month'?[-23628,3285488]:dateTypes[t]?[-62135596800000,t==='week'?8639999568e6:864e13]:[NaN,NaN],lo=min===min?min:ends[0],hi=max===max?max:ends[1];let b=min,v=readOf(t,e.value);
    if(b!==b)b=readOf(t,attr(e,'value')??'');if(b!==b)b=t==='week'?-2592e5:0;if(v!==v)v=0;if(lo>hi||!k)return;
    const q=(v-b)/s,at=Math.round(q);let n=Math.abs(q-at)<1e-7?at+k:k>0?Math.ceil(q)+k-1:Math.floor(q)+k+1;
    if(lo===lo&&b+n*s<lo)n=Math.ceil((lo-b)/s-1e-7);if(hi===hi&&b+n*s>hi)n=Math.floor((hi-b)/s+1e-7);
    if(k>0?v>hi:v<lo)return;const o=writeOf(t,+(b+n*s).toPrecision(15));e.value=u[1]===1e3&&s%6e4&&/^(.*T)?\d\d:\d\d$/.test(o)?o+':00':o;
};
const filesOf=new WeakMap;
html('HTMLInputElement','input','accept alt autocomplete defaultChecked:b@checked dirName disabled:b formAction:u formEnctype formMethod formNoValidate:b formTarget max min maxLength:i=-1 minLength:i=-1 multiple:b name pattern placeholder readOnly:b required:b size:n=20 src:u step defaultValue@value align useMap popoverTargetAction:e(show|hide|toggle)=toggle',{...getOwnPropertyDescriptors({}),
    get type(){const v=attr(this,'type')?.toLowerCase();return types.includes(v)?v:'text'},set type(v){this.setAttribute('type',v)},
    get value(){if(this.type==='file'){const f=this.files;return f.length?'C:\\fakepath\\'+f[0].name:''}return N.value(this)},set value(v){if(this.type==='file'){if(v==='')filesOf.delete(this);else fail('InvalidStateError','The value of a file field can only be emptied');return}N.setValue(this,v===null?'':str(v))},
    get checked(){return N.checked(this)},set checked(v){N.check(this,!!v)},get indeterminate(){return N.mixed(this)},set indeterminate(v){N.mixed(this,!!v)},
    get files(){if(this.type!=='file')return null;const t=N.files(this)??'',k=filesOf.get(this);if(k&&(k[0]===t||k[2]))return k[1];const l=new FileList($key,t.split('\n').filter(Boolean).map(p=>fileAt(p)));filesOf.set(this,[t,l]);return l},set files(v){if(v)filesOf.set(this,[null,v,true])},
    get valueAsNumber(){const t=this.type;return steps[t]?readOf(t,this.value):NaN},set valueAsNumber(v){const t=this.type;if(!steps[t])fail('InvalidStateError','This input element does not support Number values.');v=+v;if(v!==v){this.value='';return}if(!isFinite(v))throw new TypeError('The value provided is infinite.');this.value=writeOf(t,v)},
    get valueAsDate(){const t=this.type;if(!dateTypes[t]||t==='datetime-local')return null;const d=readOf(t,this.value);return d===d?new Date(t==='month'?Date.UTC(1970,d):d):null},set valueAsDate(d){const t=this.type;if(!dateTypes[t]||t==='datetime-local')fail('InvalidStateError','This input element does not support Date values.');if(d!=null&&!(d instanceof Date))throw new TypeError('The provided value is not a Date.');this.value=d&&+d===+d?writeOf(t,t==='month'?(d.getUTCFullYear()-1970)*12+d.getUTCMonth():+d):''},
    stepUp(n=1){stepBy(this,Math.trunc(+n)||0)},stepDown(n=1){stepBy(this,-Math.trunc(+n)||0)},get list(){const i=attr(this,'list');return i?D.getElementById(i):null},get width(){return sizeOf(this,true)},get height(){return sizeOf(this,false)},
    showPicker(){if(this.disabled||this.readOnly)fail('InvalidStateError','The field cannot be changed');N.pick(this)},get popoverTargetElement(){return aim(this,'popovertarget')},set popoverTargetElement(v){aimAt(this,'popovertarget',v)},get webkitEntries(){return []},get webkitdirectory(){return this.hasAttribute('webkitdirectory')}});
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
// ---- SVG ----
class SVGAnimatedString{constructor(e,n){defineProperties(this,{_:{value:[e,n]}})}get baseVal(){return attr(this._[0],this._[1])??''}set baseVal(v){this._[0].setAttribute(this._[1],v)}get animVal(){return this.baseVal}}
class SVGLength{constructor(f,s){defineProperties(this,{_:{value:[f,s]}})}get value(){return lengthNumber(this._[0]())}set value(v){this._[1](str(v))}get valueInSpecifiedUnits(){return parseFloat(this._[0]())||0}get valueAsString(){return this._[0]()}set valueAsString(v){this._[1](v)}get unitType(){return /%$/.test(this._[0]())?2:/px$/.test(this._[0]())?5:1}convertToSpecifiedUnits(){}newValueSpecifiedUnits(t,v){this._[1](str(v)+({2:'%',3:'em',4:'ex',5:'px'}[t]??''))}}
const lengthNumber=t=>{const v=parseFloat(t)||0,u=/[a-z%]+$/i.exec(t)?.[0];return v*({px:1,pt:4/3,pc:16,cm:96/2.54,mm:96/25.4,in:96,em:16,rem:16,ex:8}[u]??1)};
class SVGAnimatedLength{constructor(e,n,d='0'){defineProperty(this,'baseVal',{value:new SVGLength(()=>attr(e,n)??d,v=>e.setAttribute(n,v)),enumerable:true})}get animVal(){return this.baseVal}}
class SVGElement extends Element{constructor(){illegal()}get ownerSVGElement(){return this.parentElement?.closest('svg')??null}get viewportElement(){return this.ownerSVGElement}get className(){return new SVGAnimatedString(this,'class')}set className(v){this.setAttribute('class',v)}}
def(SVGElement.prototype,Common);handlers(SVGElement.prototype,onAll);
const identity=()=>new DOMMatrix;
const animated=v=>({get baseVal(){return v},get animVal(){return v}});
// One function of a transform attribute; a change goes back into the attribute.
class SVGTransform{
    #f;#v;constructor(k,f,v){if(k!==$key)illegal();this.#f=f;this.#v=v;defineProperty(this,'_list',{value:null,writable:true,configurable:true})}
    get type(){return ['','matrix','translate','scale','rotate','skewX','skewY'].indexOf(this.#f)}get angle(){return /^[rs]/.test(this.#f)&&this.#f!=='scale'?this.#v[0]:0}get matrix(){return svgMatrix(this._text())}
    #to(f,...v){this.#f=f;this.#v=v.map(Number);this._list?._write()}setMatrix(m){this.#to('matrix',m.a??1,m.b??0,m.c??0,m.d??1,m.e??0,m.f??0)}setTranslate(x,y){this.#to('translate',x,y)}setScale(x,y){this.#to('scale',x,y)}setRotate(a,x,y){this.#to('rotate',a,x,y)}setSkewX(a){this.#to('skewX',a)}setSkewY(a){this.#to('skewY',a)}
    _text(){return `${this.#f}(${this.#v.join(' ')})`}
}
constants(SVGTransform,{SVG_TRANSFORM_UNKNOWN:0,SVG_TRANSFORM_MATRIX:1,SVG_TRANSFORM_TRANSLATE:2,SVG_TRANSFORM_SCALE:3,SVG_TRANSFORM_ROTATE:4,SVG_TRANSFORM_SKEWX:5,SVG_TRANSFORM_SKEWY:6});
// Lists that live in an attribute: read again when its text is another one.
class SVGList{
    #e;#n;#t=null;#l=[];constructor(k,e,n){if(k!==$key)illegal();this.#e=e;this.#n=n}
    _items(){const t=attr(this.#e,this.#n)??'';if(t!==this.#t){this.#t=t;this.#l=this._read(t);for(const x of this.#l)defineProperty(x,'_list',{value:this,writable:true,configurable:true})}return this.#l}
    _write(){const t=this.#l.map(x=>this._one(x)).join(' ');this.#t=t;this.#e.setAttribute(this.#n,t)}#in(x){defineProperty(x,'_list',{value:this,writable:true,configurable:true});return x}#at(i){i>>>=0;if(i>=this._items().length)fail('IndexSizeError','There is no such item');return i}
    get numberOfItems(){return this._items().length}get length(){return this._items().length}getItem(i){i=this.#at(i);return this.#l[i]}clear(){this._items();this.#l=[];this._write()}
    initialize(x){this._items();this.#l=[this.#in(x)];this._write();return x}appendItem(x){this._items().push(this.#in(x));this._write();return x}insertItemBefore(x,i){const l=this._items();l.splice(Math.min(i>>>0,l.length),0,this.#in(x));this._write();return x}
    replaceItem(x,i){i=this.#at(i);this.#l[i]=this.#in(x);this._write();return x}removeItem(i){i=this.#at(i);const [x]=this.#l.splice(i,1);x._list=null;this._write();return x}
}
class SVGTransformList extends SVGList{
    _read(t){return [...t.matchAll(/(\w+)\s*\(([^)]*)\)/g)].map(([,f,a])=>new SVGTransform($key,f,a.split(/[\s,]+/).filter(Boolean).map(Number)))}_one(x){return x._text()}
    createSVGTransformFromMatrix(m){const t=new SVGTransform($key,'matrix',[1,0,0,1,0,0]);t.setMatrix(m);return t}consolidate(){const l=this._items();if(!l.length)return null;let m=identity();for(const x of l)m=m.multiply(x.matrix);return this.initialize(this.createSVGTransformFromMatrix(m))}
}
class SVGPointList extends SVGList{_read(t){const v=(t.match(/[-+]?(?:\d*\.\d+|\d+\.?)(?:e[-+]?\d+)?/gi)??[]).map(Number),l=[];for(let i=0;i+1<v.length;i+=2){const p=new DOMPoint(v[i],v[i+1]);l.push(new Proxy(p,{get:(o,k)=>{const r=o[k];return typeof r==='function'?r.bind(o):r},set:(o,k,v)=>{o[k]=v;if(k==='x'||k==='y')o._list?._write();return true},getPrototypeOf:()=>DOMPoint.prototype}))}return l}_one(p){return `${p.x} ${p.y}`}}
indexed(SVGList.prototype,function(i){const l=this._items();return i<l.length?l[i]:undefined});
const transforms_=new WeakMap,points_=new WeakMap,listIn=(map,C)=>(e,n)=>{let l=map.get(e);if(!l)map.set(e,l=new C($key,e,n));return l},transformsOf=listIn(transforms_,SVGTransformList),pointsOf=listIn(points_,SVGPointList);
class SVGGraphicsElement extends SVGElement{
    getBBox(){const k=N.svgBox(this);if(k)return new SVGRect_(k[0],k[1],k[2],k[3]);const r=N.rect(this),m=this.getScreenCTM()?.inverse();if(!m)return new SVGRect_(0,0,0,0);const a=m.transformPoint({x:r[0],y:r[1]}),b=m.transformPoint({x:r[0]+r[2],y:r[1]+r[3]});return new SVGRect_(Math.min(a.x,b.x),Math.min(a.y,b.y),Math.abs(b.x-a.x),Math.abs(b.y-a.y))}
    getScreenCTM(){const b=N.svgBox(this);if(b)return new DOMMatrix(b.slice(4));const o=this.closest('svg');if(!o)return null;const r=N.rect(o),v=(attr(o,'viewBox')??'').split(/[\s,]+/).map(Number);let m=new DOMMatrix([1,0,0,1,r[0],r[1]]);if(v.length===4&&v[2]>0&&v[3]>0){const k=Math.min(r[2]/v[2],r[3]/v[3]);m=m.translate((r[2]-v[2]*k)/2,(r[3]-v[3]*k)/2).scale(k).translate(-v[0],-v[1])}if(this===o)return m;const chain=[];for(let e=this;e&&e!==o;e=e.parentElement)chain.unshift(e);for(const e of chain){const t=attr(e,'transform');if(t)m=m.multiply(svgMatrix(t))}return m}
    getCTM(){let o=this;while(o.parentElement instanceof SVGElement)o=o.parentElement;const m=this.getScreenCTM();if(!m)return m;const r=N.rect(o),t=k=>parseFloat(N.computed(o,0,k))||0;return new DOMMatrix([1,0,0,1,-r[0]-t('border-left-width')-t('padding-left'),-r[1]-t('border-top-width')-t('padding-top')]).multiply(m)}get transform(){return animated(transformsOf(this,'transform'))}get nearestViewportElement(){return this.ownerSVGElement}get farthestViewportElement(){let e=this.ownerSVGElement;while(e?.ownerSVGElement)e=e.ownerSVGElement;return e}get requiredExtensions(){return []}get systemLanguage(){return []}
}
const svgMatrix=t=>{let m=identity();for(const [,f,a] of t.matchAll(/(\w+)\s*\(([^)]*)\)/g)){const v=a.split(/[\s,]+/).filter(Boolean).map(Number);if(f==='matrix')m=m.multiply(new DOMMatrix(v));else if(f==='translate')m=m.translate(v[0],v[1]??0);else if(f==='scale')m=m.scale(v[0],v[1]??v[0]);else if(f==='rotate')m=m.translate(v[1]??0,v[2]??0).rotate(v[0]).translate(-(v[1]??0),-(v[2]??0));else if(f==='skewX')m=m.skewX(v[0]);else if(f==='skewY')m=m.skewY(v[0])}return m};
class SVGRect_{constructor(x,y,w,h){this.x=x;this.y=y;this.width=w;this.height=h}}
const lengths=(C,l)=>{for(const n of l.split(' '))defineProperty(C.prototype,n,{get(){return new SVGAnimatedLength(this,n)},enumerable:true,configurable:true})};
class SVGSVGElement extends SVGGraphicsElement{createSVGPoint(){return new DOMPoint}createSVGAngle(){return {value:0,valueInSpecifiedUnits:0,valueAsString:'0',unitType:1}}get zoomAndPan(){return 1}getEnclosureList(){return N.listOf()}checkEnclosure(){return false}unsuspendRedrawAll(){}createSVGRect(){return new SVGRect_(0,0,0,0)}createSVGMatrix(){return identity()}createSVGNumber(){return {value:0}}createSVGLength(){return {value:0}}createSVGTransform(){return new SVGTransform($key,'matrix',[1,0,0,1,0,0])}createSVGTransformFromMatrix(m){const t=this.createSVGTransform();t.setMatrix(m);return t}get viewBox(){const e=this,v=(attr(e,'viewBox')??'').split(/[\s,]+/).map(Number),r=v.length===4?new SVGRect_(...v):null;return {baseVal:r??new SVGRect_(0,0,0,0),animVal:r}}get preserveAspectRatio(){return {baseVal:{align:6,meetOrSlice:1}}}get currentScale(){return 1}get currentTranslate(){return new DOMPoint}getElementById(i){return this.querySelector('#'+N.cssEscape(i))}suspendRedraw(){return 0}unsuspendRedraw(){}forceRedraw(){}pauseAnimations(){}unpauseAnimations(){}animationsPaused(){return false}getCurrentTime(){return N.now()/1000}setCurrentTime(){}getIntersectionList(){return N.listOf()}checkIntersection(){return false}deselectAll(){}}
lengths(SVGSVGElement,'x y width height');
class SVGGeometryElement extends SVGGraphicsElement{get pathLength(){return {baseVal:num(attr(this,'pathLength'))}}_d(){const g=n=>lengthNumber(attr(this,n)??'0');switch(this.localName){case 'path':return attr(this,'d')??'';case 'line':return `M${g('x1')} ${g('y1')}L${g('x2')} ${g('y2')}`;case 'rect':return `M${g('x')} ${g('y')}h${g('width')}v${g('height')}h${-g('width')}z`;case 'circle':case 'ellipse':{const a=this.localName==='circle'?g('r'):g('rx'),b=this.localName==='circle'?a:g('ry');return `M${g('cx')+a} ${g('cy')}A${a} ${b} 0 1 1 ${g('cx')-a} ${g('cy')}A${a} ${b} 0 1 1 ${g('cx')+a} ${g('cy')}z`}default:return 'M'+(attr(this,'points')??'0 0')+(this.localName==='polygon'?'z':'')}}getTotalLength(){return N.pathLength(this._d())}getPointAtLength(l){const p=N.pathPoint(this._d(),num(l));return new DOMPoint(p[0],p[1])}isPointInFill(p){return N.canvasTest(this._d(),p.x,p.y)}isPointInStroke(){return false}}
class SVGPathElement extends SVGGeometryElement{getPathData(){return []}}
class SVGImageElement extends SVGGraphicsElement{get href(){return new SVGAnimatedString(this,this.hasAttribute('href')?'href':'xlink:href')}}lengths(SVGImageElement,'x y width height');
const svgKinds={SVGTransform,SVGTransformList,SVGPointList,SVGElement,SVGGraphicsElement,SVGSVGElement,SVGGeometryElement,SVGPathElement,SVGImageElement,SVGAnimatedString,SVGAnimatedLength,SVGLength};
for(const [n,B,l] of [['SVGGElement',SVGGraphicsElement],['SVGDefsElement',SVGGraphicsElement],['SVGUseElement',SVGGraphicsElement,'x y width height'],['SVGTextContentElement',SVGGraphicsElement],['SVGForeignObjectElement',SVGGraphicsElement,'x y width height'],['SVGAElement',SVGGraphicsElement],['SVGSwitchElement',SVGGraphicsElement],['SVGRectElement',SVGGeometryElement,'x y width height rx ry'],['SVGCircleElement',SVGGeometryElement,'cx cy r'],['SVGEllipseElement',SVGGeometryElement,'cx cy rx ry'],['SVGLineElement',SVGGeometryElement,'x1 y1 x2 y2'],['SVGPolygonElement',SVGGeometryElement],['SVGPolylineElement',SVGGeometryElement],['SVGSymbolElement',SVGGraphicsElement],['SVGMarkerElement',SVGElement],['SVGMaskElement',SVGElement],['SVGPatternElement',SVGElement],['SVGClipPathElement',SVGElement],['SVGGradientElement',SVGElement],['SVGStopElement',SVGElement],['SVGFilterElement',SVGElement],['SVGStyleElement',SVGElement],['SVGScriptElement',SVGElement],['SVGTitleElement',SVGElement],['SVGDescElement',SVGElement],['SVGAnimationElement',SVGElement],['SVGMetadataElement',SVGElement],['SVGViewElement',SVGElement]]){const C={[n]:class extends B{}}[n];if(l)lengths(C,l);svgKinds[n]=C}
for(const [n,B] of [['SVGTextPositioningElement','SVGTextContentElement'],['SVGTextElement','SVGTextPositioningElement'],['SVGTSpanElement','SVGTextPositioningElement'],['SVGTextPathElement','SVGTextContentElement'],['SVGLinearGradientElement','SVGGradientElement'],['SVGRadialGradientElement','SVGGradientElement'],['SVGAnimateElement','SVGAnimationElement'],['SVGAnimateTransformElement','SVGAnimationElement'],['SVGAnimateMotionElement','SVGAnimationElement'],['SVGSetElement','SVGAnimationElement']])svgKinds[n]={[n]:class extends svgKinds[B]{}}[n];
def(svgKinds.SVGTextContentElement.prototype,{getComputedTextLength(){return N.rect(this)[2]},getNumberOfChars(){return this.textContent.length},getSubStringLength(a,n){const t=this.textContent.length;return t?this.getComputedTextLength()*n/t:0},selectSubString(){}});
def(svgKinds.SVGUseElement.prototype,{get href(){return new SVGAnimatedString(this,this.hasAttribute('href')?'href':'xlink:href')}});def(svgKinds.SVGAElement.prototype,{get href(){return new SVGAnimatedString(this,this.hasAttribute('href')?'href':'xlink:href')},get target(){return new SVGAnimatedString(this,'target')}});
for(const [n,l,...c] of [['Blend','mode:UNKNOWN NORMAL MULTIPLY SCREEN DARKEN LIGHTEN OVERLAY COLOR_DODGE COLOR_BURN HARD_LIGHT SOFT_LIGHT DIFFERENCE EXCLUSION HUE SATURATION COLOR LUMINOSITY'],['ColorMatrix','type:UNKNOWN MATRIX SATURATE HUEROTATE LUMINANCETOALPHA'],['ComponentTransfer'],['Composite','operator:UNKNOWN OVER IN OUT ATOP XOR ARITHMETIC'],['ConvolveMatrix','edgemode:UNKNOWN DUPLICATE WRAP NONE'],['DiffuseLighting'],['DisplacementMap','channel:UNKNOWN R G B A'],['DistantLight'],['DropShadow'],['Flood'],['FuncA'],['FuncB'],['FuncG'],['FuncR'],['GaussianBlur','edgemode:UNKNOWN DUPLICATE WRAP NONE'],['Image'],['Merge'],['MergeNode'],['Morphology','operator:UNKNOWN ERODE DILATE'],['Offset'],['PointLight'],['SpecularLighting'],['SpotLight'],['Tile'],['Turbulence','type:UNKNOWN FRACTALNOISE TURBULENCE']]){
    const k=`SVGFE${n}Element`,C={[k]:class extends SVGElement{}}[k];lengths(C,'x y width height');svgKinds[k]=C; // the numbers of their words
    if(l){const [what,words]=l.split(':');constants(C,Object.fromEntries(words.split(' ').map((w,i)=>[`SVG_${k.slice(3,-7).toUpperCase()}_${what.toUpperCase()}_${w}`,i])))}
}
// Attributes of the other elements: lengths, numbers, text, and words that are numbers for scripts.
const svgNumber=(e,n,d)=>({get baseVal(){const v=parseFloat(attr(e,n));return v===v?v:d},set baseVal(v){e.setAttribute(n,v)},get animVal(){return this.baseVal}}),svgWord=(e,n,l,d)=>({get baseVal(){const i=l.indexOf(attr(e,n)??d);return i<0?0:i+1},set baseVal(v){if(l[v-1])e.setAttribute(n,l[v-1])},get animVal(){return this.baseVal}});
for(const [k,l] of Object.entries({LinearGradient:'x1 x2 y1 y2',RadialGradient:'cx cy fr fx fy r',Filter:'x y width height href$ filterUnits!objectBoundingBox primitiveUnits!userSpaceOnUse',Mask:'x y width height maskUnits!objectBoundingBox maskContentUnits!userSpaceOnUse',Pattern:'x y width height href$ patternTransform* patternUnits!objectBoundingBox patternContentUnits!userSpaceOnUse',ClipPath:'transform* clipPathUnits!userSpaceOnUse',Gradient:'href$ gradientTransform* gradientUnits!objectBoundingBox',Marker:'markerWidth markerHeight refX refY',Stop:'offset#0',TextPath:'startOffset href$',TextContent:'textLength',FEOffset:'dx#0 dy#0',FEDropShadow:'dx#2 dy#2',FEDisplacementMap:'scale#0',FEImage:'href$',FETurbulence:'numOctaves#1 seed#0',FESpotLight:'z#0 pointsAtX#0 pointsAtY#0 pointsAtZ#0 specularExponent#1 limitingConeAngle#0',FEPointLight:'z#0',FEDistantLight:'azimuth#0 elevation#0'})){
    const P=svgKinds[`SVG${k}Element`].prototype;for(const t of l.split(' ')){const [,n,w,d]=/^(\w+)(\W?)(.*)$/.exec(t);defineProperty(P,n,{get(){return w==='$'?new SVGAnimatedString(this,this.hasAttribute(n)?n:'xlink:'+n):w==='*'?animated(transformsOf(this,n)):w==='#'?svgNumber(this,n,+d):w==='!'?svgWord(this,n,['userSpaceOnUse','objectBoundingBox'],d):new SVGAnimatedLength(this,n)},enumerable:true,configurable:true})}
}
for(const n in svgKinds)if(/^SVGFE/.test(n)){const P=svgKinds[n].prototype;for(const [k,a] of [['in1','in'],['in2','in2'],['result','result']])defineProperty(P,k,{get(){return new SVGAnimatedString(this,a)},enumerable:true,configurable:true})}
for(const C of [svgKinds.SVGPolygonElement,svgKinds.SVGPolylineElement])def(C.prototype,{get points(){return pointsOf(this,'points')},get animatedPoints(){return this.points}});
def(svgKinds.SVGAnimationElement.prototype,{get targetElement(){const h=attr(this,'href')??attr(this,'xlink:href');return h?.[0]==='#'?D.getElementById(h.slice(1)):this.parentElement},beginElement(){},beginElementAt(){},endElement(){},endElementAt(){},getStartTime(){return 0},getCurrentTime(){return N.now()/1000},getSimpleDuration(){return parseFloat(attr(this,'dur'))||0}});handlers(svgKinds.SVGAnimationElement.prototype,'begin end repeat');
constants(svgKinds.SVGGradientElement,{SVG_SPREADMETHOD_UNKNOWN:0,SVG_SPREADMETHOD_PAD:1,SVG_SPREADMETHOD_REFLECT:2,SVG_SPREADMETHOD_REPEAT:3});
constants(SVGLength,{SVG_LENGTHTYPE_UNKNOWN:0,SVG_LENGTHTYPE_NUMBER:1,SVG_LENGTHTYPE_PERCENTAGE:2,SVG_LENGTHTYPE_EMS:3,SVG_LENGTHTYPE_EXS:4,SVG_LENGTHTYPE_PX:5,SVG_LENGTHTYPE_CM:6,SVG_LENGTHTYPE_MM:7,SVG_LENGTHTYPE_IN:8,SVG_LENGTHTYPE_PT:9,SVG_LENGTHTYPE_PC:10});
const svgByName={};for(const n in svgKinds){const m=/^SVG(.+)Element$/.exec(n);if(m)svgByName[m[1].toLowerCase()]=svgKinds[n].prototype}
svgByName.svg=SVGSVGElement.prototype;
// An SVG element gets its class when a script first meets it.
N.proto(3,SVGElement.prototype);N.proto(17,SVGSVGElement.prototype);N.proto(18,SVGGraphicsElement.prototype);
N.svgNames(svgByName);
class MathMLElement extends Element{}def(MathMLElement.prototype,Common);handlers(MathMLElement.prototype,onAll);
html('HTMLCanvasElement','canvas','width:n=300 height:n=150',{getContext(t,o){return canvasContext(this,str(t),o)},toDataURL(t,q){return canvasURL(this,t,q)},toBlob(f,t,q){if(typeof f!=='function')throw new TypeError("Failed to execute 'toBlob': the callback is not a function");const b=canvasBlob(this,t,q);N.timer(()=>f(b),0)},transferControlToOffscreen(){return offscreenOf(this)},captureStream(){return null}});
handlers(kinds.HTMLCanvasElement.prototype,'contextlost contextrestored');
N.proto(1,HTMLElement.prototype);N.proto(2,HTMLUnknownElement.prototype);
expose({CustomElementRegistry,CustomStateSet,ElementInternals,DOMStringMap,HTMLElement,HTMLUnknownElement,...kinds,ValidityState,...svgKinds,SVGRect:SVGRect_,MathMLElement});
function Image_(w,h){const e=D.createElement('img');if(w!==undefined)e.width=w;if(h!==undefined)e.height=h;return e}
function Option_(text='',value,chosen=false,on=false){const e=D.createElement('option');if(text!=='')e.append(str(text));if(value!==undefined)e.value=value;if(chosen)e.setAttribute('selected','');if(on)e.selected=true;return e}
for(const [n,f,t] of [['Image',Image_,'HTMLImageElement'],['Option',Option_,'HTMLOptionElement']]){defineProperty(f,'name',{value:n});f.prototype=kinds[t].prototype;defineProperty(G,n,{value:f,writable:true,configurable:true})}
