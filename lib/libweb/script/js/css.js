// Styles for scripts: declarations, sheets and rules, media queries, fonts,
// matrices, animations.
const kept=N.kept(),// getComputedStyle() lists what Chromium does: parts instead of the whole, logical names too
    onlyWhole=/^(white-space|text-wrap|border-spacing|border-image|transition|animation)$/,cssParts='animation-delay animation-direction animation-duration animation-fill-mode animation-iteration-count animation-name animation-play-state animation-timing-function block-size border-block-end-color border-block-end-style border-block-end-width border-block-start-color border-block-start-style border-block-start-width border-end-end-radius border-end-start-radius border-inline-end-color border-inline-end-style border-inline-end-width border-inline-start-color border-inline-start-style border-inline-start-width border-start-end-radius border-start-start-radius font-variant inline-size inset-block-end inset-block-start inset-inline-end inset-inline-start margin-block-end margin-block-start margin-inline-end margin-inline-start max-block-size max-inline-size min-block-size min-inline-size overflow-block overflow-inline padding-block-end padding-block-start padding-inline-end padding-inline-start text-decoration text-wrap-mode text-wrap-style transition-delay transition-duration transition-property transition-timing-function white-space-collapse -webkit-border-image -webkit-box-decoration-break -webkit-writing-mode'.split(' '),
    propertyNames=[...N.properties().filter(n=>!onlyWhole.test(n)),...cssParts,...kept.filter((n,i)=>kept[i+1]===true)].sort((a,b)=>(a[0]==='-')-(b[0]==='-')||(a<b?-1:1)),camel=n=>n==='float'?'cssFloat':n.replace(/^-(?=webkit-)/,'').replace(/-([a-z])/g,(m,c)=>c.toUpperCase()),longOf=new Map,longs=n=>{let l=longOf.get(n);if(l===undefined)longOf.set(n,l=N.longhands(n));return l};
// A block of declarations: [[name, value, "important" or ""], ...] with where it comes from.
const parseDecls=(t,loose)=>{const l=[],v=t?loose?N.decls(t,1):N.decls(t):[];for(let i=0;i<v.length;i+=3){const k=l.findIndex(d=>d[0]===v[i]);if(k>=0){if(l[k][2]&&!v[i+2])continue;l.splice(k,1)}l.push([v[i],v[i+1],v[i+2]])}return l};
const writeDecls=l=>l.map(d=>`${d[0]}: ${d[1]}${d[2]?' !important':''};`).join(' ');
const edges=/^(margin|padding|inset|scroll-margin|scroll-padding)(-block|-inline)?$/;
const oneName=n=>{n=str(n);return n.startsWith('--')?n:N.canonical(n.toLowerCase())}; // the name that other spellings of it mean too
function computedValue(e,p,n){
    if(edges.test(n)){const [a,b,c,d]=longs(n).map(k=>N.computed(e,p,k));if(c===undefined)return a===b?a:`${a} ${b}`;return d!==b?`${a} ${b} ${c} ${d}`:c!==a?`${a} ${b} ${c}`:b!==a?`${a} ${b}`:a}
    if(n==='white-space-collapse')return {normal:'collapse',nowrap:'collapse',pre:'preserve','pre-wrap':'preserve','pre-line':'preserve-breaks'}[N.computed(e,p,'white-space')]??'break-spaces';
    if(n==='text-wrap-mode')return /^(nowrap|pre)$/.test(N.computed(e,p,'white-space'))||N.computed(e,p,'text-wrap')==='nowrap'?'nowrap':'wrap';
    if(n==='text-wrap-style'){const v=N.computed(e,p,'text-wrap');return /wrap/.test(v)?'auto':v}
    const v=N.computed(e,p,n);if(n==='appearance'&&v==='auto'&&!(e instanceof HTMLElement&&/^(BUTTON|INPUT|SELECT|TEXTAREA|METER|PROGRESS)$/.test(e.tagName)))return 'none';
    if(v||n.startsWith('--'))return v;
    if(n==='perspective-origin'){const r=e.getBoundingClientRect();return `${r.width/2}px ${r.height/2}px`}
    if(n==='caret-color')return N.computed(e,p,'color');
    return '';
}
let ds; // the inside of a declaration block: {list(), set(list)} or {computed: element, pseudo}
class CSSStyleDeclaration{
    #s;static{ds=d=>d.#s}
    constructor(s){if(!s?.[$key])illegal();this.#s=s}
    #names(){const s=this.#s;return s.computed?propertyNames:s.list().flatMap(d=>longs(d[0])??[d[0]])}get length(){return this.#names().length}item(i){return this.#names()[i]??''}get parentRule(){return this.#s.rule??null}
    get cssText(){const s=this.#s;return s.computed?'':writeDecls(s.list())}set cssText(v){this.#ro();this.#s.set(parseDecls(str(v)))}#ro(){if(this.#s.computed)fail('NoModificationAllowedError','A computed style can\'t be changed')}
    getPropertyValue(n){
        n=oneName(n);const s=this.#s;if(s.computed)return computedValue(s.computed,s.pseudo,n);
        const l=s.list();for(const d of l)if(d[0]===n)return d[1];
        if(!l.length||n.startsWith('--'))return '';
        const has=k=>l.some(d=>d[0]===k||longs(d[0])?.includes(k)),own=longs(n);return (own?own.every(has):has(n))?N.declValue(writeDecls(l),n):'';
    }
    getPropertyPriority(n){n=oneName(n);const l=this.#s.computed?[]:this.#s.list(),own=longs(n);return l.some(d=>d[2]&&(d[0]===n||longs(d[0])?.includes(n)))||own&&own.every(k=>l.some(d=>d[2]&&d[0]===k))?'important':''}
    setProperty(n,v,p=''){
        this.#ro();n=oneName(n);v=v===null?'':str(v).trim();if(v===''){this.removeProperty(n);return}p=str(p??'').toLowerCase();if(p&&p!=='important')return;
        const k=N.decl(n,v);if(k===null)return;const s=this.#s,l=s.list().slice(),own=longs(n),i=l.findIndex(d=>d[0]===n);
        if(i>=0&&i===l.length-1||i>=0&&!own){if(l[i][1]===k&&l[i][2]===p)return;l[i]=[n,k,p];s.set(l);return}
        const rest=l.filter(d=>d[0]!==n&&!own?.includes(d[0]));rest.push([n,k,p]);s.set(rest);
    }
    removeProperty(n){this.#ro();n=oneName(n);const s=this.#s,old=this.getPropertyValue(n),own=longs(n)??[n],l=[];let hit=false;const all=s.list();for(const d of all){const inner=longs(d[0]);if(d[0]===n||own.includes(d[0]))hit=true;else if(inner?.some(k=>own.includes(k))){hit=true;const t=writeDecls([d]);for(const k of inner)if(!own.includes(k))l.push([k,N.declValue(t,k),d[2]])}else l.push(d)}if(hit)s.set(l);return old}
}
indexed(CSSStyleDeclaration.prototype,function(i){return this.item(i)||undefined});hide(CSSStyleDeclaration.prototype,{[Symbol.iterator]:Array.prototype.values});
{const one=n=>({get(){return this.getPropertyValue(n)},set(v){this.setProperty(n,v)},enumerable:true,configurable:true}),p={};
for(const n of [...N.properties(),...propertyNames,...N.properties(true).filter(n=>!/^(line-clamp|(margin|padding)-(start|end))$/.test(n)),...kept.filter((n,i)=>!(i&1)),'float',...'src font-display unicode-range ascent-override descent-override line-gap-override size-adjust size page-orientation page-margin-safety additive-symbols base-palette fallback inherits initial-value navigation negative override-colors pad prefix range result speak-as suffix symbols syntax system types'.split(' ')]){const d=one(n),c=camel(n);p[c]=d;if(c!==n)p[n]={...d,enumerable:false};if(n.startsWith('-webkit-'))p['W'+c.slice(1)]={...d,enumerable:false}}
for(const n of 'align-content align-items align-self animation animation-delay animation-direction animation-duration animation-fill-mode animation-iteration-count animation-name animation-play-state animation-timing-function appearance backface-visibility background-clip background-origin background-size border-radius box-shadow box-sizing filter flex flex-basis flex-direction flex-flow flex-grow flex-shrink flex-wrap justify-content mask mask-image mask-size mask-position mask-repeat order perspective text-size-adjust transform transform-origin transform-style transition transition-delay transition-duration transition-property transition-timing-function user-select clip-path app-region border-bottom-left-radius border-bottom-right-radius border-top-left-radius border-top-right-radius column-count column-gap column-rule column-rule-color column-rule-style column-rule-width column-span column-width columns font-feature-settings hyphenate-character margin-end margin-start padding-end padding-start opacity perspective-origin print-color-adjust shape-image-threshold shape-margin shape-outside text-emphasis text-emphasis-color text-emphasis-position text-emphasis-style'.split(' ')){const w='-webkit-'+n,c='webkit'+camel('-'+n);if(!p[c]){const d=one(N.supports(w,'inherit')?w:n);p[c]=d;p['W'+c.slice(1)]=p[w]={...d,enumerable:false}}}
defineProperties(CSSStyleDeclaration.prototype,p)}
const styleOf_=new WeakMap;
function inlineStyle(e){ // the style attribute as a list, read again when its text is another one
    let d=styleOf_.get(e);if(d)return d;
    let text=null,list=[];d=new CSSStyleDeclaration({[$key]:true,list(){const t=e.getAttribute('style')??'';if(t!==text){text=t;list=parseDecls(t)}return list},set(l){list=l;text=writeDecls(l);e.setAttribute('style',text)}});styleOf_.set(e,d);return d;
}
const pseudos={'':0,before:1,after:2,marker:3,placeholder:4,selection:5,backdrop:6,'first-letter':7,'first-line':8};
function getComputedStyle(e,p){if(!(e instanceof Element)&&e?.nodeType!==1)throw new TypeError('The argument is not an element');return new CSSStyleDeclaration({[$key]:true,computed:e,pseudo:p?pseudos[str(p).replace(/^::?/,'')]??0:0})}

// ---- sheets and rules ----
class MediaList{
    #g;#s;constructor(g,s){this.#g=g;this.#s=s}#l(){return this.mediaText.split(', ').filter(Boolean)}
    get mediaText(){return N.mediaText(this.#g())}set mediaText(v){this.#s(str(v))}get length(){return this.#l().length}item(i){return this.#l()[i]??null}appendMedium(m){if(!this.#l().includes(m))this.#s([...this.#l(),m].join(', '))}deleteMedium(m){this.#s(this.#l().filter(k=>k!==m).join(', '))}toString(){return this.mediaText}
}
indexed(MediaList.prototype,function(i){return this.item(i)??undefined});
class CSSRuleList{#l;constructor(l){if(!open_)illegal();open_=false;this.#l=l}get length(){return this.#l.length}item(i){return this.#l[i]??null}}
indexed(CSSRuleList.prototype,function(i){return this.item(i)??undefined});hide(CSSRuleList.prototype,{[Symbol.iterator]:Array.prototype.values});
const ruleList=l=>{open_=true;return new CSSRuleList(l)};
class CSSRule{
    constructor(){if(!open_)illegal();open_=false}
    get parentRule(){return this._p}get parentStyleSheet(){return this._s}get type(){return 0}get cssText(){return this._text()}set cssText(v){}_touch(){let r=this;while(r._p)r=r._p;r._s?._dirty()}
}
constants(CSSRule,{STYLE_RULE:1,CHARSET_RULE:2,IMPORT_RULE:3,MEDIA_RULE:4,FONT_FACE_RULE:5,PAGE_RULE:6,KEYFRAMES_RULE:7,KEYFRAME_RULE:8,MARGIN_RULE:9,NAMESPACE_RULE:10,COUNTER_STYLE_RULE:11,SUPPORTS_RULE:12,FONT_FEATURE_VALUES_RULE:14});
const block=(r,text,loose)=>{let list=null;return new CSSStyleDeclaration({[$key]:true,rule:r,list(){return list??=parseDecls(text,loose)},set(l){list=l;r._touch()}})};
class CSSGroupingRule extends CSSRule{
    get cssRules(){this._read();return this._k??=ruleList(this._l)}_read(){if(!this._l){this._l=readRules(this._b,this._s,this)}}insertRule(t,i=0){this._read();if(i>this._l.length)fail('IndexSizeError','There is no such place');const r=readRules(str(t),this._s,this)[0];if(!r)fail('SyntaxError','The rule can\'t be read');this._l.splice(i,0,r);this._touch();return i}deleteRule(i){this._read();if(!this._l[i])fail('IndexSizeError','There is no such rule');this._l.splice(i,1);this._touch()}
    _inner(){this._read();return this._l.map(r=>'  '+r.cssText).join('\n')}
}
class CSSStyleRule extends CSSGroupingRule{get type(){return 1}get selectorText(){return this._q}set selectorText(v){this._q=str(v);this._touch()}get style(){return this._d??=block(this,this._b)}set style(v){this.style.cssText=v}_text(){const t=this.style.cssText;return `${this._q} { ${t}${t?' ':''}}`}get styleMap(){return null}}
class CSSConditionRule extends CSSGroupingRule{get conditionText(){return this._q}_text(){return `@${this._n} ${this.conditionText} {\n${this._inner()}\n}`}}
class CSSMediaRule extends CSSConditionRule{get type(){return 4}get conditionText(){return this.media.mediaText}get media(){return this._m??=new MediaList(()=>this._q,v=>{this._q=v;this._touch()})}}
class CSSSupportsRule extends CSSConditionRule{get type(){return 12}}class CSSContainerRule extends CSSConditionRule{get containerName(){return /^[\w-]+(?=\s*\()/.exec(this._q)?.[0]??''}get containerQuery(){return this._q}}
class CSSLayerBlockRule extends CSSGroupingRule{get name(){return this._q}_text(){return `@layer ${this._q} {\n${this._inner()}\n}`}}class CSSLayerStatementRule extends CSSRule{get nameList(){return this._q.split(/\s*,\s*/)}_text(){return `@layer ${this._q};`}}class CSSScopeRule extends CSSGroupingRule{_text(){return `@scope ${this._q} {\n${this._inner()}\n}`}}class CSSStartingStyleRule extends CSSGroupingRule{_text(){return `@starting-style {\n${this._inner()}\n}`}}
class CSSImportRule extends CSSRule{get type(){return 3}get href(){return /^(?:url\()?\s*["']?([^"')]*)/.exec(this._q)[1]}get media(){return new MediaList(()=>'',noop)}get styleSheet(){return null}get layerName(){return null}_text(){return `@import ${this._q};`}}
class CSSNamespaceRule extends CSSRule{get type(){return 10}get prefix(){return /^([\w-]+)\s/.exec(this._q)?.[1]??''}get namespaceURI(){return /["'(]+([^"')]*)/.exec(this._q)?.[1]??''}_text(){return `@namespace ${this._q};`}}
class CSSFontFaceRule extends CSSRule{get type(){return 5}get style(){return this._d??=block(this,this._b,1)}_text(){return `@font-face { ${rawDecls(this._b)} }`}}class CSSPageRule extends CSSRule{get type(){return 6}get selectorText(){return this._q}get style(){return this._d??=block(this,this._b)}_text(){return `@page ${this._q} { ${this.style.cssText} }`}}
class CSSKeyframeRule extends CSSRule{get type(){return 8}get keyText(){return this._q}set keyText(v){this._q=str(v);this._touch()}get style(){return this._d??=block(this,this._b)}_text(){return `${this._q} { ${this.style.cssText} }`}}
class CSSKeyframesRule extends CSSRule{get type(){return 7}get name(){return this._q.replace(/^["']|["']$/g,'')}set name(v){this._q=str(v);this._touch()}get cssRules(){this._read();return this._k??=ruleList(this._l)}get length(){return this.cssRules.length}_read(){if(!this._l){const v=N.rules(this._b);this._l=[];for(let i=0;i<v.length;i+=3)this._l.push(rule(CSSKeyframeRule,v[i+1],v[i+2]??'',this._s,this))}}appendRule(t){this._read();const v=N.rules(str(t));if(v.length)this._l.push(rule(CSSKeyframeRule,v[1],v[2]??'',this._s,this));this._touch()}deleteRule(k){this._read();const i=this._l.findLastIndex(r=>r.keyText===k);if(i>=0){this._l.splice(i,1);this._touch()}}findRule(k){this._read();return this._l.findLast(r=>r.keyText===k)??null}_text(){this._read();return `@keyframes ${this._q} {\n${this._l.map(r=>'  '+r.cssText).join('\n')}\n}`}}
class CSSPropertyRule extends CSSRule{get name(){return this._q}_d2(n){return new RegExp('(?:^|;)\\s*'+n+'\\s*:\\s*([^;]*)').exec(this._b)?.[1].trim()??null}get syntax(){return this._d2('syntax')?.slice(1,-1)??''}get inherits(){return this._d2('inherits')==='true'}get initialValue(){return this._d2('initial-value')}_text(){return `@property ${this._q} { ${rawDecls(this._b)} }`}}class CSSCounterStyleRule extends CSSRule{get type(){return 11}get name(){return this._q}_text(){return `@counter-style ${this._q} { ${rawDecls(this._b)} }`}}
class CSSOtherRule extends CSSRule{_text(){return `@${this._n} ${this._q}`+(this._b===null?';':` {${this._b}}`)}}
const rawDecls=b=>writeDecls(parseDecls(b,1));
const ruleKinds={'':CSSStyleRule,media:CSSMediaRule,supports:CSSSupportsRule,container:CSSContainerRule,layer:CSSLayerBlockRule,scope:CSSScopeRule,'starting-style':CSSStartingStyleRule,import:CSSImportRule,namespace:CSSNamespaceRule,'font-face':CSSFontFaceRule,page:CSSPageRule,keyframes:CSSKeyframesRule,'-webkit-keyframes':CSSKeyframesRule,property:CSSPropertyRule,'counter-style':CSSCounterStyleRule};
function rule(C,q,b,s,p,n){open_=true;const r=new C;for(const [k,v] of [['_q',q],['_b',b],['_s',s],['_p',p],['_n',n],['_l',null],['_k',undefined],['_d',undefined],['_m',undefined]])defineProperty(r,k,{value:v,writable:true,configurable:true});return r}
function readRules(t,s,p){const v=N.rules(t),l=[];for(let i=0;i<v.length;i+=3){const n=v[i];if(n==='charset')continue;const C=n==='layer'&&v[i+2]===null?CSSLayerStatementRule:ruleKinds[n]??CSSOtherRule;l.push(rule(C,v[i+1],v[i+2],s,p,n))}return l}
class StyleSheet{constructor(){illegal()}}
const ownSheets=new WeakMap,allow=Symbol();
class CSSStyleSheet extends StyleSheet{
    constructor(o,k,data,node){ // new CSSStyleSheet({media, disabled}) or one of an element
        const t=create(new.target.prototype),inside=k===allow;for(const [n,v] of [['_d',inside?data:N.sheetNew()],['_n',node??null],['_l',null],['_k',null],['_c',!inside]])defineProperty(t,n,{value:v,writable:true});
        if(!inside){if(o?.media)N.sheetWrite(t._d,undefined,undefined,str(o.media.mediaText??o.media));if(o?.disabled)N.sheetWrite(t._d,undefined,true);t._l=[]}return t;
    }
    get type(){return 'text/css'}get href(){return N.sheetInfo(this._d)?.[0]??null}get ownerNode(){return this._n}get ownerRule(){return null}get parentStyleSheet(){return null}get title(){return this._n?.getAttribute('title')??null}get media(){return new MediaList(()=>N.sheetInfo(this._d)?.[3]??'',v=>N.sheetWrite(this._d,undefined,undefined,v))}get disabled(){return N.sheetInfo(this._d)?.[2]??false}set disabled(v){N.sheetWrite(this._d,undefined,!!v)}
    get cssRules(){this._read();return this._k??=ruleList(this._l)}get rules(){return this.cssRules}_read(){if(this._l)return;const i=N.sheetInfo(this._d);if(!i||i[1]===null)fail('SecurityError','The sheet belongs to another origin');this._l=readRules(i[1],this,null)}
    _dirty(){N.sheetWrite(this._d,this._l.map(r=>r.cssText).join('\n'))}
    insertRule(t,i=0){this._read();if(i>this._l.length)fail('IndexSizeError','There is no such place');const r=readRules(str(t),this,null)[0];if(!r)fail('SyntaxError','The rule can\'t be read');if(r.type===1&&!N.selectorOk(r.selectorText))fail('SyntaxError',`The selector '${r.selectorText}' can't be read`);this._l.splice(i,0,r);if(i===this._l.length-1)N.sheetAdd(this._d,'\n'+t);else this._dirty();return i}
    deleteRule(i){this._read();if(!this._l[i])fail('IndexSizeError','There is no such rule');this._l.splice(i,1);this._dirty()}addRule(s,b,i){this.insertRule(`${s}{${b}}`,i??this.cssRules.length);return -1}removeRule(i=0){this.deleteRule(i)}
    replaceSync(t){if(!this._c)fail('NotAllowedError','Only a sheet of a script can be replaced');this._l=readRules(str(t),this,null).filter(r=>r.type!==3);this._k=null;N.sheetWrite(this._d,str(t))}replace(t){try{this.replaceSync(t);return Promise.resolve(this)}catch(x){return Promise.reject(x)}}
}
function sheetOf(e){const i=N.sheetInfo(e);if(!i){ownSheets.delete(e);return null}let s=ownSheets.get(e);if(!s||s[1]!==i[4]){s=[new CSSStyleSheet(null,allow,e,e),i[4]];ownSheets.set(e,s)}return s[0]}
class StyleSheetList{#r;constructor(r){if(!open_)illegal();open_=false;this.#r=r}#l(){return N.sheetNodes().filter(n=>n.getRootNode()===this.#r)}get length(){return this.#l().length}item(i){const n=this.#l()[i];return n?sheetOf(n):null}}
indexed(StyleSheetList.prototype,function(i){return this.item(i)??undefined});hide(StyleSheetList.prototype,{[Symbol.iterator]:Array.prototype.values});
const sheetsOf=keep(r=>{open_=true;return new StyleSheetList(r)}),adoptedLists=new WeakMap,adopters=new Set; // their sheets must not go while the tree uses them
const apply_=(r,l)=>{for(const s of l)if(!(s instanceof CSSStyleSheet)||!s._c)fail('NotAllowedError','Only a sheet made by new CSSStyleSheet() can be adopted');N.adopt(l.map(s=>s._d),r===D?null:r);if(l.length)adopters.add(r)};
function adopted(r){let l=adoptedLists.get(r);if(!l){const t=[];l=new Proxy(t,{set(t,k,v){const ok=Reflect.set(t,k,v);if(k==='length'||`${k>>>0}`===k)if(!t.includes(undefined))apply_(r,t);return ok},deleteProperty(t,k){return Reflect.deleteProperty(t,k)}});adoptedLists.set(r,l)}return l}
function adopt(r,v){v=[...v];apply_(r,v);adoptedLists.delete(r);const l=adopted(r);Array.prototype.push.apply(l,v)}
class CSSStyleValue{#t;constructor(t){this.#t=t}toString(){return this.#t}get value(){return parseFloat(this.#t)}get unit(){return /[a-z%]+$/i.exec(this.#t)?.[0]??'number'}}
const CSS={supports(...a){return a.length>1?N.supports(str(a[0]),str(a[1])):N.supports(str(a[0]))},escape(t){return N.cssEscape(str(t))},registerProperty(o){if(!o||o.name===undefined||o.inherits===undefined)throw new TypeError('The name and inherits are needed');if(registered.has(o.name))fail('InvalidModificationError','The property is registered already');registered.add(o.name);const s=new CSSStyleSheet;s.replaceSync(`@property ${o.name}{syntax:"${o.syntax??'*'}";inherits:${!!o.inherits};${o.initialValue!==undefined?`initial-value:${o.initialValue}`:''}}`);adopt(D,[...adopted(D),s])},get highlights(){return highlights},paintWorklet:{addModule(){return Promise.resolve()}}};
for(const u of 'px em rem vw vh vmin vmax percent number deg rad turn s ms fr ch ex cm mm in pt pc dpi dppx'.split(' '))CSS[u]=v=>new CSSStyleValue(v+(u==='percent'?'%':u==='number'?'':u));
defineProperty(CSS,Symbol.toStringTag,{value:'CSS',configurable:true});
const registered=new Set,highlights=new Map;
// ---- media queries ----
const queries=new Set;
class MediaQueryList extends EventTarget{
    #q;#was;constructor(k,q){if(k!==$key)illegal();super();this.#q=q;this.#was=this.matches}get media(){return this.#q}get matches(){return N.media(this.#q)}addListener(f){this.addEventListener('change',f)}removeListener(f){this.removeEventListener('change',f)}
    [heard](t,d){if(t!=='change')return;if(d>0){if(!queries.size)remember(G,'resize',mediaListener);queries.add(this)}else if(!this[$]?.get('change')?.length){queries.delete(this);if(!queries.size)forget(G,'resize',mediaListener),mediaListener.gone=false}}
    _look(){const m=this.matches;if(m!==this.#was){this.#was=m;dispatch(this,new eventKinds.MediaQueryListEvent('change',{media:this.#q,matches:m}),true)}}
}
handlers(MediaQueryList.prototype,'change');const mediaListener={f(){for(const q of [...queries])q._look()},capture:true,once:false,passive:true,gone:false};
// ---- fonts ----
const faceStates=['unloaded','loading','loaded','error'],cssFaces=new Map,plainFamily=f=>str(f).replace(/^["']|["']$/g,''),familyText=f=>/^-?[a-z_\u0080-\uffff][\w\-\u0080-\uffff]*$/i.test(f)?f:`"${f}"`;
class FontFace{ /* of a script: its bytes are here; of an @font-face rule: #id is its number */
    #b=null;#p=Promise.withResolvers();#s='unloaded';#src;#id=-1;#in=false;
    constructor(family,src,o={}){
        this.#p.promise.catch(noop);if(family===$key){this.#id=src;const [f,style,weight,range]=N.fontFace(src);Object.assign(this,{family:f,style,weight,stretch:'normal',unicodeRange:range,variant:'normal',featureSettings:'normal',display:'auto',ascentOverride:'normal',descentOverride:'normal',lineGapOverride:'normal'});return}
        if(arguments.length<2)throw new TypeError("Failed to construct 'FontFace': 2 arguments required, but only "+arguments.length+' present.');
        this.family=familyText(plainFamily(family));Object.assign(this,{style:'normal',weight:'normal',stretch:'normal',unicodeRange:'U+0-10FFFF',variant:'normal',featureSettings:'normal',display:'auto',ascentOverride:'normal',descentOverride:'normal',lineGapOverride:'normal'},o);const b=bytesOf(src);if(b){this.#b=b.slice();if(N.fontLocal(this.#b))this.#done();else{this.#s='error';this.#p.reject(new DOMException('Invalid font data in ArrayBuffer.','SyntaxError'))}}else this.#src=str(src)
    }
    get status(){return this.#id<0?this.#s:faceStates[N.fontFace(this.#id)?.[4]??0]}get loaded(){return this.#p.promise}
    #done(){this.#s='loaded';if(this.#in)this._use(true);this.#p.resolve(this)}#fail(){this.#s='error';this.#p.reject(new DOMException('A network error occurred.','NetworkError'))}
    load(){
        if(this.#id>=0){if(this.status==='unloaded'){N.fontWant(this.#id);if(fontSet._busy())this._end()}else this._end();return this.loaded}
        if(this.#s!=='unloaded')return this.loaded;this.#s='loading';
        (async()=>{for(const m of this.#src.matchAll(/(url|local)\(\s*(?:"([^"]*)"|'([^']*)'|([^"')]+?))\s*\)/g)){const at=m[2]??m[3]??m[4];if(m[1]==='local'){if(N.fontLocal(at)){this.#b=at;return this.#done()}continue}try{const r=await fetch(at);if(r.ok){const b=new Uint8Array(await r.arrayBuffer());if(N.fontLocal(b)){this.#b=b;return this.#done()}}}catch{}}this.#fail()})();return this.loaded
    }
    _end(){const s=this.status;if(s==='loaded')this.#p.resolve(this);else if(s==='error')this.#fail();return s}
    _use(on){this.#in=on;if(on&&this.#b)N.fontAdd(plainFamily(this.family),str(this.weight),this.style!=='normal',this.unicodeRange==='U+0-10FFFF'?null:this.unicodeRange,this.#b)}
    get _css(){return this.#id>=0}
}
class FontFaceSet extends EventTarget{
    #l=new Set;#r=Promise.withResolvers();#set=false;#was=new Set;constructor(k){if(k!==$key)illegal();super()}
    #all(){const l=N.fontFaces().map(i=>{let f=cssFaces.get(i);if(!f)cssFaces.set(i,f=new FontFace($key,i));return f});return [...l,...this.#l]}
    add(f){if(f._css)throw new DOMException("Failed to execute 'add' on 'FontFaceSet': Cannot add a CSS-connected FontFace.",'InvalidModificationError');if(!this.#l.has(f)){this.#l.add(f);f._use(true)}return this}delete(f){if(!this.#l.delete(f))return false;f._use(false);return true}has(f){return this.#all().includes(f)}clear(){for(const f of this.#l)f._use(false);this.#l.clear()}get size(){return this.#all().length}values(){return new Set(this.#all()).values()}keys(){return this.values()}entries(){return new Set(this.#all()).entries()}forEach(f,t){for(const x of this.#all())f.call(t,x,x,this)}[Symbol.iterator](){return this.values()}
    get status(){return N.fontsLoading()?'loading':'loaded'}get ready(){if(!this.#set&&info('ready')!=='loading'&&!N.fontsLoading())this._ready();return this.#r.promise}_ready(){if(N.fontsLoading())return;this.#set=true;this.#r.resolve(this)}
    _busy(){if(!N.fontsLoading())return true;if(this.#set){this.#set=false;this.#r=Promise.withResolvers();dispatch(this,new eventKinds.FontFaceSetLoadEvent('loading'),true)}return false}
    _came(){const good=[],bad=[];for(const f of cssFaces.values())if(!this.#was.has(f)){const s=f._end();if(s==='loaded')good.push(f);else if(s==='error')bad.push(f);else continue;this.#was.add(f)}if(N.fontsLoading())return;this._ready();dispatch(this,new eventKinds.FontFaceSetLoadEvent('loadingdone',{fontfaces:good}),true);if(bad.length)dispatch(this,new eventKinds.FontFaceSetLoadEvent('loadingerror',{fontfaces:bad}),true)}
    #match(f,t,what){const l=N.fontFaces(str(f),str(t));if(!l)throw new DOMException(`Failed to execute '${what}' on 'FontFaceSet': Could not resolve '${f}' as a font.`,'SyntaxError');const all=this.#all(),name=(/(["'])(.*?)\1\s*$|([\w-]+)\s*$/.exec(str(f))??[]),own=(name[2]??name[3]??'').toLowerCase();return all.filter(x=>x._css?l.some(i=>cssFaces.get(i)===x):plainFamily(x.family).toLowerCase()===own)}
    check(f,t=' '){return this.#match(f,t,'check').every(x=>x.status==='loaded')}load(f,t=' '){try{return Promise.all(this.#match(f,t,'load').map(x=>x.load()))}catch(e){return Promise.reject(e)}}
}
handlers(FontFaceSet.prototype,'loading loadingdone loadingerror');
const fontSet=new FontFaceSet($key);internal['-fonts']=()=>fontSet._came();
// ---- geometry ----
class DOMPointReadOnly{constructor(x=0,y=0,z=0,w=1){defineProperty(this,'_',{value:[+x,+y,+z,+w]})}get x(){return this._[0]}get y(){return this._[1]}get z(){return this._[2]}get w(){return this._[3]}matrixTransform(m){return new DOMMatrix(m).transformPoint(this)}toJSON(){const {x,y,z,w}=this;return {x,y,z,w}}static fromPoint(p={}){return new this(p.x,p.y,p.z,p.w)}}
class DOMPoint extends DOMPointReadOnly{}
for(const [i,k] of ['x','y','z','w'].entries())defineProperty(DOMPoint.prototype,k,{get(){return this._[i]},set(v){this._[i]=+v},enumerable:true,configurable:true});
class DOMQuad{constructor(a,b,c,d){this.p1=DOMPoint.fromPoint(a);this.p2=DOMPoint.fromPoint(b);this.p3=DOMPoint.fromPoint(c);this.p4=DOMPoint.fromPoint(d)}getBounds(){const l=[this.p1,this.p2,this.p3,this.p4],x=Math.min(...l.map(p=>p.x)),y=Math.min(...l.map(p=>p.y));return new DOMRect(x,y,Math.max(...l.map(p=>p.x))-x,Math.max(...l.map(p=>p.y))-y)}static fromRect(r){return new DOMQuad({x:r.x,y:r.y},{x:r.x+r.width,y:r.y},{x:r.x+r.width,y:r.y+r.height},{x:r.x,y:r.y+r.height})}toJSON(){const {p1,p2,p3,p4}=this;return {p1,p2,p3,p4}}}
const unit4=()=>[1,0,0,0,0,1,0,0,0,0,1,0,0,0,0,1],mul4=(a,b)=>{const o=new Array(16);for(let c=0;c<4;c++)for(let r=0;r<4;r++)o[c*4+r]=a[r]*b[c*4]+a[4+r]*b[c*4+1]+a[8+r]*b[c*4+2]+a[12+r]*b[c*4+3];return o},rad=Math.PI/180;
const turn4=(x,y,z,a)=>{const l=Math.hypot(x,y,z);if(!l)return unit4();x/=l;y/=l;z/=l;const s=Math.sin(a*rad),c=Math.cos(a*rad),t=1-c;return [t*x*x+c,t*x*y+s*z,t*x*z-s*y,0,t*x*y-s*z,t*y*y+c,t*y*z+s*x,0,t*x*z+s*y,t*y*z-s*x,t*z*z+c,0,0,0,0,1]};
function matrixText(t){let m=unit4(),flat=true;const px=v=>{const k=lengthNumber(v);if(/%|em|vw|vh/.test(v))fail('SyntaxError','The length depends on an element');return k},ang=v=>{const k=parseFloat(v);return /rad$/.test(v)&&!/grad$/.test(v)?k/rad:/turn$/.test(v)?k*360:/grad$/.test(v)?k*0.9:k};t=str(t).trim();if(t&&t!=='none'&&!/^(\s*[\w]+\([^)]*\)\s*)+$/.test(t))fail('SyntaxError','The transform can\'t be read');for(const [,f,args] of t.matchAll(/(\w+)\(([^)]*)\)/g)){const a=args.split(/\s*,\s*|\s+/).filter(Boolean),n=a.map(parseFloat);let k=unit4();if(f==='matrix'){k[0]=n[0];k[1]=n[1];k[4]=n[2];k[5]=n[3];k[12]=n[4];k[13]=n[5]}else if(f==='matrix3d'){k=n;flat=false}else if(/^translate/.test(f)){if(f==='translateX')k[12]=px(a[0]);else if(f==='translateY')k[13]=px(a[0]);else if(f==='translateZ'){k[14]=px(a[0]);flat=false}else{k[12]=px(a[0]);k[13]=a[1]?px(a[1]):0;if(f==='translate3d'){k[14]=px(a[2]);flat=false}}}else if(/^scale/.test(f)){if(f==='scaleX')k[0]=n[0];else if(f==='scaleY')k[5]=n[0];else if(f==='scaleZ'){k[10]=n[0];flat=false}else{k[0]=n[0];k[5]=n[1]??n[0];if(f==='scale3d'){k[10]=n[2];flat=false}}}else if(f==='rotate'||f==='rotateZ')k=turn4(0,0,1,ang(a[0]));else if(f==='rotateX'){k=turn4(1,0,0,ang(a[0]));flat=false}else if(f==='rotateY'){k=turn4(0,1,0,ang(a[0]));flat=false}else if(f==='rotate3d'){k=turn4(n[0],n[1],n[2],ang(a[3]));flat=false}else if(/^skew/.test(f)){if(f!=='skewY')k[4]=Math.tan(ang(a[0])*rad);if(f==='skewY')k[1]=Math.tan(ang(a[0])*rad);else if(a[1])k[1]=Math.tan(ang(a[1])*rad)}else if(f==='perspective'){k[11]=-1/px(a[0]);flat=false}m=mul4(m,k)}return [m,flat]}
class DOMMatrixReadOnly{
    constructor(v){let m=unit4(),flat=true;if(typeof v==='string')[m,flat]=matrixText(v);else if(v instanceof DOMMatrixReadOnly){m=v._.slice();flat=v.is2D}else if(v&&typeof v==='object'&&v.length===undefined){for(const [i,k] of names4.entries())if(v[k]!==undefined)m[i]=+v[k];for(const k in flat4)if(v[k]!==undefined)m[flat4[k]]=+v[k];flat=v.is2D??true}else if(v!==undefined){v=Array.from(v,Number);if(v.length===6){m[0]=v[0];m[1]=v[1];m[4]=v[2];m[5]=v[3];m[12]=v[4];m[13]=v[5]}else if(v.length===16){m=v;flat=false}else throw new TypeError('A matrix has 6 or 16 numbers')}defineProperties(this,{_:{value:m,writable:true},_f:{value:flat,writable:true}})}
    get is2D(){return this._f}get isIdentity(){return this._.every((v,i)=>v===(i%5?0:1))}#with(k,flat=true){const o=new DOMMatrix(this);o._=mul4(this._,k);o._f=this._f&&flat;return o}
    multiply(m){m=new DOMMatrix(m);return this.#with(m._,m._f)}translate(x=0,y=0,z=0){const k=unit4();k[12]=+x;k[13]=+y;k[14]=+z;return this.#with(k,!z)}scale(x=1,y,z=1,ox=0,oy=0,oz=0){const k=unit4();k[0]=+x;k[5]=y===undefined?+x:+y;k[10]=+z;return ox||oy||oz?this.translate(ox,oy,oz).#with(k,z===1).translate(-ox,-oy,-oz):this.#with(k,z===1)}scaleNonUniform(x=1,y=1){return this.scale(x,y)}scale3d(s=1,x=0,y=0,z=0){return this.scale(s,s,s,x,y,z)}
    rotate(x=0,y,z){if(y===undefined&&z===undefined)return this.#with(turn4(0,0,1,+x));let o=this.#with(turn4(0,0,1,+(z??0)));o=o.#with(turn4(0,1,0,+(y??0)),!y);return o.#with(turn4(1,0,0,+x),!x)}rotateAxisAngle(x,y,z,a){return this.#with(turn4(x,y,z,a),!x&&!y)}rotateFromVector(x=0,y=0){return this.rotate(Math.atan2(y,x)/rad)}skewX(a=0){const k=unit4();k[4]=Math.tan(a*rad);return this.#with(k)}skewY(a=0){const k=unit4();k[1]=Math.tan(a*rad);return this.#with(k)}flipX(){return this.scale(-1,1)}flipY(){return this.scale(1,-1)}
    inverse(){const m=this._,o=new DOMMatrix(this),a=[...Array(4)].map((_,r)=>[m[r],m[4+r],m[8+r],m[12+r],+(r===0),+(r===1),+(r===2),+(r===3)]);for(let c=0;c<4;c++){let p=c;for(let r=c+1;r<4;r++)if(Math.abs(a[r][c])>Math.abs(a[p][c]))p=r;if(!a[p][c]){o._=Array(16).fill(NaN);o._f=false;return o}[a[c],a[p]]=[a[p],a[c]];const d=a[c][c];for(let k=0;k<8;k++)a[c][k]/=d;for(let r=0;r<4;r++)if(r!==c){const f=a[r][c];if(f)for(let k=0;k<8;k++)a[r][k]-=f*a[c][k]}}for(let r=0;r<4;r++)for(let c=0;c<4;c++)o._[c*4+r]=a[r][4+c];return o}
    transformPoint(p={}){const {x=0,y=0,z=0,w=1}=p,m=this._;return new DOMPoint(m[0]*x+m[4]*y+m[8]*z+m[12]*w,m[1]*x+m[5]*y+m[9]*z+m[13]*w,m[2]*x+m[6]*y+m[10]*z+m[14]*w,m[3]*x+m[7]*y+m[11]*z+m[15]*w)}toFloat32Array(){return new Float32Array(this._)}toFloat64Array(){return new Float64Array(this._)}
    toString(){const m=this._,n=v=>+v.toPrecision(6);return this._f?`matrix(${[m[0],m[1],m[4],m[5],m[12],m[13]].map(n).join(', ')})`:`matrix3d(${m.map(n).join(', ')})`}toJSON(){const o={};for(const k in flat4)o[k]=this[k];for(const k of names4)o[k]=this[k];return {...o,is2D:this.is2D,isIdentity:this.isIdentity}}static fromMatrix(m){return new this(m)}static fromFloat32Array(a){return new this(a)}static fromFloat64Array(a){return new this(a)}
}
const names4=[];for(let c=1;c<5;c++)for(let r=1;r<5;r++)names4.push('m'+c+r);const flat4={a:0,b:1,c:4,d:5,e:12,f:13};
class DOMMatrix extends DOMMatrixReadOnly{#set(o){this._=o._;this._f=o._f;return this}multiplySelf(m){return this.#set(this.multiply(m))}preMultiplySelf(m){return this.#set(new DOMMatrix(m).multiply(this))}translateSelf(...a){return this.#set(this.translate(...a))}scaleSelf(...a){return this.#set(this.scale(...a))}scale3dSelf(...a){return this.#set(this.scale3d(...a))}rotateSelf(...a){return this.#set(this.rotate(...a))}rotateAxisAngleSelf(...a){return this.#set(this.rotateAxisAngle(...a))}rotateFromVectorSelf(...a){return this.#set(this.rotateFromVector(...a))}skewXSelf(a){return this.#set(this.skewX(a))}skewYSelf(a){return this.#set(this.skewY(a))}invertSelf(){return this.#set(this.inverse())}setMatrixValue(t){return this.#set(new DOMMatrix(t))}}
for(const [C,w] of [[DOMMatrixReadOnly,false],[DOMMatrix,true]])for(const [k,i] of [...names4.map((k,i)=>[k,i]),...Object.entries(flat4)])defineProperty(C.prototype,k,{get(){return this._[i]},...(w?{set(v){this._[i]=+v;if(![0,1,4,5,12,13].includes(i)&&+v!==(i%5?0:1))this._f=false}}:{}),enumerable:true,configurable:true});
// ---- animations by scripts ----
const running=new Set;
class AnimationTimeline{}class DocumentTimeline extends AnimationTimeline{get currentTime(){return N.now()}}
const timeline=new DocumentTimeline;
const frameName=k=>k==='cssOffset'?'offset':k==='cssFloat'?'float':k.startsWith('--')?k:k.replace(/^(webkit|Webkit)(?=[A-Z])/,'-webkit').replace(/[A-Z]/g,c=>'-'+c.toLowerCase());
function readFrames(f){
    let l=[];if(f==null)return l;
    if(typeof f[Symbol.iterator]==='function')l=[...f].map(k=>({offset:null,easing:'linear',composite:'auto',...k}));
    else{const by=new Map;for(const k in f){if(k==='easing'||k==='composite'||k==='offset')continue;const v=isArray(f[k])?f[k]:[f[k]];v.forEach((x,i)=>{const o=isArray(f.offset)?f.offset[i]:v.length===1?1:i/(v.length-1);if(!by.has(o))by.set(o,{offset:o,easing:isArray(f.easing)?f.easing[i%f.easing.length]:f.easing??'linear',composite:'auto'});by.get(o)[k]=x})}l=[...by.values()].sort((a,b)=>a.offset-b.offset)}
    if(l.length&&l.at(-1).offset===null)l.at(-1).offset=1;if(l.length>1&&l[0].offset===null)l[0].offset=0;
    for(let i=0;i<l.length;i++)if(l[i].offset===null){let j=i;while(l[j].offset===null)j++;const a=l[i-1].offset,b=l[j].offset;for(let k=i;k<j;k++)l[k].offset=a+(b-a)*(k-i+1)/(j-i+1)}
    return l;
}
class AnimationEffect{}
class KeyframeEffect extends AnimationEffect{
    #t;#f;#o;constructor(target,frames,o){super();this.#t=target;this.#f=readFrames(frames);this.#o={delay:0,endDelay:0,fill:'auto',iterationStart:0,iterations:1,duration:'auto',direction:'normal',easing:'linear',...(typeof o==='number'?{duration:o}:o)};this.pseudoElement=this.#o.pseudoElement??null;this.composite=this.#o.composite??'replace'}
    get target(){return this.#t}set target(v){this.#t=v}getKeyframes(){return this.#f.map(k=>({...k,computedOffset:k.offset}))}setKeyframes(f){this.#f=readFrames(f)}getTiming(){const {pseudoElement,composite,id,...t}=this.#o;return t}updateTiming(o){Object.assign(this.#o,o)}
    get _length(){const d=this.#o.duration;return d==='auto'?0:+d}get _end(){return Math.max(0,this.#o.delay+this._length*this.#o.iterations+this.#o.endDelay)}
    getComputedTiming(){return {...this.getTiming(),fill:this.#o.fill==='auto'?'none':this.#o.fill,duration:this._length,activeDuration:this._length*this.#o.iterations,endTime:this._end,localTime:null,progress:null,currentIteration:null}}
    _progress(t){ // null: no effect at this time
        const o=this.#o,d=this._length,active=d*o.iterations,fill=o.fill,x=t-o.delay;let p;
        if(x<0){if(fill!=='backwards'&&fill!=='both')return null;p=o.iterationStart}else if(x>=active){if(fill!=='forwards'&&fill!=='both')return null;p=o.iterationStart+o.iterations}else p=o.iterationStart+(d?x/d:0);
        let n=p===Infinity?Infinity:Math.floor(p),k=p===Infinity?1:p-n;if(k===0&&x>=active&&o.iterations){k=1;n--}const back=o.direction==='reverse'||o.direction==='alternate'&&n%2===1||o.direction==='alternate-reverse'&&n%2===0;return N.ease(str(o.easing),back?1-k:k);
    }
    _apply(key,t){
        const e=this.#t;if(!e)return;const p=t===null?null:this._progress(t);if(p===null){N.override(e,key,null);return}
        const names=new Set;for(const k of this.#f)for(const n in k)if(n!=='offset'&&n!=='easing'&&n!=='composite')names.add(n);
        let text='';for(const n of names){const own=this.#f.filter(k=>n in k),css=frameName(n);let a=null,b=null;for(const k of own)if(k.offset<=p&&(k.offset<1||p>=1))a=k;for(const k of own)if(k.offset>p||p>=1&&k.offset===1){b=k;break}if(p>=1&&own.at(-1)?.offset===1){text+=`${css}:${own.at(-1)[n]};`;continue}const base=()=>{N.override(e,key,null);return N.computed(e,0,css)};const x=a?str(a[n]):base(),y=b?str(b[n]):base(),s=a?a.offset:0,z=b?b.offset:1,q=z>s?N.ease(str(a?.easing??'linear'),(p-s)/(z-s)):1;text+=`${css}:${N.mix(css,x,y,q)};`}
        N.override(e,key,text);
    }
}
let animationId=0;
class Animation extends EventTarget{
    #e;#s=null;#h=null;#r=1;#f=Promise.withResolvers();#done=false;#k=++animationId;id='';
    constructor(e=null,t=timeline){super();this.#e=e;this.timeline=t;this.#f.promise.catch(noop)}
    get effect(){return this.#e}set effect(v){this.#e=v}get startTime(){return this.#s}set startTime(v){this.#s=v;this.#h=null}get currentTime(){return this.#h!==null?this.#h:this.#s===null?null:(N.now()-this.#s)*this.#r}set currentTime(v){if(v===null)return;if(this.#h!==null)this.#h=+v;else{this.#s=N.now()-v/(this.#r||1)}this._tick()}get playbackRate(){return this.#r}set playbackRate(v){const t=this.currentTime;this.#r=+v;if(t!==null)this.currentTime=t}updatePlaybackRate(v){this.playbackRate=v}
    get playState(){const t=this.currentTime;return t===null?'idle':this.#h!==null&&!this.#done?'paused':this.#done?'finished':'running'}get pending(){return false}get replaceState(){return 'active'}get ready(){return Promise.resolve(this)}get finished(){return this.#f.promise}
    play(){const end=this.#e?._end??0;let t=this.currentTime;if(t===null||this.#r>0&&t>=end||t<0)t=this.#r<0?end:0;if(this.#r<0&&t<=0)t=end;if(this.#done){this.#done=false;this.#f=Promise.withResolvers();this.#f.promise.catch(noop)}this.#h=null;this.#s=N.now()-t/(this.#r||1);running.add(this);N.wantFrame();this._tick()}
    pause(){const t=this.currentTime??0;this.#h=t}reverse(){this.#r=-this.#r;const t=this.#h??0;this.play()}finish(){const end=this.#e?._end??0;this.#h=this.#r<0?0:end===Infinity?fail('InvalidStateError','The animation has no end'):end;this.#finish()}
    cancel(){if(this.#s===null&&this.#h===null)return;this.#s=this.#h=null;running.delete(this);this.#e?._apply(this.#k,null);if(!this.#done){this.#f.reject(new DOMException('The animation was cancelled','AbortError'));this.#f=Promise.withResolvers();this.#f.promise.catch(noop)}this.#done=false;const e=new eventKinds.AnimationPlaybackEvent('cancel');N.timer(()=>dispatch(this,e,true),0)}
    #finish(){this.#done=true;running.delete(this);this.#e?._apply(this.#k,this.#h);this.#f.resolve(this);const e=new eventKinds.AnimationPlaybackEvent('finish',{currentTime:this.#h,timelineTime:N.now()});queue(()=>dispatch(this,e,true))}
    persist(){}commitStyles(){const e=this.#e?.target;if(e)for(const k of this.#e.getKeyframes())for(const n in k)if(!/^(offset|easing|composite|computedOffset)$/.test(n))e.style.setProperty(frameName(n),N.computed(e,0,frameName(n)))}
    _tick(){if(this.#done&&this.#h===null)return;const t=this.currentTime,end=this.#e?._end??0;if(t===null)return;if(this.#h===null&&(this.#r>0&&t>=end||this.#r<0&&t<=0)){this.#h=this.#r>0?end:0;this.#finish()}else this.#e?._apply(this.#k,t)}
}
handlers(Animation.prototype,'finish cancel remove');
def(Element.prototype,{animate(f,o){const a=new Animation(new KeyframeEffect(this,f,o));if(typeof o==='object'&&o?.id)a.id=str(o.id);a.play();return a},getAnimations(o){return [...running].filter(a=>a.effect?.target===this||o?.subtree&&this.contains(a.effect?.target))}});
expose({CSSStyleDeclaration,MediaList,CSSRuleList,CSSRule,CSSGroupingRule,CSSStyleRule,CSSConditionRule,CSSMediaRule,CSSSupportsRule,CSSContainerRule,CSSLayerBlockRule,CSSLayerStatementRule,CSSScopeRule,CSSStartingStyleRule,CSSImportRule,CSSNamespaceRule,CSSFontFaceRule,CSSPageRule,CSSKeyframeRule,CSSKeyframesRule,CSSPropertyRule,CSSCounterStyleRule,StyleSheet,CSSStyleSheet,StyleSheetList,CSSStyleValue,MediaQueryList,FontFace,FontFaceSet,DOMPointReadOnly,DOMPoint,DOMQuad,DOMMatrixReadOnly,DOMMatrix,AnimationTimeline,DocumentTimeline,AnimationEffect,KeyframeEffect,Animation});
defineProperty(G,'CSS',{value:CSS,writable:true,configurable:true});defineProperty(G,'WebKitCSSMatrix',{value:DOMMatrix,writable:true,configurable:true});defineProperty(G,'SVGMatrix',{value:DOMMatrix,writable:true,configurable:true});
