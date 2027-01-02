// The DOM over dom.c: nodes, documents, lists, attributes, ranges, walks,
// mutation observers, parsing and XML.
const HTML='http://www.w3.org/1999/xhtml',SVG='http://www.w3.org/2000/svg',MATHML='http://www.w3.org/1998/Math/MathML';
// Something made once for each object.
const keep=f=>{const m=new WeakMap;return o=>{let v=m.get(o);if(v===undefined)m.set(o,v=f(o));return v}};
class Node extends EventTarget{
    constructor(){super();if(new.target!==Attr)illegal()}
    get baseURI(){return info('base')}get childNodes(){return kids(this)}
    isEqualNode(o){if(!o||o.nodeType!==this.nodeType||o.nodeName!==this.nodeName||o.nodeValue!==this.nodeValue)return false;if(this.nodeType===1){const a=this.getAttributeNames();if(a.length!==o.getAttributeNames().length||a.some(n=>this.getAttribute(n)!==o.getAttribute(n)))return false}let x=this.firstChild,y=o.firstChild;while(x&&y){if(!x.isEqualNode(y))return false;x=x.nextSibling;y=y.nextSibling}return !x&&!y}
    isSameNode(o){return this===o}
    lookupNamespaceURI(p){p||=null;for(let e=this.nodeType===9?this.documentElement:this.nodeType===1?this:this.parentElement;e;e=e.parentElement){if(e.prefix===p&&e.namespaceURI)return e.namespaceURI;const v=e.getAttribute(p?'xmlns:'+p:'xmlns');if(v)return v}return null}
    lookupPrefix(ns){for(let e=this.nodeType===9?this.documentElement:this;e?.nodeType===1;e=e.parentElement)if(e.namespaceURI===ns&&e.prefix)return e.prefix;return null}
    isDefaultNamespace(ns){return this.lookupNamespaceURI(null)===(ns||null)}
}
constants(Node,{ELEMENT_NODE:1,ATTRIBUTE_NODE:2,TEXT_NODE:3,CDATA_SECTION_NODE:4,ENTITY_REFERENCE_NODE:5,ENTITY_NODE:6,PROCESSING_INSTRUCTION_NODE:7,COMMENT_NODE:8,DOCUMENT_NODE:9,DOCUMENT_TYPE_NODE:10,DOCUMENT_FRAGMENT_NODE:11,NOTATION_NODE:12,DOCUMENT_POSITION_DISCONNECTED:1,DOCUMENT_POSITION_PRECEDING:2,DOCUMENT_POSITION_FOLLOWING:4,DOCUMENT_POSITION_CONTAINS:8,DOCUMENT_POSITION_CONTAINED_BY:16,DOCUMENT_POSITION_IMPLEMENTATION_SPECIFIC:32});
def(Node.prototype,N.Node);
const kids=keep(n=>N.list(2,n)),children=keep(n=>N.list(1,n));
const ParentNode={get children(){return children(this)}};
def(ParentNode,N.Parent);

class CharacterData extends Node{
    get length(){return this.data.length}
    substringData(a,n){const d=this.data;if(a>>>0>d.length)fail('IndexSizeError','The offset is too big');return d.substr(a>>>0,n>>>0)}
    appendData(t){this.data+=t}insertData(a,t){this.replaceData(a,0,t)}deleteData(a,n){this.replaceData(a,n,'')}
    replaceData(a,n,t){const d=this.data;a>>>=0;if(a>d.length)fail('IndexSizeError','The offset is too big');moved(this,a,Math.min(n>>>0,d.length-a),str(t).length);this.data=d.slice(0,a)+t+d.slice(a+(n>>>0))}
}
def(CharacterData.prototype,N.Text,N.Child,N.Sibling);
class Text extends CharacterData{
    constructor(t=''){return D.createTextNode(t)}
    splitText(a){const d=this.data;a>>>=0;if(a>d.length)fail('IndexSizeError','The offset is too big');const t=this.ownerDocument.createTextNode(d.slice(a));if(this.parentNode)this.parentNode.insertBefore(t,this.nextSibling);for(const r of ranges())r._split(this,a,t);this.data=d.slice(0,a);return t}
    get wholeText(){let a=this,t='';while(a.previousSibling?.nodeType===3)a=a.previousSibling;for(;a?.nodeType===3;a=a.nextSibling)t+=a.data;return t}
    get assignedSlot(){return slotOf(this,true)}
}
class CDATASection extends Text{constructor(){illegal()}}
class Comment extends CharacterData{constructor(t=''){return D.createComment(t)}}
class ProcessingInstruction extends CharacterData{get target(){return this.nodeName}get sheet(){return null}}
class DocumentType extends Node{get name(){return this.nodeName}get publicId(){return N.doctypeInfo(this)[0]}get systemId(){return N.doctypeInfo(this)[1]}}
def(DocumentType.prototype,N.Child);
class DocumentFragment extends Node{constructor(){return D.createDocumentFragment()}}
def(DocumentFragment.prototype,ParentNode,N.Id);

// ---- lists ----
class NodeList{constructor(){illegal()}}
def(NodeList.prototype,N.List);listLike(NodeList.prototype);
class RadioNodeList extends NodeList{get value(){for(const e of this)if(e.type==='radio'&&e.checked)return e.getAttribute('value')??'on';return ''}set value(v){for(const e of this)if(e.type==='radio'&&(e.getAttribute('value')??'on')===str(v)){e.checked=true;break}}}
class HTMLCollection{constructor(){illegal()}}
def(HTMLCollection.prototype,N.List,N.Named);hide(HTMLCollection.prototype,{[Symbol.iterator]:Array.prototype.values});
class HTMLFormControlsCollection extends HTMLCollection{namedItem(n){return this[n]??null}}
class HTMLOptionsCollection extends HTMLCollection{
    get length(){return Object.getOwnPropertyDescriptor(HTMLCollection.prototype,'length').get.call(this)}set length(n){const s=this._select;while(this.length>n)this[this.length-1].remove();while(this.length<n)s.append(D.createElement('option'))}
    get _select(){return optionOwner.get(this)}get selectedIndex(){return this._select.selectedIndex}set selectedIndex(v){this._select.selectedIndex=v}add(o,b){this._select.add(o,b)}remove(i){this._select.remove(i)}
}
const optionOwner=new WeakMap;

// ---- attributes ----
class Attr extends Node{
    #o;#n;#v;#ns;
    constructor(o,n,v,ns){if(!open_)illegal();open_=false;super();this.#o=o;this.#n=n;this.#v=v;this.#ns=ns??null}
    get name(){return this.#n}get localName(){const i=this.#n.indexOf(':');return i<0?this.#n:this.#n.slice(i+1)}get prefix(){const i=this.#n.indexOf(':');return i<0?null:this.#n.slice(0,i)}get namespaceURI(){return this.#ns??(this.#n.startsWith('xlink:')?'http://www.w3.org/1999/xlink':this.#n.startsWith('xml:')?'http://www.w3.org/XML/1998/namespace':null)}
    get value(){return this.#o?this.#o.getAttribute(this.#n)??this.#v:this.#v}set value(v){this.#v=str(v);this.#o?.setAttribute(this.#n,this.#v)}get ownerElement(){return this.#o}get specified(){return true}
    get nodeType(){return 2}get nodeName(){return this.#n}get nodeValue(){return this.value}set nodeValue(v){this.value=v}get textContent(){return this.value}set textContent(v){this.value=v}get ownerDocument(){return this.#o?.ownerDocument??D}
    get parentNode(){return null}get parentElement(){return null}get firstChild(){return null}get lastChild(){return null}get nextSibling(){return null}get previousSibling(){return null}get isConnected(){return false}cloneNode(){return newAttr(null,this.#n,this.value,this.#ns)}
    _own(o){if(!o)this.#v=this.value;this.#o=o}
}
const newAttr=(o,n,v,ns)=>{open_=true;return new Attr(o,n,v,ns)};
const attrsOf=keep(()=>new Map);
const attrNode=(e,n)=>{if(!e.hasAttribute(n))return null;const m=attrsOf(e);if(e.namespaceURI===HTML)n=n.toLowerCase();let a=m.get(n);if(!a||a.ownerElement!==e)m.set(n,a=newAttr(e,n,''));return a};
class NamedNodeMap{
    #e;constructor(e){if(!open_)illegal();open_=false;this.#e=e}
    get length(){return this.#e.getAttributeNames().length}item(i){const n=this.#e.getAttributeNames()[i];return n===undefined?null:attrNode(this.#e,n)}getNamedItem(n){return attrNode(this.#e,str(n))}getNamedItemNS(ns,n){return this.#e.getAttributeNodeNS(ns,n)}
    setNamedItem(a){return this.#e.setAttributeNode(a)}setNamedItemNS(a){return this.#e.setAttributeNode(a)}removeNamedItem(n){const a=attrNode(this.#e,str(n));if(!a)fail('NotFoundError','There is no such attribute');return this.#e.removeAttributeNode(a)}removeNamedItemNS(ns,n){return this.removeNamedItem(n)}
}
indexed(NamedNodeMap.prototype,function(i){return this.item(i)??undefined});hide(NamedNodeMap.prototype,{[Symbol.iterator]:Array.prototype.values});
const attributeMap=keep(e=>{open_=true;return new NamedNodeMap(e)});
class DOMTokenList{
    #e;#n;#ok;constructor(e,n,ok){if(!open_)illegal();open_=false;this.#e=e;this.#n=n;this.#ok=ok}
    get value(){return this.#e.getAttribute(this.#n)??''}set value(v){this.#e.setAttribute(this.#n,v)}get length(){return this.#words().length}
    #words(){const v=this.#e.getAttribute(this.#n);return v?[...new Set(v.split(/[ \t\n\f\r]+/).filter(Boolean))]:[]}
    item(i){return this.#words()[i]??null}contains(t){return N.token(this.#e,this.#n,str(t),0)}
    add(...l){for(const t of l)N.token(this.#e,this.#n,str(t),1)}remove(...l){for(const t of l)N.token(this.#e,this.#n,str(t),2)}
    toggle(t,f){t=str(t);if(f===undefined){const h=N.token(this.#e,this.#n,t,0);N.token(this.#e,this.#n,t,h?2:1);return !h}N.token(this.#e,this.#n,t,f?1:2);return !!f}
    replace(a,b){const w=this.#words(),i=w.indexOf(str(a));if(i<0)return false;w[i]=str(b);this.value=[...new Set(w)].join(' ');return true}supports(t){if(!this.#ok)throw new TypeError('This list has no known words');return this.#ok.includes(str(t).toLowerCase())}toString(){return this.value}
}
listLike(DOMTokenList.prototype);indexed(DOMTokenList.prototype,function(i){return this.item(i)??undefined});
const tokens=(n,ok)=>keep(e=>{open_=true;return new DOMTokenList(e,n,ok)});
const classes=tokens('class'),parts=tokens('part');

// ---- elements ----
class DOMRectReadOnly{
    constructor(x=0,y=0,width=0,height=0){defineProperties(this,{_:{value:[+x,+y,+width,+height]}})}
    get x(){return this._[0]}get y(){return this._[1]}get width(){return this._[2]}get height(){return this._[3]}get left(){const r=this._;return Math.min(r[0],r[0]+r[2])}get right(){const r=this._;return Math.max(r[0],r[0]+r[2])}get top(){const r=this._;return Math.min(r[1],r[1]+r[3])}get bottom(){const r=this._;return Math.max(r[1],r[1]+r[3])}
    toJSON(){const {x,y,width,height,top,right,bottom,left}=this;return {x,y,width,height,top,right,bottom,left}}static fromRect(r={}){return new this(r.x,r.y,r.width,r.height)}
}
class DOMRect extends DOMRectReadOnly{get x(){return this._[0]}set x(v){this._[0]=+v}get y(){return this._[1]}set y(v){this._[1]=+v}get width(){return this._[2]}set width(v){this._[2]=+v}get height(){return this._[3]}set height(v){this._[3]=+v}}
class DOMRectList extends Array{item(i){return this[i]??null}static get [Symbol.species](){return Array}}
const rectList=l=>{const r=new DOMRectList;for(let i=0;i<l.length;i+=4)r.push(new DOMRect(l[i],l[i+1],l[i+2],l[i+3]));return r};
const scrollArgs=(a,x,y)=>a.length===1&&typeof a[0]==='object'&&a[0]?[a[0].left===undefined?x:num(a[0].left),a[0].top===undefined?y:num(a[0].top)]:[num(a[0]),num(a[1])];
const closedShadows=new WeakSet,slotNames='article aside blockquote body div footer h1 h2 h3 h4 h5 h6 header main nav p section span'.split(' ');
const slotOf=(n,open)=>{const p=n.parentElement;if(!p)return null;const s=N.shadow(p);if(!s||open&&closedShadows.has(s))return null;return N.slotOf(n)};
class Element extends Node{
    get attributes(){return attributeMap(this)}hasAttributes(){return this.getAttributeNames().length>0}get classList(){return classes(this)}set classList(v){this.className=v}get part(){return parts(this)}set part(v){this.setAttribute('part',v)}
    getAttributeNode(n){return attrNode(this,str(n))}getAttributeNodeNS(ns,n){return attrNode(this,nsName(this,ns,n))}
    setAttributeNode(a){const o=a.ownerElement;if(o&&o!==this)fail('InUseAttributeError','The attribute belongs to another element');const n=a.name,v=a.value,old=attrNode(this,n);if(old===a)return a;old?._own(null);this.setAttribute(n,v);a._own(this);attrsOf(this).set(n,a);return old}setAttributeNodeNS(a){return this.setAttributeNode(a)}
    removeAttributeNode(a){if(a.ownerElement!==this)fail('NotFoundError','The attribute belongs to another element');const n=a.name;a._own(null);attrsOf(this).delete(n);this.removeAttribute(n);return a}
    getAttributeNS(ns,n){return this.getAttribute(nsName(this,ns,n))}hasAttributeNS(ns,n){return this.hasAttribute(nsName(this,ns,n))}setAttributeNS(ns,n,v){n=str(n);const i=n.indexOf(':');if(ns!=null&&i>0&&this.hasAttribute(n.slice(i+1))&&0)n=n.slice(i+1);this.setAttribute(n,v)}removeAttributeNS(ns,n){this.removeAttribute(nsName(this,ns,n))}
    getElementsByTagName(n){return N.list(3,this,str(n))}getElementsByTagNameNS(ns,n){return N.list(3,this,str(n))}getElementsByClassName(n){return N.list(4,this,str(n))}
    getBoundingClientRect(){const r=N.rect(this);return new DOMRect(r[0],r[1],r[2],r[3])}getClientRects(){return rectList(N.rects(this))}
    scrollTo(...a){const [x,y]=scrollArgs(a);N.scrollTo(this,x,y)}scroll(...a){this.scrollTo(...a)}scrollBy(...a){const [x,y]=scrollArgs(a,0,0);N.scrollTo(this,this.scrollLeft+x,this.scrollTop+y)}
    scrollIntoView(a){const b=a===undefined||a===true?'start':a===false?'end':a?.block??'start';N.reveal(this,{nearest:0,start:1,center:2,end:3}[b]??1)}scrollIntoViewIfNeeded(){N.reveal(this,0)}
    attachShadow(o){if(!o||o.mode!=='open'&&o.mode!=='closed')throw new TypeError('The mode of a shadow root is open or closed');const n=this.localName;if(this.namespaceURI!==HTML||!slotNames.includes(n)&&!n.includes('-'))fail('NotSupportedError',`<${n}> can't have a shadow root`);const s=N.attachShadow(this);if(o.mode==='closed')closedShadows.add(s);shadowOptions.set(s,o);return s}
    get shadowRoot(){const s=N.shadow(this);return s&&!closedShadows.has(s)?s:null}get slot(){return this.getAttribute('slot')??''}set slot(v){this.setAttribute('slot',v)}get assignedSlot(){return slotOf(this,true)}
    requestFullscreen(){if(!this.isConnected||!info('activated')){N.timer(()=>dispatch(this,new Event('fullscreenerror',{bubbles:true}),true),0);return Promise.reject(new TypeError('The element can\'t fill the screen now'))}N.setFullscreen(this);N.timer(()=>{dispatch(this,new Event('fullscreenchange',{bubbles:true}),true);dispatch(G,new UIEvent('resize'),true)},0);return Promise.resolve()}webkitRequestFullscreen(){return this.requestFullscreen()}requestPointerLock(){return Promise.reject(new DOMException('The pointer can\'t be locked','NotSupportedError'))}
    setPointerCapture(){captured=this}releasePointerCapture(){captured=null}hasPointerCapture(){return captured===this}
    checkVisibility(o={}){if(!this.isConnected)return false;for(let e=this;e;e=e.parentElement??N.host(e.getRootNode()))if(N.computed(e,0,'display')==='none')return false;if((o.checkVisibilityCSS||o.visibilityProperty)&&N.computed(this,0,'visibility')!=='visible')return false;if(o.checkOpacity||o.opacityProperty)for(let e=this;e;e=e.parentElement)if(N.computed(e,0,'opacity')==='0')return false;return true}
    setHTMLUnsafe(t){this.innerHTML=t}getHTML(){return this.innerHTML}moveBefore(n,b){this.insertBefore(n,b)}computedStyleMap(){const s=getComputedStyle(this);return {get:n=>{const v=s.getPropertyValue(n);return v?new CSSStyleValue(v):null},has:n=>s.getPropertyValue(n)!=='',getAll:n=>[new CSSStyleValue(s.getPropertyValue(n))]}}
}
const shadowOptions=new WeakMap;
function nsName(e,ns,n){n=str(n);if(ns==null)return n;for(const k of e.getAttributeNames()){const i=k.indexOf(':');if(k.slice(i+1)===n&&(i<0||{'http://www.w3.org/1999/xlink':'xlink','http://www.w3.org/XML/1998/namespace':'xml','http://www.w3.org/2000/xmlns/':'xmlns'}[ns]===k.slice(0,i)||e.lookupNamespaceURI(k.slice(0,i))===ns))return k}return n}
def(Element.prototype,N.Element,N.Class,N.Child,N.Sibling,ParentNode);
def(Element.prototype,N.Inner);
for(const n of 'activeDescendantElement atomic autoComplete brailleLabel brailleRoleDescription busy checked colCount colIndex colIndexText colSpan current description disabled expanded hasPopup hidden invalid keyShortcuts label level live modal multiLine multiSelectable orientation placeholder posInSet pressed readOnly relevant required roleDescription rowCount rowIndex rowIndexText rowSpan selected setSize sort valueMax valueMin valueNow valueText'.split(' ')){const a='aria-'+n.toLowerCase();defineProperty(Element.prototype,'aria'+n[0].toUpperCase()+n.slice(1),{get(){return this.getAttribute(a)},set(v){if(v==null)this.removeAttribute(a);else this.setAttribute(a,v)},enumerable:true,configurable:true})}
defineProperty(Element.prototype,'role',{get(){return this.getAttribute('role')},set(v){if(v==null)this.removeAttribute('role');else this.setAttribute('role',v)},enumerable:true,configurable:true});
handlers(Element.prototype,'fullscreenchange fullscreenerror beforecopy beforecut beforepaste');
class ShadowRoot extends DocumentFragment{
    constructor(){illegal()}get host(){return N.host(this)}get mode(){return closedShadows.has(this)?'closed':'open'}get delegatesFocus(){return !!shadowOptions.get(this)?.delegatesFocus}get slotAssignment(){return shadowOptions.get(this)?.slotAssignment??'named'}get clonable(){return false}get serializable(){return false}
    get activeElement(){let e=N.active(D);while(e&&e.getRootNode()!==this)e=N.host(e.getRootNode());return e}get fullscreenElement(){return null}get pointerLockElement(){return null}get styleSheets(){return sheetsOf(this)}get adoptedStyleSheets(){return adopted(this)}set adoptedStyleSheets(v){adopt(this,v)}elementFromPoint(x,y){return N.atPoint(this.host,x,y)}elementsFromPoint(x,y){return stackAt(this,x,y)}getSelection(){return selection}getAnimations(){return []}setHTMLUnsafe(t){this.innerHTML=t}getHTML(){return this.innerHTML}
}
def(ShadowRoot.prototype,N.Inner);handlers(ShadowRoot.prototype,'slotchange');
const stackAt=(r,x,y)=>{const l=[];for(let e=N.atPoint(r===D?D:r.host,x,y);e;e=e.parentElement)l.push(e);return l};

// ---- documents ----
// document.execCommand(): what is typed into the focused field or into the selection inside an element with contenteditable.
const editWords={inserttext:1,inserthtml:0,insertlinebreak:0,insertparagraph:0,delete:2,forwarddelete:3,undo:4,redo:5,createlink:0,unlink:0,formatblock:0,removeformat:0},editTags={bold:'b,strong',italic:'i,em',underline:'u',strikethrough:'strike,s,del',subscript:'sub',superscript:'sup'};
function command(doc,c,v){
    const el=doc.activeElement,all=c==='selectall',word=all?0:editWords[c];if(el?.localName==='input'||el?.localName==='textarea')return (all||word>0)&&N.fieldCommand(el,word,c==='inserttext'?str(v):'');
    if(all){selection.selectAllChildren(el?.isContentEditable?el:doc.body);return true}const tags=editTags[c];if(!tags&&!(c in editWords)||!selection.rangeCount)return false;
    const r=selection.getRangeAt(0),at=r.commonAncestorContainer,host=at.nodeType===1?at:at.parentElement;if(!host?.isContentEditable&&doc.designMode!=='on')return false;
    const kind={inserttext:'insertText',insertlinebreak:'insertLineBreak',insertparagraph:'insertParagraph',delete:'deleteContentBackward',forwarddelete:'deleteContentForward',bold:'formatBold',italic:'formatItalic',underline:'formatUnderline',strikethrough:'formatStrikeThrough',subscript:'formatSubscript',superscript:'formatSuperscript',createlink:'insertLink'}[c]??'',data=c==='inserttext'?str(v):null,say=(t,cancelable)=>dispatch(host,new InputEvent(t,{bubbles:true,cancelable,inputType:kind,data}),true);
    const put=f=>{const last=f.nodeType===11?f.lastChild:f;r.deleteContents();r.insertNode(f);if(last){r.setStartAfter(last);r.collapse(true);if(last.nodeType===3){r.setStart(last,last.data.length);r.collapse(true)}}selection.removeAllRanges();selection.addRange(r)},unwrap=e=>e.replaceWith(...e.childNodes);
    if(tags){const inside=host.closest(tags);if(inside&&host.isContentEditable)unwrap(inside);else{const w=doc.createElement(tags.split(',')[0]);w.append(r.extractContents());if(!w.firstChild)w.append('');for(const e of [...w.querySelectorAll(tags)])unwrap(e);r.insertNode(w);r.selectNodeContents(w);selection.removeAllRanges();selection.addRange(r)}}
    else switch(c){case 'inserttext':put(doc.createTextNode(data));break;case 'inserthtml':put(r.createContextualFragment(str(v)));break;case 'insertlinebreak':case 'insertparagraph':put(doc.createElement('br'));break;
        case 'delete':case 'forwarddelete':if(r.collapsed)selection.modify?.('extend',c==='delete'?'backward':'forward','character');selection.rangeCount&&selection.getRangeAt(0).deleteContents();break;
        case 'createlink':{const a=doc.createElement('a');a.href=str(v);a.append(r.extractContents());r.insertNode(a);break}case 'unlink':{const a=host.closest('a');if(a)unwrap(a);break}
        case 'formatblock':{const b=host.closest('p,h1,h2,h3,h4,h5,h6,pre,blockquote,div:not([contenteditable])'),w=doc.createElement(str(v).replace(/[<>]/g,''));if(b&&b.isContentEditable){w.append(...b.childNodes);b.replaceWith(w)}else{w.append(r.extractContents());r.insertNode(w)}break}
        case 'removeformat':{const f=doc.createTextNode(r.toString());put(f);break}default:return false}
    say('input',false);return true;
}
class Document extends Node{
    constructor(){return N.newDocument()}
    get documentElement(){let n=this.firstElementChild;return n}get doctype(){for(let n=this.firstChild;n;n=n.nextSibling)if(n.nodeType===10)return n;return null}
    get head(){for(let e=this.documentElement?.firstElementChild;e;e=e.nextElementSibling)if(e.localName==='head')return e;return null}
    get body(){for(let e=this.documentElement?.firstElementChild;e;e=e.nextElementSibling)if(e.localName==='body'||e.localName==='frameset')return e;return null}set body(v){const b=this.body;if(b)b.replaceWith(v);else this.documentElement.append(v)}
    get title(){const t=this.documentElement?.namespaceURI===SVG?this.documentElement.querySelector(':scope > title'):this.getElementsByTagName('title')[0];return t?t.textContent.replace(/[ \t\n\f\r]+/g,' ').trim():''}set title(v){let t=this.getElementsByTagName('title')[0];if(!t){if(!this.head)return;t=this.createElement('title');this.head.append(t)}t.textContent=v}
    get defaultView(){return this===D?G:null}get location(){return this===D?location:null}set location(v){location.href=v}get URL(){return this===D?info('url'):'about:blank'}get documentURI(){return this.URL}get domain(){return this===D?location.hostname:''}set domain(v){}get referrer(){return this===D?info('referrer'):''}get cookie(){return N.cookie()}set cookie(v){N.setCookie(str(v))}
    get characterSet(){return info('charset')}get charset(){return info('charset')}get inputEncoding(){return info('charset')}get contentType(){return this===D?info('type'):documentTypes.get(this)??'text/html'}get compatMode(){return info('quirks')?'BackCompat':'CSS1Compat'}get readyState(){return this===D?info('ready'):'complete'}get lastModified(){const d=new Date,p=n=>str(n).padStart(2,'0');return `${p(d.getMonth()+1)}/${p(d.getDate())}/${d.getFullYear()} ${p(d.getHours())}:${p(d.getMinutes())}:${p(d.getSeconds())}`}
    get currentScript(){return this===D?info('current'):null}get activeElement(){return this===D?N.active(this):this.body}hasFocus(){return info('focused')}get visibilityState(){return info('visible')?'visible':'hidden'}get hidden(){return !info('visible')}get webkitHidden(){return this.hidden}get webkitVisibilityState(){return this.visibilityState}get prerendering(){return false}get wasDiscarded(){return false}
    get forms(){return lists(this,9)}get images(){return lists(this,8)}get links(){return lists(this,6)}get anchors(){return lists(this,7)}get scripts(){return lists(this,10)}get embeds(){return lists(this,11)}get plugins(){return lists(this,11)}get applets(){return N.list(3,this,'applet')}
    getElementsByTagName(n){return N.list(3,this,str(n))}getElementsByTagNameNS(ns,n){return N.list(3,this,str(n))}getElementsByClassName(n){return N.list(4,this,str(n))}getElementsByName(n){return N.list(5,this,str(n))}
    get scrollingElement(){return info('quirks')?this.body:this.documentElement}get designMode(){return designed?'on':'off'}set designMode(v){designed=str(v).toLowerCase()==='on';if(this.body)this.body.contentEditable=designed?'true':'inherit'}get dir(){return this.documentElement?.dir??''}set dir(v){if(this.documentElement)this.documentElement.dir=v}
    get styleSheets(){return sheetsOf(this)}get adoptedStyleSheets(){return adopted(this)}set adoptedStyleSheets(v){adopt(this,v)}get fonts(){return fontSet}get implementation(){return implementationOf(this)}get timeline(){return timeline}get rootElement(){const e=this.documentElement;return e?.localName==='svg'?e:null}
    get fullscreenElement(){return info('fullscreen')}get webkitCurrentFullScreenElement(){return info('fullscreen')}get webkitIsFullScreen(){return !!info('fullscreen')}webkitCancelFullScreen(){D.exitFullscreen()}get xmlVersion(){return null}get xmlEncoding(){return null}get xmlStandalone(){return false}get webkitFullscreenElement(){return info('fullscreen')}get fullscreenEnabled(){return true}get webkitFullscreenEnabled(){return true}exitFullscreen(){const e=info('fullscreen');N.setFullscreen(null);if(e)N.timer(()=>dispatch(e,new Event('fullscreenchange',{bubbles:true}),true),0);return Promise.resolve()}webkitExitFullscreen(){return this.exitFullscreen()}get pointerLockElement(){return null}exitPointerLock(){}get pictureInPictureElement(){return null}get pictureInPictureEnabled(){return false}
    createAttribute(n){return newAttr(null,str(n).toLowerCase(),'')}createAttributeNS(ns,n){return newAttr(null,str(n),'',ns)}
    createEvent(k){k=str(k).toLowerCase();const C={event:Event,events:Event,htmlevents:Event,svgevents:Event,uievent:UIEvent,uievents:UIEvent,mouseevent:MouseEvent,mouseevents:MouseEvent,customevent:CustomEvent,keyboardevent:KeyboardEvent,focusevent:FocusEvent,messageevent:MessageEvent,compositionevent:CompositionEvent,storageevent:StorageEvent,hashchangeevent:HashChangeEvent,beforeunloadevent:BeforeUnloadEvent,dragevent:DragEvent,touchevent:TouchEvent,textevent:CompositionEvent}[k];if(!C)fail('NotSupportedError',`The event ${k} is not known`);return new C('')}
    createRange(){return new Range}createTreeWalker(r,w,f){return new TreeWalker($key,r,w,f)}createNodeIterator(r,w,f){return new NodeIterator($key,r,w,f)}
    write(...a){N.write(a.join(''))}writeln(...a){N.write(a.join('')+'\n')}open(){N.reopen();return this}close(){}
    elementFromPoint(x,y){return N.atPoint(this,x,y)}elementsFromPoint(x,y){return stackAt(this,x,y)}caretRangeFromPoint(){return null}caretPositionFromPoint(){return null}getSelection(){return this===D?selection:null}getAnimations(){return [...running]}
    execCommand(c,_,v){c=str(c).toLowerCase();if(c==='copy'||c==='cut'){const e=this.activeElement,t=e&&'selectionStart' in e&&e.selectionStart!==null?e.value.slice(e.selectionStart,e.selectionEnd):N.selectedText(),d=new DataTransfer,ev=new eventKinds.ClipboardEvent(c,{bubbles:true,cancelable:true,clipboardData:d});if(!dispatch(e??this,ev,true)){const own=d.getData('text/plain');if(own)N.copy(own);return true}if(!t)return false;N.copy(t);return true}return command(this,c,v)}
    queryCommandSupported(c){c=str(c).toLowerCase();return c==='copy'||c==='cut'||c==='selectall'||c in editWords||c in editTags}queryCommandEnabled(c){return this.queryCommandSupported(c)}queryCommandState(c){const n=selection.anchorNode,g=editTags[str(c).toLowerCase()];return !!g&&!!(n?.nodeType===1?n:n?.parentElement)?.closest(g)}queryCommandValue(){return ''}queryCommandIndeterm(){return false}
    evaluate(e,n,r,t){return xpath(e,n,t)}createExpression(e){return {evaluate:(n,t)=>xpath(e,n,t)}}createNSResolver(n){return n}
    startViewTransition(f){const c=typeof f==='function'?f:f?.update,done=Promise.resolve().then(()=>c?.());return {updateCallbackDone:done,ready:done.then(noop),finished:done.then(noop),skipTransition:noop,types:new Set}}
    requestStorageAccess(){return Promise.resolve()}hasStorageAccess(){return Promise.resolve(true)}clear(){}captureEvents(){}releaseEvents(){}get vlinkColor(){return ''}get linkColor(){return ''}get bgColor(){return this.body?.getAttribute('bgcolor')??''}get fgColor(){return ''}get alinkColor(){return ''}
    createElement(n,o){const e=makeElement.call(this,n);if(defined.size){const k=o?.is??e.localName;if(defined.has(k)){if(o?.is)e.setAttribute('is',k);upgrade(e)}}return e}
    createElementNS(ns,n,o){if(ns===HTML&&!str(n).includes(':'))return this.createElement(n,o);return makeElementNS.call(this,ns,n)}
}
let designed=false;
const makeElement=N.Document.createElement,makeElementNS=N.Document.createElementNS,documentTypes=new WeakMap,$key=Symbol();
delete N.Document.createElement;delete N.Document.createElementNS;
const listCache=new WeakMap,lists=(d,k)=>{let m=listCache.get(d);if(!m)listCache.set(d,m=[]);return m[k]??=N.list(k,d)};
def(Document.prototype,N.Document,ParentNode,N.Id);
handlers(Document.prototype,onAll+' readystatechange visibilitychange freeze resume fullscreenchange fullscreenerror webkitfullscreenchange pointerlockchange pointerlockerror prerenderingchange search beforecopy beforecut beforepaste');
class HTMLDocument extends Document{}
class XMLDocument extends Document{}
class DOMImplementation{
    #d;constructor(k,d){if(k!==$key)illegal();this.#d=d}hasFeature(){return true}createDocumentType(n,p,s){return N.doctype(str(n),str(p),str(s))}
    createHTMLDocument(t){const d=N.newDocument(`<!DOCTYPE html><html><head>${t===undefined?'':'<title></title>'}</head><body></body></html>`);if(t!==undefined)d.title=str(t);return d}
    createDocument(ns,n,t){const d=N.newDocument();documentTypes.set(d,'application/xml');setPrototypeOf(d,XMLDocument.prototype);if(t)d.appendChild(t);if(n)d.appendChild(makeElementNS.call(d,ns,n));return d}
}
const implementationOf=keep(d=>new DOMImplementation($key,d));
class DOMParser{
    parseFromString(t,type){t=str(t);if(type==='text/html')return N.newDocument(t);if(!/^(text|application)\/(xml|xhtml\+xml)$|^image\/svg\+xml$/.test(type))throw new TypeError('This type can\'t be parsed');const d=N.newDocument();documentTypes.set(d,type);setPrototypeOf(d,XMLDocument.prototype);try{readXML(d,t)}catch(x){while(d.firstChild)d.removeChild(d.firstChild);const e=makeElementNS.call(d,'http://www.mozilla.org/newlayout/xml/parsererror.xml','parsererror');e.textContent=x.message;d.appendChild(e)}return d}
}
const entities={lt:'<',gt:'>',amp:'&',quot:'"',apos:"'",nbsp:'\xa0'};
const unescapeXML=t=>t.includes('&')?t.replace(/&(#x[\da-f]+|#\d+|\w+);/gi,(m,k)=>k[0]==='#'?String.fromCodePoint(k[1]==='x'||k[1]==='X'?parseInt(k.slice(2),16):+k.slice(1)):entities[k]??m):t;
function readXML(d,t){
    const re=/<!--([\s\S]*?)-->|<!\[CDATA\[([\s\S]*?)\]\]>|<\?([\w:.-]+)\s*([\s\S]*?)\?>|<!DOCTYPE\s+([^\s>\[]+)[^>\[]*(?:\[[\s\S]*?\])?[^>]*>|<\/([^\s>]+)\s*>|<([^\s\/>]+)((?:\s+[^\s=>\/]+\s*=\s*(?:"[^"]*"|'[^']*'))*)\s*(\/?)>|([^<]+)/gy;
    const stack=[{node:d,ns:{xml:'http://www.w3.org/XML/1998/namespace',xlink:'http://www.w3.org/1999/xlink'}}];let m,at=0;
    while(at<t.length){
        re.lastIndex=at;m=re.exec(t);if(!m)throw new SyntaxError('error on line '+(t.slice(0,at).split('\n').length));
        at=re.lastIndex;const top=stack.at(-1);
        if(m[1]!==undefined)top.node.appendChild(d.createComment(m[1]));else if(m[2]!==undefined)top.node.appendChild(d.createCDATASection(m[2]));else if(m[3]){if(m[3].toLowerCase()!=='xml')top.node.appendChild(d.createProcessingInstruction(m[3],m[4]))}
        else if(m[5]){if(stack.length>1)throw new SyntaxError('a misplaced DOCTYPE')}
        else if(m[6]){if(stack.length<2||top.name!==m[6])throw new SyntaxError(`Opening and ending tag mismatch: ${top.name??''} and ${m[6]}`);stack.pop()}
        else if(m[7]){
            const ns=create(top.ns),attrs=[];if(m[8])for(const a of m[8].matchAll(/([^\s=]+)\s*=\s*(?:"([^"]*)"|'([^']*)')/g)){const v=unescapeXML(a[2]??a[3]);attrs.push([a[1],v]);if(a[1]==='xmlns')ns['']=v;else if(a[1].startsWith('xmlns:'))ns[a[1].slice(6)]=v}
            const i=m[7].indexOf(':'),p=i<0?'':m[7].slice(0,i);if(p&&!ns[p])throw new SyntaxError(`Namespace prefix ${p} is not defined`);if(stack.length===1&&d.documentElement)throw new SyntaxError('Extra content at the end of the document');
            const e=makeElementNS.call(d,ns[p]||null,m[7]);for(const [k,v] of attrs)e.setAttribute(k,v);top.node.appendChild(e);if(!m[9])stack.push({node:e,ns,name:m[7]});
        }else if(stack.length>1)top.node.appendChild(d.createTextNode(unescapeXML(m[10])));else if(m[10].trim())throw new SyntaxError('Text outside of the root element');
    }
    if(stack.length>1)throw new SyntaxError(`The element ${stack.at(-1).name} is not closed`);if(!d.documentElement)throw new SyntaxError('Document is empty');
}
const escapeText=t=>t.replace(/[&<>]/g,c=>({'&':'&amp;','<':'&lt;','>':'&gt;'}[c])),escapeAttr=t=>t.replace(/[&<>"\t\n\r]/g,c=>({'&':'&amp;','<':'&lt;','>':'&gt;','"':'&quot;','\t':'&#9;','\n':'&#10;','\r':'&#13;'}[c]));
function writeXML(n,ns){
    switch(n.nodeType){
    case 1:{let t='<'+(n.prefix?n.nodeName:n.localName);const own=n.prefix?ns:n.namespaceURI;if(!n.prefix&&own!==ns&&!n.hasAttribute('xmlns'))t+=` xmlns="${escapeAttr(own??'')}"`;for(const k of n.getAttributeNames())t+=` ${k}="${escapeAttr(n.getAttribute(k))}"`;const c=n.localName==='template'&&n.content?n.content:n;if(!c.firstChild)return t+(n.namespaceURI===HTML&&!/^(area|base|br|col|embed|hr|img|input|link|meta|param|source|track|wbr)$/.test(n.localName)?`></${n.nodeName.toLowerCase()}>`:n.namespaceURI===HTML?' />':'/>');t+='>';for(let k=c.firstChild;k;k=k.nextSibling)t+=writeXML(k,own);return t+`</${n.prefix?n.nodeName:n.localName}>`}
    case 3:return escapeText(n.data);case 4:return `<![CDATA[${n.data}]]>`;case 7:return `<?${n.target} ${n.data}?>`;case 8:return `<!--${n.data}-->`;case 10:return `<!DOCTYPE ${n.name}${n.publicId?` PUBLIC "${n.publicId}" "${n.systemId}"`:n.systemId?` SYSTEM "${n.systemId}"`:''}>`;
    default:{let t='';for(let k=n.firstChild;k;k=k.nextSibling)t+=writeXML(k,ns);return t}
    }
}
class XMLSerializer{serializeToString(n){return writeXML(n,null)}}

// ---- ranges ----
const indexOf=n=>{let i=0;while((n=n.previousSibling))i++;return i},lengthOf=n=>n.nodeType===10?0:'data' in n?n.data.length:n.childNodes.length;
const before=(a,i,b,j)=>{ // <0: the first point comes earlier
    if(a===b)return i-j;
    const p=a.compareDocumentPosition(b);
    if(p&16){let c=b;while(c.parentNode!==a)c=c.parentNode;return indexOf(c)<i?1:-1}
    if(p&8){let c=a;while(c.parentNode!==b)c=c.parentNode;return indexOf(c)<j?-1:1}
    return p&4?-1:1;
};
let rangeList=[];
const ranges=()=>{const l=[];rangeList=rangeList.filter(w=>{const r=w.deref();if(r)l.push(r);return r});return l};
const moved=(n,at,gone,came)=>{for(const r of ranges())r._text(n,at,gone,came)};
class AbstractRange{constructor(){if(!open_)illegal();open_=false}}
class StaticRange extends AbstractRange{constructor(o){open_=true;super();Object.assign(this,o);this.collapsed=o.startContainer===o.endContainer&&o.startOffset===o.endOffset}}
class Range extends AbstractRange{
    #a=D;#i=0;#b=D;#j=0;
    constructor(){open_=true;super();if(rangeList.length>64)ranges();rangeList.push(new WeakRef(this))}
    get startContainer(){return this.#a}get startOffset(){return Math.min(this.#i,lengthOf(this.#a))}get endContainer(){return this.#b}get endOffset(){return Math.min(this.#j,lengthOf(this.#b))}get collapsed(){return this.#a===this.#b&&this.#i===this.#j}
    get commonAncestorContainer(){let n=this.#a;while(!n.contains(this.#b))n=n.parentNode;return n}
    #check(n,i){if(n.nodeType===10)fail('InvalidNodeTypeError','A doctype can\'t be in a range');if(i>>>0>lengthOf(n))fail('IndexSizeError','The offset is too big')}
    setStart(n,i){this.#check(n,i);this.#a=n;this.#i=i>>>0;if(n.getRootNode()!==this.#b.getRootNode()||before(n,i,this.#b,this.#j)>0){this.#b=n;this.#j=i>>>0}selection?._changed(this)}
    setEnd(n,i){this.#check(n,i);this.#b=n;this.#j=i>>>0;if(n.getRootNode()!==this.#a.getRootNode()||before(this.#a,this.#i,n,i)>0){this.#a=n;this.#i=i>>>0}selection?._changed(this)}
    setStartBefore(n){this.setStart(n.parentNode,indexOf(n))}setStartAfter(n){this.setStart(n.parentNode,indexOf(n)+1)}setEndBefore(n){this.setEnd(n.parentNode,indexOf(n))}setEndAfter(n){this.setEnd(n.parentNode,indexOf(n)+1)}
    collapse(s=false){if(s){this.#b=this.#a;this.#j=this.#i}else{this.#a=this.#b;this.#i=this.#j}selection?._changed(this)}selectNode(n){const p=n.parentNode;if(!p)fail('InvalidNodeTypeError','The node has no parent');const i=indexOf(n);this.#a=this.#b=p;this.#i=i;this.#j=i+1;selection?._changed(this)}selectNodeContents(n){this.#a=this.#b=n;this.#i=0;this.#j=lengthOf(n);selection?._changed(this)}
    _text(n,at,gone,came){if(this.#a===n&&this.#i>at)this.#i=this.#i<=at+gone?at:this.#i+came-gone;if(this.#b===n&&this.#j>at)this.#j=this.#j<=at+gone?at:this.#j+came-gone}_split(n,at,t){if(this.#a===n&&this.#i>at){this.#a=t;this.#i-=at}if(this.#b===n&&this.#j>at){this.#b=t;this.#j-=at}}
    cloneRange(){const r=new Range;r.setStart(this.#a,this.startOffset);r.setEnd(this.#b,this.endOffset);return r}detach(){}
    compareBoundaryPoints(how,r){const [a,i]=how===0||how===3?[this.#a,this.#i]:[this.#b,this.#j],[b,j]=how===0||how===1?[r.startContainer,r.startOffset]:[r.endContainer,r.endOffset];return Math.sign(before(a,i,b,j))}
    comparePoint(n,i){return before(n,i,this.#a,this.#i)<0?-1:before(n,i,this.#b,this.#j)>0?1:0}isPointInRange(n,i){return n.getRootNode()===this.#a.getRootNode()&&this.comparePoint(n,i)===0}intersectsNode(n){const p=n.parentNode;if(!p)return true;const i=indexOf(n);return before(p,i,this.#b,this.#j)<0&&before(p,i+1,this.#a,this.#i)>0}
    #cut(mode){ // 0 delete, 1 extract, 2 clone
        const f=mode?D.createDocumentFragment():null,a=this.#a,b=this.#b,i=this.startOffset,j=this.endOffset;if(a===b&&i===j)return f;
        if(a===b&&'data' in a){if(f){const c=a.cloneNode();c.data=a.data.slice(i,j);f.append(c)}if(mode<2)a.replaceData(i,j-i,'');return f}
        const top=this.commonAncestorContainer,part=(n,from,to)=>{ // what of n lies between two points, as a copy or itself
            const s=before(n.parentNode,indexOf(n),a,i)>=0,e=before(n.parentNode,indexOf(n)+1,b,j)<=0;
            if(s&&e)return mode===2?n.cloneNode(true):n;
            if('data' in n){const x=n===a?i:0,y=n===b?j:n.data.length,c=mode?n.cloneNode():null;if(c)c.data=n.data.slice(x,y);if(mode<2)later.push(()=>n.replaceData(x,y-x,''));return c}
            const c=mode?n.cloneNode():null;for(const k of [...n.childNodes])if(this.intersectsNode(k)){const q=part(k);if(c&&q)c.append(q);else if(!mode&&q===k)k.remove()}return c;
        },later=[];
        let at=null,to;if(mode<2){if(a.contains(b)){at=a;to=i}else{let n=a;while(!n.parentNode.contains(b))n=n.parentNode;at=n.parentNode;to=indexOf(n)+1}}
        const list=[...top.childNodes].filter(k=>this.intersectsNode(k)),results=list.map(k=>[k,part(k)]);for(const [k,q] of results){if(q&&f)f.append(q);else if(!mode&&q===k)k.remove()}
        for(const l of later)l();
        if(mode<2){this.#a=this.#b=at;this.#i=this.#j=Math.min(to,lengthOf(at))}
        return f;
    }
    deleteContents(){this.#cut(0)}extractContents(){return this.#cut(1)}cloneContents(){return this.#cut(2)}
    insertNode(n){let a=this.#a,i=this.startOffset,ref;if(a.nodeType===3){ref=a.splitText(i);a=ref.parentNode}else ref=a.childNodes[i]??null;if(ref===n)ref=ref.nextSibling;const was=this.collapsed;const count=n.nodeType===11?n.childNodes.length:1;a.insertBefore(n,ref);if(was){this.#b=a;this.#j=(ref?indexOf(ref):a.childNodes.length);if(this.#a===a&&this.#i>this.#j)this.#i=this.#j-count}}
    surroundContents(n){const f=this.extractContents();while(n.firstChild)n.firstChild.remove();this.insertNode(n);n.append(f);this.selectNode(n)}
    createContextualFragment(t){let n=this.#a;if(n.nodeType!==1)n=n.parentElement;return N.fragment(n&&n.localName!=='html'?n:null,str(t),true)}
    #texts(){const l=[];if(this.#a===this.#b&&this.#a.nodeType===3)return [[this.#a,this.startOffset,this.endOffset]];const w=new TreeWalker($key,this.commonAncestorContainer,4);while(w.nextNode()){const n=w.currentNode;if(this.intersectsNode(n))l.push([n,n===this.#a?this.#i:0,n===this.#b?this.#j:n.data.length])}return l}
    getClientRects(){const r=new DOMRectList;if(this.#a===this.#b&&this.#a.nodeType===1)for(let k=this.#i;k<this.endOffset;k++){const n=this.#a.childNodes[k];if(n.nodeType===1)r.push(...n.getClientRects())}for(const [n,i,j] of this.#texts())if(!n.parentElement||r.length<1e4)r.push(...rectList(N.textRects(n,i,j)));return r}
    getBoundingClientRect(){const l=this.getClientRects();if(!l.length)return new DOMRect;let x=Infinity,y=Infinity,X=-Infinity,Y=-Infinity;for(const r of l){if(!r.width&&!r.height&&l.length>1)continue;x=Math.min(x,r.left);y=Math.min(y,r.top);X=Math.max(X,r.right);Y=Math.max(Y,r.bottom)}return x===Infinity?new DOMRect(l[0].x,l[0].y):new DOMRect(x,y,X-x,Y-y)}
    toString(){return this.#texts().map(([n,i,j])=>n.data.slice(i,j)).join('')}
}
constants(Range,{START_TO_START:0,START_TO_END:1,END_TO_END:2,END_TO_START:3});
let selection=null;
class Selection{
    #r=null;constructor(k){if(k!==$key)illegal()}
    #get(){return N.selection()}get anchorNode(){return this.#get()?.[0]??null}get anchorOffset(){return this.#get()?.[1]??0}get focusNode(){return this.#get()?.[2]??null}get focusOffset(){return this.#get()?.[3]??0}get baseNode(){return this.anchorNode}get extentNode(){return this.focusNode}get baseOffset(){return this.anchorOffset}get extentOffset(){return this.focusOffset}
    get isCollapsed(){const s=this.#get();return !s||s[0]===s[2]&&s[1]===s[3]}get rangeCount(){return this.#get()?1:0}get type(){return !this.rangeCount?'None':this.isCollapsed?'Caret':'Range'}get direction(){const s=this.#get();return !s||this.isCollapsed?'none':before(...s)>0?'backward':'forward'}
    getRangeAt(i){const s=this.#get();if(i||!s)fail('IndexSizeError','There is no such range');const back=before(...s)>0,[a,x,b,y]=back?[s[2],s[3],s[0],s[1]]:s,r=this.#r;if(r&&r.startContainer===a&&r.startOffset===x&&r.endContainer===b&&r.endOffset===y)return r;const q=new Range;q.setStart(a,x);q.setEnd(b,y);return this.#r=q}
    _changed(r){if(r===this.#r)N.select(r.startContainer,r.startOffset,r.endContainer,r.endOffset)}
    addRange(r){if(this.rangeCount||!r.startContainer.isConnected)return;this.#r=r;this._changed(r)}removeAllRanges(){this.#r=null;N.select(null,0,null,0)}removeRange(){this.removeAllRanges()}empty(){this.removeAllRanges()}
    collapse(n,i=0){if(!n)return this.removeAllRanges();this.#r=null;N.select(n,i,n,i)}setPosition(n,i){this.collapse(n,i)}collapseToStart(){const r=this.getRangeAt(0);this.collapse(r.startContainer,r.startOffset)}collapseToEnd(){const r=this.getRangeAt(0);this.collapse(r.endContainer,r.endOffset)}
    extend(n,i=0){const s=this.#get();if(!s)fail('InvalidStateError','Nothing is selected');this.#r=null;N.select(s[0],s[1],n,i)}setBaseAndExtent(a,i,b,j){this.#r=null;N.select(a,i,b,j)}selectAllChildren(n){this.#r=null;N.select(n,0,n,lengthOf(n))}
    containsNode(n,part=false){if(!this.rangeCount)return false;const r=this.getRangeAt(0);if(part)return r.intersectsNode(n);const p=n.parentNode,i=p?indexOf(n):0;return !!p&&before(r.startContainer,r.startOffset,p,i)<=0&&before(r.endContainer,r.endOffset,p,i+1)>=0}deleteFromDocument(){if(this.rangeCount)this.getRangeAt(0).deleteContents()}
    modify(){}toString(){return N.selectedText()}
}

// ---- walking ----
const NodeFilter={FILTER_ACCEPT:1,FILTER_REJECT:2,FILTER_SKIP:3,SHOW_ALL:0xffffffff,SHOW_ELEMENT:1,SHOW_ATTRIBUTE:2,SHOW_TEXT:4,SHOW_CDATA_SECTION:8,SHOW_ENTITY_REFERENCE:16,SHOW_ENTITY:32,SHOW_PROCESSING_INSTRUCTION:64,SHOW_COMMENT:128,SHOW_DOCUMENT:256,SHOW_DOCUMENT_TYPE:512,SHOW_DOCUMENT_FRAGMENT:1024,SHOW_NOTATION:2048};
class TreeWalker{
    #r;#w;#f;#c;constructor(k,r,w=0xffffffff,f=null){if(k!==$key)illegal();this.#r=this.#c=r;this.#w=w>>>0;this.#f=f}
    get root(){return this.#r}get whatToShow(){return this.#w}get filter(){return this.#f}get currentNode(){return this.#c}set currentNode(n){this.#c=n}
    #test(n){if(!(this.#w>>>n.nodeType-1&1))return 3;const f=this.#f;return !f?1:typeof f==='function'?f(n):f.acceptNode(n)}
    parentNode(){let n=this.#c;while(n&&n!==this.#r){n=n.parentNode;if(n&&this.#test(n)===1)return this.#c=n}return null}
    #child(first){let n=first?this.#c.firstChild:this.#c.lastChild;while(n){const r=this.#test(n);if(r===1)return this.#c=n;if(r===3){const k=first?n.firstChild:n.lastChild;if(k){n=k;continue}}while(n){const s=first?n.nextSibling:n.previousSibling;if(s){n=s;break}n=n.parentNode;if(!n||n===this.#r||n===this.#c)return null}}return null}
    firstChild(){return this.#child(true)}lastChild(){return this.#child(false)}
    #side(next){let n=this.#c;if(n===this.#r)return null;for(;;){let s=next?n.nextSibling:n.previousSibling;while(s){n=s;const r=this.#test(n);if(r===1)return this.#c=n;s=next?n.firstChild:n.lastChild;if(r===2||!s)s=next?n.nextSibling:n.previousSibling}n=n.parentNode;if(!n||n===this.#r||this.#test(n)===1)return null}}
    nextSibling(){return this.#side(true)}previousSibling(){return this.#side(false)}
    previousNode(){let n=this.#c;while(n!==this.#r){let s=n.previousSibling;while(s){n=s;let r=this.#test(n);while(r!==2&&n.lastChild){n=n.lastChild;r=this.#test(n)}if(r===1)return this.#c=n;s=n.previousSibling}if(n===this.#r||!n.parentNode)return null;n=n.parentNode;if(this.#test(n)===1)return this.#c=n}return null}
    nextNode(){let n=this.#c,r=1;for(;;){while(r!==2&&n.firstChild){n=n.firstChild;r=this.#test(n);if(r===1)return this.#c=n}let s=null,t=n;while(t){if(t===this.#r)return null;s=t.nextSibling;if(s){n=s;break}t=t.parentNode}if(!s)return null;r=this.#test(n);if(r===1)return this.#c=n}}
}
class NodeIterator{
    #r;#w;#f;#c;#b=true;constructor(k,r,w=0xffffffff,f=null){if(k!==$key)illegal();this.#r=this.#c=r;this.#w=w>>>0;this.#f=f}
    get root(){return this.#r}get whatToShow(){return this.#w}get filter(){return this.#f}get referenceNode(){return this.#c}get pointerBeforeReferenceNode(){return this.#b}
    #go(next){let n=this.#c,b=this.#b;for(;;){if(next){if(!b){let k=n.firstChild;if(!k){k=n;while(k&&k!==this.#r&&!k.nextSibling)k=k.parentNode;k=!k||k===this.#r?null:k.nextSibling}if(!k)return null;n=k}b=false}else{if(b){if(n===this.#r)return null;let k=n.previousSibling;if(k)while(k.lastChild)k=k.lastChild;else k=n.parentNode;n=k}b=true}const f=this.#f;if(this.#w>>>n.nodeType-1&1&&(!f||(typeof f==='function'?f(n):f.acceptNode(n))===1)){this.#c=n;this.#b=b;return n}}}
    nextNode(){return this.#go(true)}previousNode(){return this.#go(false)}detach(){}
}

// ---- mutation observers ----
const watching=new Set;let recordsWait=false;
class MutationRecord{constructor(o){Object.assign(this,o)}}
class MutationObserver{
    #f;#n=new Map;#q=[];
    constructor(f){if(typeof f!=='function')throw new TypeError('MutationObserver needs a function');this.#f=f}
    observe(n,o){o={...o};if(!n?.nodeType)throw new TypeError('The target is not a node');if((o.attributeOldValue||o.attributeFilter)&&o.attributes===undefined)o.attributes=true;if(o.characterDataOldValue&&o.characterData===undefined)o.characterData=true;if(!o.childList&&!o.attributes&&!o.characterData)throw new TypeError('There is nothing to observe');this.#n.set(n,o);watching.add(this);N.watch(1,true)}
    disconnect(){this.#n.clear();this.#q=[];watching.delete(this);if(!watching.size)N.watch(1,false)}takeRecords(){const q=this.#q;this.#q=[];return q}
    _see(r,type,name,old){
        let yes=false,withOld=false;
        for(let n=r.target,first=true;n;n=n.parentNode,first=false){const o=this.#n.get(n);if(!o||!first&&!o.subtree)continue;if(type===0?!o.childList:type===1?!o.attributes||o.attributeFilter&&!o.attributeFilter.includes(name):!o.characterData)continue;yes=true;if(type===1?o.attributeOldValue:o.characterDataOldValue)withOld=true}
        if(!yes)return;this.#q.push(new MutationRecord({...r,oldValue:withOld?old:null}));if(!recordsWait){recordsWait=true;queue(tellObservers)}
    }
    _tell(){const q=this.takeRecords();if(q.length)try{this.#f.call(this,q,this)}catch(x){H.report(x)}}
}
const tellObservers=()=>{recordsWait=false;for(const o of [...watching])o._tell()},queue=f=>{Promise.resolve().then(f)};
H.mutated=(target,what,name,old,added,removed,prev,next)=>{const r={type:['childList','attributes','characterData'][what],target,attributeName:what===1?name:null,attributeNamespace:null,addedNodes:added?N.listOf(added):N.listOf(),removedNodes:removed?N.listOf(removed):N.listOf(),previousSibling:prev,nextSibling:next,oldValue:null};for(const o of watching)o._see(r,what,name,old)};

// ---- XPath: the part that pages use ----
class XPathResult{
    constructor(k,v,type){if(k!==$key)illegal();let n=0;const nodes=isArray(v);if(!type)type=nodes?4:typeof v==='number'?1:typeof v==='string'?2:3;if(type>3&&!nodes)throw new TypeError('The result is not a set of nodes');
        const s=nodes?v[0]?.textContent??v[0]?.value??'':str(v);defineProperties(this,{resultType:{value:type},numberValue:{get:()=>type===1?nodes?+s:+v:fail('InvalidStateError','Not a number')},stringValue:{get:()=>s},booleanValue:{get:()=>nodes?v.length>0:!!v},snapshotLength:{get:()=>v.length},singleNodeValue:{get:()=>v[0]??null},invalidIteratorState:{value:false}});this.iterateNext=()=>v[n++]??null;this.snapshotItem=i=>v[i]??null}
}
constants(XPathResult,{ANY_TYPE:0,NUMBER_TYPE:1,STRING_TYPE:2,BOOLEAN_TYPE:3,UNORDERED_NODE_ITERATOR_TYPE:4,ORDERED_NODE_ITERATOR_TYPE:5,UNORDERED_NODE_SNAPSHOT_TYPE:6,ORDERED_NODE_SNAPSHOT_TYPE:7,ANY_UNORDERED_NODE_TYPE:8,FIRST_ORDERED_NODE_TYPE:9});
function xpath(text,context,type){
    const t=[...str(text).matchAll(/\s*(\/\/|::|\.\.|!=|<=|>=|\d+(?:\.\d*)?|\.\d+|"[^"]*"|'[^']*'|[\w\u0080-\uffff][\w\u0080-\uffff.-]*(?::(?!:)[\w*][\w.-]*)?|[\/@.()\[\]|+=<>*,$-])/gy)].map(m=>m[1]);let i=0;
    const bad=()=>fail('SyntaxError',`'${text}' is not a valid XPath expression`),want=k=>{if(t[i++]!==k)bad()},S=v=>isArray(v)?v.length?v[0].textContent??v[0].value:'':typeof v==='number'?str(v):str(v),num=v=>typeof v==='number'?v:typeof v==='boolean'?+v:S(v).trim()===''?NaN:+S(v),B=v=>isArray(v)?v.length>0:!!v;
    const binary=(next,ops)=>()=>{let a=next();while(ops[t[i]]&&i<t.length){const f=ops[t[i++]],l=a,r=next();a=c=>f(l(c),r(c))}return a};
    const cmp=f=>(a,b)=>{if(isArray(a)&&isArray(b))return a.some(x=>b.some(y=>f(S([x]),S([y]))));if(isArray(a)||isArray(b)){const l=isArray(a)?a:b,o=isArray(a)?b:a;if(typeof o==='boolean')return f(isArray(a)?B(l):o,isArray(a)?o:B(l));return l.some(x=>{const v=typeof o==='number'?num([x]):S([x]);return isArray(a)?f(v,o):f(o,v)})}if(typeof a==='boolean'||typeof b==='boolean')return f(B(a),B(b));if(typeof a==='number'||typeof b==='number')return f(num(a),num(b));return f(a,b)},order=f=>cmp((a,b)=>f(+a,+b));
    const fns={last:c=>c.size,position:c=>c.pos,count:(c,a)=>a.length,'local-name':(c,a)=>(a?a[0]:c.node)?.localName??'',name:(c,a)=>(a?a[0]:c.node)?.nodeName?.toLowerCase()??'',string:(c,a)=>S(a??[c.node]),concat:(c,...a)=>a.map(S).join(''),'starts-with':(c,a,b)=>S(a).startsWith(S(b)),contains:(c,a,b)=>S(a).includes(S(b)),'substring-before':(c,a,b)=>{const k=S(a).indexOf(S(b));return k<0?'':S(a).slice(0,k)},'substring-after':(c,a,b)=>{const k=S(a).indexOf(S(b));return k<0?'':S(a).slice(k+S(b).length)},substring:(c,a,b,l)=>{const f=Math.round(num(b))-1;return S(a).slice(Math.max(f,0),l===undefined?undefined:Math.max(f+Math.round(num(l)),0))},'string-length':(c,a)=>S(a??[c.node]).length,'normalize-space':(c,a)=>S(a??[c.node]).trim().replace(/\s+/g,' '),translate:(c,a,b,d)=>[...S(a)].map(x=>{const k=S(b).indexOf(x);return k<0?x:S(d)[k]??''}).join(''),not:(c,a)=>!B(a),true:()=>true,false:()=>false,boolean:(c,a)=>B(a),number:(c,a)=>num(a??[c.node]),sum:(c,a)=>a.reduce((s,n)=>s+num([n]),0),floor:(c,a)=>Math.floor(num(a)),ceiling:(c,a)=>Math.ceil(num(a)),round:(c,a)=>Math.round(num(a)),id:(c,a)=>{const e=D.getElementById(S(a));return e?[e]:[]}};
    const axes={child:n=>[...n.childNodes??[]],descendant:n=>{const l=[],w=new TreeWalker($key,n);while(w.nextNode())l.push(w.currentNode);return l},'descendant-or-self':n=>[n,...axes.descendant(n)],parent:n=>n.nodeType===2?[n.ownerElement]:n.parentNode?[n.parentNode]:[],ancestor:n=>{const l=[];while((n=n.parentNode))l.push(n);return l},'ancestor-or-self':n=>[n,...axes.ancestor(n)],self:n=>[n],attribute:n=>n.nodeType===1?[...n.attributes]:[],'following-sibling':n=>{const l=[];while((n=n.nextSibling))l.push(n);return l},'preceding-sibling':n=>{const l=[];while((n=n.previousSibling))l.push(n);return l},following:n=>{const l=[];for(let k=n;k;k=k.parentNode)for(let s=k.nextSibling;s;s=s.nextSibling)l.push(...axes['descendant-or-self'](s));return l},preceding:n=>axes.descendant(D).filter(k=>k.compareDocumentPosition(n)===4).reverse()};
    const step=()=>{
        let axis='child',test;if(t[i]==='.'){i++;return n=>[n]}if(t[i]==='..'){i++;return axes.parent}
        if(t[i]==='@'){axis='attribute';i++}else if(t[i+1]==='::'){axis=t[i];i+=2;if(!axes[axis])bad()}
        const k=t[i++];if(k===undefined)bad();
        if(k==='*')test=n=>n.nodeType===(axis==='attribute'?2:1);else if(t[i]==='('&&/^(node|text|comment|processing-instruction)$/.test(k)){i++;want(')');test=k==='node'?()=>true:k==='text'?n=>n.nodeType===3||n.nodeType===4:n=>n.nodeType===8}
        else if(/^[\w\u0080-\uffff]/.test(k)){const l=k.slice(k.indexOf(':')+1).toLowerCase();test=n=>(n.nodeType===1||n.nodeType===2)&&(l==='*'||n.localName.toLowerCase()===l)}else bad();
        const ps=[];while(t[i]==='['){i++;ps.push(or());want(']')}
        return n=>{let l=axes[axis](n).filter(test);for(const p of ps)l=filter(l,p);return l};
    };
    const filter=(l,p)=>l.filter((node,k)=>{const v=p({node,pos:k+1,size:l.length});return typeof v==='number'?v===k+1:B(v)});
    const sort=l=>l.length<2?l:[...new Set(l)].sort((a,b)=>a===b?0:(a.ownerElement??a).compareDocumentPosition(b.ownerElement??b)&4?-1:1);
    const path=()=>{
        let start,steps=[];const k=t[i];
        if(k==='/'||k==='//'){start=c=>[(c.node.ownerDocument??c.node)];if(k==='//')steps.push(axes['descendant-or-self']);i++;if(k==='/'&&(i>=t.length||/^[\]\)|=,+<>]|^!=$/.test(t[i])))return start}
        else if(k==='('||/^["'\d]|^\.\d/.test(k)||/^[\w-]+$/.test(k)&&t[i+1]==='('&&!/^(node|text|comment|processing-instruction)$/.test(k)){start=primary();const ps=[];while(t[i]==='['){i++;ps.push(or());want(']')}if(ps.length){const s=start;start=c=>ps.reduce((l,p)=>filter(l,p),s(c))}if(t[i]!=='/'&&t[i]!=='//')return start;if(t[i++]==='//')steps.push(axes['descendant-or-self'])}
        else start=c=>[c.node];
        for(;;){steps.push(step());if(t[i]==='/')i++;else if(t[i]==='//'){i++;steps.push(axes['descendant-or-self'])}else break}
        return c=>sort(steps.reduce((l,s)=>[...new Set(l.flatMap(s))],start(c)));
    };
    const primary=()=>{const k=t[i++];if(k==='('){const e=or();want(')');return e}if(/^["']/.test(k)){const s=k.slice(1,-1);return ()=>s}if(/^[\d.]/.test(k)){const v=+k;return ()=>v}const f=fns[k];if(!f)bad();want('(');const a=[];if(t[i]!==')')do a.push(or());while(t[i]===','&&++i);want(')');return c=>f(c,...a.map(x=>x(c)))};
    const unary=()=>{if(t[i]==='-'){i++;const e=unary();return c=>-num(e(c))}let a=path();while(t[i]==='|'){i++;const l=a,r=path();a=c=>sort(l(c).concat(r(c)))}return a};
    const mul=binary(unary,{'*':(a,b)=>num(a)*num(b),div:(a,b)=>num(a)/num(b),mod:(a,b)=>num(a)%num(b)}),add=binary(mul,{'+':(a,b)=>num(a)+num(b),'-':(a,b)=>num(a)-num(b)}),rel=binary(add,{'<':order((a,b)=>a<b),'>':order((a,b)=>a>b),'<=':order((a,b)=>a<=b),'>=':order((a,b)=>a>=b)}),eq=binary(rel,{'=':cmp((a,b)=>a===b),'!=':cmp((a,b)=>a!==b)}),and=binary(eq,{and:(a,b)=>B(a)&&B(b)}),or=binary(and,{or:(a,b)=>B(a)||B(b)});
    const e=or();if(i<t.length)bad();return new XPathResult($key,e({node:context,pos:1,size:1}),type);
}
class XPathEvaluator{evaluate(e,n,r,t){return xpath(e,n,t)}createExpression(e){return {evaluate:(n,t)=>xpath(e,n,t)}}createNSResolver(n){return n}}
defineProperty(G,'WebKitMutationObserver',{value:MutationObserver,writable:true,configurable:true});
expose({Node,CharacterData,Text,CDATASection,Comment,ProcessingInstruction,DocumentType,DocumentFragment,NodeList,RadioNodeList,HTMLCollection,HTMLFormControlsCollection,HTMLOptionsCollection,Attr,NamedNodeMap,DOMTokenList,DOMRectReadOnly,DOMRect,DOMRectList,Element,ShadowRoot,Document,HTMLDocument,XMLDocument,DOMImplementation,DOMParser,XMLSerializer,AbstractRange,StaticRange,Range,Selection,NodeFilter,TreeWalker,NodeIterator,MutationObserver,MutationRecord,XPathResult,XPathEvaluator});
for(const [k,C] of [[0,Element],[4,Text],[5,Comment],[6,HTMLDocument],[7,DocumentFragment],[8,ShadowRoot],[9,DocumentType],[10,CDATASection],[11,ProcessingInstruction],[12,NodeList],[13,HTMLCollection],[14,HTMLOptionsCollection],[15,HTMLFormControlsCollection],[16,RadioNodeList]])N.proto(k,C.prototype);
defineProperty(Document.prototype,Symbol.unscopables,{value:{__proto__:null,append:true,prepend:true,replaceChildren:true},configurable:true});
defineProperty(Element.prototype,Symbol.unscopables,{value:{__proto__:null,after:true,append:true,before:true,prepend:true,remove:true,replaceChildren:true,replaceWith:true,slot:true},configurable:true});
