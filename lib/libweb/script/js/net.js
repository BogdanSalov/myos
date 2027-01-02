// Addresses, blobs, streams, fetch(), XMLHttpRequest, sockets, messages,
// storage, cloning and crypto over net.c, storage.c and native.c.
const utf8=t=>new Uint8Array(N.encode(t)),join=(l,n)=>{if(l.length===1&&l[0].byteLength===(n??l[0].byteLength))return l[0];n??=l.reduce((s,b)=>s+b.byteLength,0);const o=new Uint8Array(n);let i=0;for(const b of l){o.set(b,i);i+=b.byteLength}return o},exact=b=>b.byteOffset===0&&b.byteLength===b.buffer.byteLength?b.buffer:b.slice().buffer,text8=b=>N.decode(b,'utf-8',false);
const later=(f,...a)=>N.task(f,a);
// ---- addresses ----
const formEncode=t=>encodeURIComponent(t.toWellFormed()).replace(/%20/g,'+').replace(/[!'()~]/g,c=>'%'+c.charCodeAt(0).toString(16).toUpperCase()),formDecode=t=>{t=t.replaceAll('+',' ');if(!t.includes('%'))return t;try{return decodeURIComponent(t)}catch{const b=[];const u=utf8(t);for(let i=0;i<u.length;i++)if(u[i]===37&&/^[\da-f]{2}$/i.test(String.fromCharCode(u[i+1],u[i+2]))){b.push(parseInt(String.fromCharCode(u[i+1],u[i+2]),16));i+=2}else b.push(u[i]);return text8(new Uint8Array(b))}};
const readQuery=t=>{const l=[];for(const p of t.split('&')){if(!p)continue;const i=p.indexOf('=');l.push(i<0?[formDecode(p),'']:[formDecode(p.slice(0,i)),formDecode(p.slice(i+1))])}return l};
class URLSearchParams{
    #l=[];#u=null;
    constructor(v=''){if(typeof v==='object'&&v){if(typeof v[Symbol.iterator]==='function'){for(const p of v){const q=[...p];if(q.length!==2)throw new TypeError('A pair has two parts');this.#l.push([str(q[0]),str(q[1])])}}else for(const k of own(v))this.#l.push([str(k),str(v[k])])}else{v=str(v);this.#l=readQuery(v[0]==='?'?v.slice(1):v)}}
    _of(u,q){this.#u=u;this.#l=readQuery(q)}#set(){this.#u?._query(this.toString())}
    get size(){return this.#l.length}append(k,v){this.#l.push([str(k),str(v)]);this.#set()}delete(k,v){k=str(k);this.#l=this.#l.filter(p=>p[0]!==k||v!==undefined&&p[1]!==str(v));this.#set()}get(k){k=str(k);return this.#l.find(p=>p[0]===k)?.[1]??null}getAll(k){k=str(k);return this.#l.filter(p=>p[0]===k).map(p=>p[1])}has(k,v){k=str(k);return this.#l.some(p=>p[0]===k&&(v===undefined||p[1]===str(v)))}
    set(k,v){k=str(k);const i=this.#l.findIndex(p=>p[0]===k);if(i<0)this.#l.push([k,str(v)]);else{this.#l[i]=[k,str(v)];this.#l=this.#l.filter((p,j)=>j<=i||p[0]!==k)}this.#set()}sort(){this.#l.sort((a,b)=>a[0]<b[0]?-1:a[0]>b[0]?1:0);this.#set()}forEach(f,t){for(const [k,v] of this)f.call(t,v,k,this)}
    *entries(){for(let i=0;i<this.#l.length;i++)yield [this.#l[i][0],this.#l[i][1]]}*keys(){for(const p of this.#l)yield p[0]}*values(){for(const p of this.#l)yield p[1]}[Symbol.iterator](){return this.entries()}toString(){return this.#l.map(([k,v])=>formEncode(k)+'='+formEncode(v)).join('&')}
}
const PROTOCOL=1,USER=2,PASS=3,HOST=4,HOSTNAME=5,PORT=6,PATH=7,SEARCH=8,HASH=9,ORIGIN=10;
class URL{
    #p;#q=null;
    constructor(u,b){const bad=()=>{throw new TypeError(`'${u}' is not a valid URL`)};let base=null;if(b!==undefined){base=N.resolve('about:blank#',str(b));if(!/^[a-z][a-z\d+.-]*:/i.test(str(b).trim())||base===null)bad()}u=str(u);const t=base===null&&!/^\s*[a-z][a-z\d+.-]*:/i.test(u)?null:N.resolve(base??'about:blank#',u);const p=t===null?null:N.split(t);if(!p)bad();this.#p=p}
    #set(i,v){const p=this.#p.slice();p[i]=v;const auth=p[USER]||p[PASS]?p[USER]+(p[PASS]?':'+p[PASS]:'')+'@':'',host=i===HOSTNAME||i===PORT?p[HOSTNAME]+(p[PORT]?':'+p[PORT]:''):p[HOST],slashes=this.#p[0].startsWith('//',this.#p[PROTOCOL].length);const q=N.resolve('about:blank#',p[PROTOCOL]+(slashes?'//'+auth+host:'')+p[PATH]+p[SEARCH]+p[HASH]),n=q===null?null:N.split(q);if(n)this.#p=n}
    get href(){return this.#p[0]}set href(v){const t=N.resolve('about:blank#',str(v)),p=t===null?null:N.split(t);if(!p)throw new TypeError('Not a valid URL');this.#p=p;this.#sync()}toString(){return this.#p[0]}toJSON(){return this.#p[0]}get origin(){return this.#p[ORIGIN]}#sync(){this.#q?._of(this,this.#p[SEARCH].slice(1))}
    get protocol(){return this.#p[PROTOCOL]}set protocol(v){this.#set(PROTOCOL,str(v).replace(/:.*$/,'')+':')}get username(){return this.#p[USER]}set username(v){this.#set(USER,encodeURIComponent(v))}get password(){return this.#p[PASS]}set password(v){this.#set(PASS,encodeURIComponent(v))}get host(){return this.#p[HOST]}set host(v){if(v)this.#set(HOST,str(v).split(/[\/?#]/)[0])}get hostname(){return this.#p[HOSTNAME]}set hostname(v){if(v)this.#set(HOSTNAME,str(v).split(/[\/?#:]/)[0])}get port(){return this.#p[PORT]}set port(v){v=str(v);const m=/^\d+/.exec(v);if(v===''||m&&+m[0]<65536)this.#set(PORT,m?.[0]??'')}
    get pathname(){return this.#p[PATH]}set pathname(v){v=str(v).replace(/\?/g,'%3F').replace(/#/g,'%23');this.#set(PATH,v[0]==='/'||!this.#p[HOST]?v:'/'+v)}get search(){return this.#p[SEARCH]}set search(v){v=str(v).replace(/#/g,'%23');this.#set(SEARCH,v===''||v==='?'?'':v[0]==='?'?v:'?'+v);this.#sync()}get hash(){return this.#p[HASH]}set hash(v){v=str(v);this.#set(HASH,v===''||v==='#'?'':v[0]==='#'?v:'#'+v)}
    get searchParams(){if(!this.#q){this.#q=new URLSearchParams;this.#sync()}return this.#q}_query(q){this.#set(SEARCH,q?'?'+q:'')}
    static canParse(u,b){try{new URL(u,b);return true}catch{return false}}static parse(u,b){try{return new URL(u,b)}catch{return null}}
    static createObjectURL(b){if(!(b instanceof Blob))return 'blob:null/'+crypto.randomUUID();const u=`blob:${info('origin')}/${crypto.randomUUID()}`;N.blobPut(u,blobBytes(b),b.type);blobUrls.set(u,b);return u}static revokeObjectURL(u){N.blobDrop(str(u));blobUrls.delete(str(u))}
}
for(const k of ['_query'])defineProperty(URL.prototype,k,{enumerable:false});
const blobUrls=new Map;
// ---- blobs ----
let blobBytes,blobOf;
class Blob{
    #b;#t;static{blobBytes=b=>typeof b.#b==='function'?b.#b=b.#b():b.#b;blobOf=(b,t)=>{const o=new Blob;o.#b=b;o.#t=t;return o}}
    constructor(l,o){const p=[];if(l!==undefined){if(typeof l!=='object'||!l||typeof l[Symbol.iterator]!=='function')throw new TypeError('The parts of a Blob are a list');for(const x of l){const b=x instanceof Blob?blobBytes(x):bytesOf(x);p.push(b??utf8(o?.endings==='native'?str(x).replace(/\r\n?/g,'\n'):str(x)))}}this.#b=join(p.length===1?[p[0].slice()]:p);this.#t=/^[\x20-\x7e]*$/.test(o?.type??'')?str(o?.type??'').toLowerCase():''}
    get size(){return blobBytes(this).length}get type(){return this.#t}slice(a=0,b=this.size,t=''){return blobOf(blobBytes(this).slice(a,b),str(t).toLowerCase())}text(){return Promise.resolve(text8(blobBytes(this)))}arrayBuffer(){return Promise.resolve(blobBytes(this).slice().buffer)}bytes(){return Promise.resolve(blobBytes(this).slice())}stream(){const b=blobBytes(this);return new ReadableStream({start(c){if(b.length)c.enqueue(b.slice());c.close()}})}
    _take(b){this.#b=b}
}
defineProperty(Blob.prototype,'_take',{enumerable:false});
class File extends Blob{#n;#d;constructor(l,n,o){need(arguments,2,'File');super(l,o);this.#n=str(n);this.#d=o?.lastModified??Date.now()}get name(){return this.#n}get lastModified(){return this.#d}get lastModifiedDate(){return new Date(this.#d)}get webkitRelativePath(){return ''}}
const mimeOf={png:'image/png',jpg:'image/jpeg',jpeg:'image/jpeg',gif:'image/gif',webp:'image/webp',svg:'image/svg+xml',txt:'text/plain',html:'text/html',htm:'text/html',css:'text/css',js:'text/javascript',json:'application/json',pdf:'application/pdf',zip:'application/zip',csv:'text/csv',xml:'text/xml',mp3:'audio/mpeg',mp4:'video/mp4'};
function fileAt(path){const n=path.slice(path.lastIndexOf('/')+1),f=new File([],n,{type:mimeOf[n.slice(n.lastIndexOf('.')+1).toLowerCase()]??''});f._take(()=>new Uint8Array(N.readFile(path)??0));return f}
class FileList{#l;constructor(k,l){if(k!==$key)illegal();this.#l=l}get length(){return this.#l.length}item(i){return this.#l[i]??null}}
indexed(FileList.prototype,function(i){return this.item(i)??undefined});hide(FileList.prototype,{[Symbol.iterator]:Array.prototype.values});
class FileReader extends EventTarget{
    #s=0;#r=null;#e=null;#n=0;get readyState(){return this.#s}get result(){return this.#r}get error(){return this.#e}
    #go(b,f){if(this.#s===1)fail('InvalidStateError','The reader is busy');if(!(b instanceof Blob))throw new TypeError('The argument is not a Blob');this.#s=1;this.#r=null;const n=++this.#n;later(()=>{if(n!==this.#n)return;const d=blobBytes(b),o={lengthComputable:true,loaded:d.length,total:d.length};dispatch(this,new ProgressEvent('loadstart',{...o,loaded:0}),true);this.#r=f(d,b);this.#s=2;dispatch(this,new ProgressEvent('progress',o),true);dispatch(this,new ProgressEvent('load',o),true);if(this.#s===2)dispatch(this,new ProgressEvent('loadend',o),true)})}
    readAsText(b,e='utf-8'){this.#go(b,d=>N.decode(d,N.encodingName(str(e))??'utf-8',false))}readAsArrayBuffer(b){this.#go(b,d=>d.slice().buffer)}readAsDataURL(b){this.#go(b,d=>`data:${b.type||'application/octet-stream'};base64,${N.toBase64(d)}`)}readAsBinaryString(b){this.#go(b,d=>N.latinText(d))}
    abort(){if(this.#s!==1)return;this.#n++;this.#s=2;this.#r=null;this.#e=new DOMException('The reading was aborted','AbortError');dispatch(this,new ProgressEvent('abort'),true);dispatch(this,new ProgressEvent('loadend'),true)}
}
constants(FileReader,{EMPTY:0,LOADING:1,DONE:2});handlers(FileReader.prototype,'loadstart progress load abort error loadend');
class FormData{
    #l=[];constructor(f,b){if(f===undefined)return;if(!(f instanceof kinds.HTMLFormElement))throw new TypeError('The argument is not a form');const v=N.formData(f,b??null);for(let i=0;i<v.length;i+=4){const [n,x,file,t]=v.slice(i,i+4);this.#l.push([n,file===null?x??'':x?fileAt(x):new File([],'',{type:'application/octet-stream'})])}for(const [e,v] of customValues(f))if(v instanceof FormData)for(const p of v)this.#l.push(p);else if(v!==null&&e.getAttribute('name'))this.#l.push([e.getAttribute('name'),v]);dispatch(f,new eventKinds.FormDataEvent('formdata',{bubbles:true,formData:this}),true)}
    #v(v,n){return v instanceof Blob?v instanceof File&&n===undefined?v:new File([v],n??v.name??'blob',{type:v.type}):str(v)}append(k,v,n){this.#l.push([str(k),this.#v(v,n)])}set(k,v,n){k=str(k);v=this.#v(v,n);const i=this.#l.findIndex(p=>p[0]===k);if(i<0)this.#l.push([k,v]);else{this.#l[i]=[k,v];this.#l=this.#l.filter((p,j)=>j<=i||p[0]!==k)}}delete(k){k=str(k);this.#l=this.#l.filter(p=>p[0]!==k)}get(k){k=str(k);return this.#l.find(p=>p[0]===k)?.[1]??null}getAll(k){k=str(k);return this.#l.filter(p=>p[0]===k).map(p=>p[1])}has(k){k=str(k);return this.#l.some(p=>p[0]===k)}
    *entries(){for(const p of this.#l)yield [p[0],p[1]]}*keys(){for(const p of this.#l)yield p[0]}*values(){for(const p of this.#l)yield p[1]}[Symbol.iterator](){return this.entries()}forEach(f,t){for(const [k,v] of this)f.call(t,v,k,this)}
}
const customValues=f=>[...f.querySelectorAll('*')].filter(e=>internalValues.has(e)).map(e=>[e,internalValues.get(e)]);
// ---- streams ----
const sizes=(s,d=1)=>({high:s?.highWaterMark??d,size:s?.size??(()=>1)}),settled=p=>{p.catch(noop);return p};
class ReadableStreamDefaultController{
    #s;constructor(k,s){if(k!==$key)illegal();this.#s=s}get desiredSize(){const s=this.#s;return s.state==='errored'?null:s.state==='closed'?0:s.high-s.total}get byobRequest(){return null}
    enqueue(v){const s=this.#s;if(s.closing||s.state!=='readable')throw new TypeError('The stream is closed');if(s.bytes&&!ArrayBuffer.isView(v))throw new TypeError('The chunk is not bytes');const r=s.reads.shift();if(r)r.resolve({value:v,done:false});else{const n=+s.size(v);s.queue.push([v,n]);s.total+=n}pull(s)}
    close(){const s=this.#s;if(s.closing||s.state!=='readable')throw new TypeError('The stream is closed');s.closing=true;if(!s.queue.length)closeStream(s)}error(e){errorStream(this.#s,e)}
}
class ReadableByteStreamController extends ReadableStreamDefaultController{}
const closeStream=s=>{if(s.state!=='readable')return;s.state='closed';for(const r of s.reads)r.resolve({value:undefined,done:true});s.reads=[];s.end.resolve()},errorStream=(s,e)=>{if(s.state!=='readable')return;s.state='errored';s.error=e;s.queue=[];s.total=0;for(const r of s.reads)r.reject(e);s.reads=[];s.end.reject(e)};
function pull(s){if(!s.started||s.state!=='readable'||s.closing||!s.source.pull||!(s.reads.length||s.high-s.total>0))return;if(s.pulling){s.again=true;return}s.pulling=true;let p;try{p=Promise.resolve(s.source.pull(s.control))}catch(e){p=Promise.reject(e)}p.then(()=>{s.pulling=false;if(s.again){s.again=false;pull(s)}},e=>errorStream(s,e))}
const readFrom=s=>{s.touched=true;if(s.queue.length){const [v,n]=s.queue.shift();s.total-=n;if(s.closing&&!s.queue.length)closeStream(s);else pull(s);return Promise.resolve({value:v,done:false})}if(s.state==='closed')return Promise.resolve({value:undefined,done:true});if(s.state==='errored')return Promise.reject(s.error);const r=Promise.withResolvers();s.reads.push(r);pull(s);return r.promise};
const cancelStream=(s,e)=>{s.touched=true;if(s.state==='closed')return Promise.resolve();if(s.state==='errored')return Promise.reject(s.error);s.queue=[];closeStream(s);try{return Promise.resolve(s.source.cancel?.(e)).then(noop)}catch(x){return Promise.reject(x)}};
let rs; // the inside of a ReadableStream
class ReadableStream{
    #s;static{rs=r=>r.#s}
    constructor(source={},strategy){const s=this.#s={state:'readable',queue:[],total:0,reads:[],source:source??{},end:Promise.withResolvers(),bytes:source?.type==='bytes',reader:null,...sizes(strategy,source?.type==='bytes'?0:1)};settled(s.end.promise);s.control=new (s.bytes?ReadableByteStreamController:ReadableStreamDefaultController)($key,s);const r=s.source.start?.(s.control);Promise.resolve(r).then(()=>{s.started=true;pull(s)},e=>errorStream(s,e))}
    get locked(){return !!this.#s.reader}cancel(e){return this.locked?Promise.reject(new TypeError('The stream is locked')):cancelStream(this.#s,e)}getReader(o){return o?.mode==='byob'?new ReadableStreamBYOBReader(this):new ReadableStreamDefaultReader(this)}
    tee(){const r=this.getReader(),c=[];let wait=false;const go=()=>{if(wait)return;wait=true;r.read().then(({value,done})=>{wait=false;for(const k of c)if(k)try{if(done)k.close();else k.enqueue(value)}catch{}},e=>{for(const k of c)k?.error(e)})};const one=i=>new ReadableStream({start(k){c[i]=k},pull:go,cancel(e){c[i]=null;if(!c[0]&&!c[1])return r.cancel(e)}});return [one(0),one(1)]}
    async pipeTo(w,{preventClose,preventAbort,preventCancel,signal}={}){const r=this.getReader(),o=w.getWriter();const stop=()=>{if(!preventAbort)o.abort(signal.reason);if(!preventCancel)r.cancel(signal.reason)};signal?.addEventListener('abort',stop);try{for(;;){signal?.throwIfAborted();await o.ready;let k;try{k=await r.read()}catch(e){if(!preventAbort)await o.abort(e).catch(noop);throw e}if(k.done)break;try{await o.write(k.value)}catch(e){if(!preventCancel)await r.cancel(e).catch(noop);throw e}}if(!preventClose)await o.close()}finally{signal?.removeEventListener('abort',stop);r.releaseLock();o.releaseLock()}}
    pipeThrough(t,o){settled(this.pipeTo(t.writable,o));return t.readable}values(o){const r=this.getReader();return {next:()=>r.read().then(k=>{if(k.done)r.releaseLock();return k}),return:v=>{const p=o?.preventCancel?Promise.resolve():r.cancel(v);r.releaseLock();return p.then(()=>({value:v,done:true}))},[Symbol.asyncIterator](){return this}}}[Symbol.asyncIterator](o){return this.values(o)}
    static from(l){const i=l[Symbol.asyncIterator]?.()??l[Symbol.iterator]();return new ReadableStream({async pull(c){const {value,done}=await i.next();if(done)c.close();else c.enqueue(await value)},cancel(e){return i.return?.(e)}},{highWaterMark:0})}
}
class ReadableStreamDefaultReader{
    #r;#end;constructor(r){const s=rs(r);if(s.reader)throw new TypeError('The stream is locked');s.reader=this;this.#r=r;this.#end=s.end.promise}get closed(){return this.#end}read(){return this.#r?readFrom(rs(this.#r)):Promise.reject(new TypeError('The reader was released'))}cancel(e){return this.#r?cancelStream(rs(this.#r),e):Promise.reject(new TypeError('The reader was released'))}
    releaseLock(){if(!this.#r)return;const s=rs(this.#r);for(const q of s.reads)q.reject(new TypeError('The reader was released'));s.reads=[];s.reader=null;this.#r=null;this.#end=settled(Promise.reject(new TypeError('The reader was released')))}
}
class ReadableStreamBYOBReader extends ReadableStreamDefaultReader{#rest=null;async read(view){let b=this.#rest;this.#rest=null;if(!b){const k=await super.read();if(k.done)return {value:new view.constructor(view.buffer,view.byteOffset,0),done:true};b=bytesOf(k.value)}const o=new Uint8Array(view.buffer,view.byteOffset,view.byteLength),n=Math.min(o.length,b.length);o.set(b.subarray(0,n));if(n<b.length)this.#rest=b.subarray(n);return {value:new view.constructor(view.buffer,view.byteOffset,n/(view.BYTES_PER_ELEMENT??1)),done:false}}}
class WritableStreamDefaultController{#s;#a=new AbortController;constructor(k,s){if(k!==$key)illegal();this.#s=s}get signal(){return this.#a.signal}error(e){errorSink(this.#s,e)}_abort(e){this.#a.abort(e)}}
defineProperty(WritableStreamDefaultController.prototype,'_abort',{enumerable:false});
const errorSink=(s,e)=>{if(s.state==='closed'||s.state==='errored')return;s.state='errored';s.error=e;for(const q of s.queue)q.p.reject(e);s.queue=[];s.total=0;s.end.reject(e);settled(s.ready.promise);s.ready.reject(e)};
function drain(s){if(s.busy||!s.started||s.state!=='writable'&&s.state!=='closing')return;const q=s.queue[0];if(!q)return;s.busy=true;let p;try{p=Promise.resolve(q.close?s.sink.close?.():s.sink.write?.(q.v,s.control))}catch(e){p=Promise.reject(e)}p.then(()=>{s.busy=false;s.queue.shift();s.total-=q.n;q.p.resolve();if(q.close){s.state='closed';s.end.resolve()}else if(s.high-s.total>0)s.ready.resolve();drain(s)},e=>{s.busy=false;q.p.reject(e);s.queue.shift();errorSink(s,e)})}
const abortSink=(s,e)=>{if(s.state==='closed'||s.state==='errored')return Promise.resolve();s.control._abort(e);errorSink(s,e);try{return Promise.resolve(s.sink.abort?.(e)).then(noop)}catch(x){return Promise.reject(x)}};
let ws_;
class WritableStream{
    #s;static{ws_=w=>w.#s}constructor(sink={},strategy){const s=this.#s={state:'writable',queue:[],total:0,sink:sink??{},end:Promise.withResolvers(),ready:Promise.withResolvers(),writer:null,busy:false,...sizes(strategy)};settled(s.end.promise);if(s.high>0)s.ready.resolve();s.control=new WritableStreamDefaultController($key,s);const r=s.sink.start?.(s.control);Promise.resolve(r).then(()=>{s.started=true;drain(s)},e=>errorSink(s,e))}
    get locked(){return !!this.#s.writer}abort(e){return this.locked?Promise.reject(new TypeError('The stream is locked')):abortSink(this.#s,e)}close(){if(this.locked)return Promise.reject(new TypeError('The stream is locked'));const w=this.getWriter(),p=w.close();w.releaseLock();return p}getWriter(){return new WritableStreamDefaultWriter(this)}
}
class WritableStreamDefaultWriter{
    #w;constructor(w){const s=ws_(w);if(s.writer)throw new TypeError('The stream is locked');s.writer=this;this.#w=w}#s(){if(!this.#w)throw new TypeError('The writer was released');return ws_(this.#w)}get closed(){return this.#s().end.promise}get ready(){return this.#s().ready.promise}get desiredSize(){const s=this.#s();return s.state==='errored'?null:s.state==='closed'?0:s.high-s.total}
    #put(q){const s=this.#s();if(s.state==='errored')return Promise.reject(s.error);if(s.state!=='writable')return Promise.reject(new TypeError('The stream is closed'));q.p=Promise.withResolvers();s.queue.push(q);s.total+=q.n;if(q.close)s.state='closing';else if(s.high-s.total<=0)s.ready=Promise.withResolvers();drain(s);return q.p.promise}write(v){return this.#put({v,n:+this.#s().size(v)})}close(){return this.#put({close:true,n:0})}abort(e){return abortSink(this.#s(),e)}releaseLock(){if(this.#w){ws_(this.#w).writer=null;this.#w=null}}
}
class TransformStreamDefaultController{#c;#s;constructor(k,c){if(k!==$key)illegal();this.#c=c;this.#s=s=>s}get desiredSize(){return this.#c().desiredSize}enqueue(v){this.#c().enqueue(v)}error(e){this.#c().error(e)}terminate(){this.#c().close()}}
class TransformStream{
    constructor(t={},wq,rq){let c,open=null;const k=new TransformStreamDefaultController($key,()=>c);const readable=new ReadableStream({start(x){c=x},pull(){open?.resolve();open=null},cancel(e){return t.cancel?.(e)}},rq??{highWaterMark:0});
        const room=()=>c.desiredSize>0||rs(readable).reads.length?null:(open??=Promise.withResolvers()).promise;
        const writable=new WritableStream({start(){return t.start?.(k)},async write(v){await room();if(t.transform)await t.transform(v,k);else k.enqueue(v)},async close(){await t.flush?.(k);try{c.close()}catch{}},abort(e){c.error(e)}},wq);defineProperties(this,{_r:{value:readable},_w:{value:writable}})}
    get readable(){return this._r}get writable(){return this._w}
}
class CountQueuingStrategy{constructor(o){this.highWaterMark=o.highWaterMark}get size(){return ()=>1}}class ByteLengthQueuingStrategy{constructor(o){this.highWaterMark=o.highWaterMark}get size(){return v=>v.byteLength}}
// ---- text ----
class TextEncoder{get encoding(){return 'utf-8'}encode(t=''){return utf8(str(t))}encodeInto(t,o){t=str(t);const b=utf8(t);if(b.length<=o.length){o.set(b);return {read:t.length,written:b.length}}let n=o.length;while(n&&(b[n]&0xc0)===0x80)n--;o.set(b.subarray(0,n));return {read:text8(b.subarray(0,n)).length,written:n}}}
class TextDecoder{
    #e;#f;#b;#rest=null;#first=true;constructor(e='utf-8',o){const n=N.encodingName(str(e).trim());if(!n)throw new RangeError(`The encoding '${e}' is not known`);this.#e=n;this.#f=!!o?.fatal;this.#b=!!o?.ignoreBOM}get encoding(){return this.#e}get fatal(){return this.#f}get ignoreBOM(){return this.#b}
    decode(v,o){let b=v===undefined?new Uint8Array:bytesOf(v);if(!b)throw new TypeError('The argument is not bytes');if(this.#rest){b=join([this.#rest,b]);this.#rest=null}
        if(o?.stream){let k=0;if(this.#e==='utf-8'){for(let i=1;i<=3&&i<=b.length;i++){const x=b[b.length-i];if(x>=0xc0){if((x>=0xf0?4:x>=0xe0?3:2)>i)k=i;break}if(x<0x80)break}}else if(this.#e.startsWith('utf-16'))k=b.length&1;if(k){this.#rest=b.slice(b.length-k);b=b.subarray(0,b.length-k)}}
        let t=N.decode(b,this.#e,this.#f);if(t===null)throw new TypeError('The bytes are not valid text');if(this.#b&&this.#first&&this.#e==='utf-8'&&b[0]===0xef&&b[1]===0xbb&&b[2]===0xbf)t='\ufeff'+t;this.#first=!o?.stream;return t}
}
class TextEncoderStream extends TransformStream{constructor(){super({transform(v,c){const b=utf8(str(v));if(b.length)c.enqueue(b)}})}get encoding(){return 'utf-8'}}class TextDecoderStream extends TransformStream{#d;constructor(e,o){const d=new TextDecoder(e,o);super({transform(v,c){const t=d.decode(v,{stream:true});if(t)c.enqueue(t)},flush(c){const t=d.decode();if(t)c.enqueue(t)}});this.#d=d}get encoding(){return this.#d.encoding}get fatal(){return this.#d.fatal}get ignoreBOM(){return this.#d.ignoreBOM}}
const squeeze=back=>class extends TransformStream{constructor(f){if(!/^(gzip|deflate|deflate-raw)$/.test(f))throw new TypeError(`The format '${f}' is not known`);const l=[];super({transform(v){l.push(bytesOf(v).slice())},flush(c){const b=N.squeeze(join(l),str(f),back);if(!b)throw new TypeError('The data is damaged');if(b.byteLength)c.enqueue(new Uint8Array(b))}})}};
const CompressionStream=squeeze(false),DecompressionStream=squeeze(true);for(const [C,n] of [[CompressionStream,'CompressionStream'],[DecompressionStream,'DecompressionStream']])defineProperty(C,'name',{value:n});
// ---- headers, requests, answers ----
const token=/^[!#$%&'*+.^_`|~\w-]+$/;
class Headers{
    #m=new Map;constructor(h){if(h==null)return;if(typeof h!=='object')throw new TypeError('Headers are an object');if(typeof h[Symbol.iterator]==='function')for(const p of h){const q=[...p];if(q.length!==2)throw new TypeError('A pair has two parts');this.append(...q)}else for(const k of own(h))this.append(k,h[k])}
    #n(k){k=str(k);if(!token.test(k))throw new TypeError(`'${k}' is not a valid name of a header`);return k.toLowerCase()}append(k,v){k=this.#n(k);v=str(v).trim();if(/[\0\r\n]/.test(v))throw new TypeError('Not a valid value of a header');const o=this.#m.get(k);this.#m.set(k,o===undefined?v:o+(k==='cookie'?'; ':', ')+v)}set(k,v){k=this.#n(k);this.#m.delete(k);this.append(k,v)}get(k){return this.#m.get(this.#n(k))??null}has(k){return this.#m.has(this.#n(k))}delete(k){this.#m.delete(this.#n(k))}getSetCookie(){return []}
    *entries(){for(const k of [...this.#m.keys()].sort())yield [k,this.#m.get(k)]}*keys(){for(const [k] of this.entries())yield k}*values(){for(const [,v] of this.entries())yield v}[Symbol.iterator](){return this.entries()}forEach(f,t){for(const [k,v] of this.entries())f.call(t,v,k,this)}
}
const readHeaders=t=>{const h=new Headers;for(const l of t.split('\n')){const i=l.indexOf(':');if(i>0)try{h.append(l.slice(0,i),l.slice(i+1))}catch{}}return h};
// The body of a request or an answer: bytes, or a flow that is still coming: {list, done, error, wait}
const multipart=(f,b)=>{const p=[],q=t=>t.replace(/\n/g,'%0A').replace(/\r/g,'%0D').replace(/"/g,'%22');for(const [k,v] of f)if(typeof v==='string')p.push(utf8(`--${b}\r\nContent-Disposition: form-data; name="${q(k)}"\r\n\r\n${v.replace(/\r\n?|\n/g,'\r\n')}\r\n`));else p.push(utf8(`--${b}\r\nContent-Disposition: form-data; name="${q(k)}"; filename="${q(v.name)}"\r\nContent-Type: ${v.type||'application/octet-stream'}\r\n\r\n`),blobBytes(v),utf8('\r\n'));p.push(utf8(`--${b}--\r\n`));return join(p)};
function packed(v){ // -> [bytes or stream, type]
    if(v==null)return [null,null];if(typeof v==='string')return [utf8(v),'text/plain;charset=UTF-8'];if(v instanceof URLSearchParams)return [utf8(v.toString()),'application/x-www-form-urlencoded;charset=UTF-8'];if(v instanceof Blob)return [blobBytes(v),v.type||null];if(v instanceof FormData){const b='----MyOSFormBoundary'+crypto.randomUUID().replaceAll('-','').slice(0,16);return [multipart(v,b),'multipart/form-data; boundary='+b]}if(v instanceof ReadableStream)return [v,null];const b=bytesOf(v);if(b)return [b.slice(),null];if(v.nodeType===9)return [utf8(documentTypes.get(v)?writeXML(v,null):'<!DOCTYPE html>'+v.documentElement.outerHTML),documentTypes.get(v)?'application/xml;charset=UTF-8':'text/html;charset=UTF-8'];return [utf8(str(v)),'text/plain;charset=UTF-8'];
}
const flowStream=f=>new ReadableStream({async pull(c){while(!f.list.length&&!f.done)await new Promise(r=>f.wait=r);if(f.list.length)c.enqueue(f.list.shift());else if(f.error)c.error(f.error);else c.close()},cancel(){f.stop?.()}},{highWaterMark:0});
const bodies=new WeakMap; // object -> {data: bytes | stream | flow | null, used, type}
async function consume(o){
    const b=bodies.get(o);if(b.used||b.stream&&(b.stream.locked||rs(b.stream).touched))throw new TypeError('The body was read already');b.used=b.data!==null;
    if(b.stream){const r=b.stream.getReader(),l=[];for(;;){const {value,done}=await r.read();if(done)break;const x=bytesOf(value);if(!x)throw new TypeError('The stream gave something else than bytes');l.push(x)}return join(l)}
    const d=b.data;if(d===null)return new Uint8Array;if(d instanceof Uint8Array)return d;
    while(!d.done)await new Promise(r=>d.wait=r);if(d.error)throw d.error;return join(d.list);
}
const typeOf=o=>o.headers.get('content-type')??'';
const Body={
    get body(){const b=bodies.get(this);if(b.data===null)return null;return b.stream??=b.data instanceof Uint8Array?blobOf(b.data,'').stream():flowStream(b.data)},get bodyUsed(){const b=bodies.get(this);return b.used||!!b.stream&&!!rs(b.stream).touched},
    async text(){const b=await consume(this);return text8(b)},async json(){return JSON.parse(text8(await consume(this)))},async arrayBuffer(){return exact(await consume(this))},async bytes(){return (await consume(this)).slice()},async blob(){return blobOf(await consume(this),typeOf(this).toLowerCase())},
    async formData(){const t=typeOf(this),b=await consume(this),f=new FormData;if(/^application\/x-www-form-urlencoded/i.test(t)){for(const [k,v] of readQuery(text8(b)))f.append(k,v);return f}const m=/boundary=("?)([^";]+)\1/i.exec(t)?.[2];if(!m)throw new TypeError('The body is not a form');const s=N.latinText(b);for(const p of s.split('--'+m).slice(1,-1)){const i=p.indexOf('\r\n\r\n'),h=p.slice(0,i),d=new Uint8Array(N.latinBytes(p.slice(i+4,-2))),n=/name="([^"]*)"/i.exec(h)?.[1]??'',file=/filename="([^"]*)"/i.exec(h)?.[1];const name=text8(new Uint8Array(N.latinBytes(n)));if(file===undefined)f.append(name,text8(d));else f.append(name,new File([d],text8(new Uint8Array(N.latinBytes(file))),{type:/content-type:\s*([^\r\n]+)/i.exec(h)?.[1]??'text/plain'}))}return f}};
const copyBody=(o,from)=>{const b=bodies.get(from);if(b.used||b.stream?.locked)throw new TypeError('The body was read already');if(b.data===null||b.data instanceof Uint8Array){bodies.set(o,{data:b.data,used:false});return}const [x,y]=from.body.tee();b.stream=x;bodies.set(o,{data:b.data,stream:y,used:false})};
const noChange=(o,...k)=>{for(const n of k)defineProperty(o,n,{enumerable:true,configurable:true,...Object.getOwnPropertyDescriptor(o,n)})};
class Request{
    #o;constructor(u,i={}){i??={};const from=u instanceof Request?u:null,o=this.#o=from?{...from.#o}:{url:N.resolve(null,str(u)),method:'GET',mode:'cors',credentials:'same-origin',cache:'default',redirect:'follow',referrer:'about:client',referrerPolicy:'',integrity:'',keepalive:false,signal:null,priority:'auto'};if(!o.url)throw new TypeError(`'${u}' is not a valid URL`);if(!from&&/^\w+:\/\/[^\/?#]*@/.test(o.url))throw new TypeError('The URL has a name and a password in it');
        for(const k of ['mode','credentials','cache','redirect','referrer','referrerPolicy','integrity','keepalive','signal','priority'])if(i[k]!==undefined)o[k]=k==='signal'?i[k]:k==='keepalive'?!!i[k]:str(i[k]);if(i.method!==undefined){const m=str(i.method);if(!token.test(m)||/^(connect|trace|track)$/i.test(m))throw new TypeError(`'${m}' is not allowed as a method`);o.method=/^(get|head|post|put|delete|options)$/i.test(m)?m.toUpperCase():m}
        o.headers=new Headers(i.headers??from?.headers);o.signal??=makeSignal();if(i.body!=null&&(o.method==='GET'||o.method==='HEAD'))throw new TypeError('A GET or HEAD request has no body');if(from&&i.body===undefined&&bodies.get(from).data!==null){bodies.set(this,{...bodies.get(from)});bodies.get(from).used=true}else{const [d,t]=packed(i.body);bodies.set(this,d instanceof ReadableStream?{data:d,stream:d,used:false}:{data:d,used:false});if(t&&!o.headers.has('content-type'))o.headers.set('content-type',t)}}
    clone(){const r=new Request(this.url,{...this.#o});copyBody(r,this);return r}get destination(){return ''}get isHistoryNavigation(){return false}get duplex(){return 'half'}
    static _(r){return r.#o}
}
const requestOf=Request._;delete Request._;
for(const k of ['url','method','headers','mode','credentials','cache','redirect','referrer','referrerPolicy','integrity','keepalive','signal'])defineProperty(Request.prototype,k,{get(){return requestOf(this)[k]},enumerable:true,configurable:true});
def(Request.prototype,Body);
class Response{
    #o;constructor(b,i={}){i??={};const s=i.status===undefined?200:num(i.status);if(s<200||s>599)throw new RangeError('The status is not between 200 and 599');const [d,t]=packed(b);if(d!==null&&[204,205,304].includes(s))throw new TypeError('An answer with this status has no body');this.#o={status:s,statusText:str(i.statusText??''),headers:new Headers(i.headers),type:'default',url:'',redirected:false};bodies.set(this,d instanceof ReadableStream?{data:d,stream:d,used:false}:{data:d,used:false});if(t&&!this.#o.headers.has('content-type'))this.#o.headers.set('content-type',t)}
    get ok(){return this.#o.status>=200&&this.#o.status<300}clone(){const r=new Response;r.#o={...this.#o,headers:new Headers(this.#o.headers)};copyBody(r,this);return r}
    static error(){return answer({type:'error',status:0})}static redirect(u,s=302){const t=N.resolve(null,str(u));if(!t)throw new TypeError('Not a valid URL');if(![301,302,303,307,308].includes(s))throw new RangeError('Not a status of a redirect');return answer({status:s,headers:new Headers({location:t})})}static json(v,i){const t=JSON.stringify(v);if(t===undefined)throw new TypeError('The value has no JSON');const r=new Response(t,i);if(!new Headers(i?.headers).has('content-type'))r.headers.set('content-type','application/json');return r}
    static _(r,o){return o?r.#o=o:r.#o}
}
const answerOf=Response._;delete Response._;
const answer=(o,data=null)=>{const r=new Response;answerOf(r,{status:200,statusText:'',headers:new Headers,type:'default',url:'',redirected:false,...o});bodies.set(r,{data,used:false});return r};
for(const k of ['status','statusText','headers','type','url','redirected'])defineProperty(Response.prototype,k,{get(){return answerOf(this)[k]},enumerable:true,configurable:true});
def(Response.prototype,Body);
// ---- requests ----
const reasons={200:'OK',201:'Created',202:'Accepted',204:'No Content',206:'Partial Content',301:'Moved Permanently',302:'Found',303:'See Other',304:'Not Modified',307:'Temporary Redirect',308:'Permanent Redirect',400:'Bad Request',401:'Unauthorized',403:'Forbidden',404:'Not Found',405:'Method Not Allowed',409:'Conflict',410:'Gone',418:"I'm a teapot",422:'Unprocessable Content',429:'Too Many Requests',500:'Internal Server Error',501:'Not Implemented',502:'Bad Gateway',503:'Service Unavailable',504:'Gateway Timeout'};
const forbidden=/^(accept-charset|accept-encoding|access-control-request-(headers|method)|connection|content-length|cookie2?|date|dnt|expect|host|keep-alive|origin|referer|set-cookie|te|trailer|transfer-encoding|upgrade|via|user-agent|(proxy|sec)-.*)$/;
const plain=(k,v)=>/^(accept|accept-language|content-language)$/.test(k)&&v.length<=128||k==='content-type'&&/^(application\/x-www-form-urlencoded|multipart\/form-data|text\/plain)\s*(;|$)/i.test(v),sameOrigin=u=>/^(data|blob|about):/.test(u)||N.split(u)?.[ORIGIN]===info('origin')&&info('origin')!=='null'||info('url').startsWith('file:')&&u.startsWith('file:');
const headerLines=h=>{let t='';for(const [k,v] of h)if(!forbidden.test(k))t+=`${k}: ${v}\n`;return t};
// A request with the preflight that CORS wants. on: head(status, headers text, url, readable), data(bytes), done(error or null). Gives back a function that stops it.
function request(o,on){
    let id=0,stopped=false;const same=sameOrigin(o.url),cred=o.credentials==='include'?1:o.credentials==='omit'?-1:0;
    const go=()=>{if(stopped)return;id=N.fetch(o.url,o.method,headerLines(o.headers),o.body,cred,(o.cache==='reload'||o.cache==='no-cache'?1:0)|(o.cache==='no-store'?2:0)|(o.manual?4:0)|(o.referrerPolicy==='no-referrer'||o.referrer===''?8:0),o.timeout??0,(e,a,b,c,d)=>{if(e===0)on.head(a,b,c,d);else if(e===1)on.data(new Uint8Array(a));else on.done(a)});if(!id)later(()=>on.done('The policy of the page forbids this request'))};
    const extra=[...o.headers].filter(([k,v])=>!forbidden.test(k)&&!plain(k,v)).map(p=>p[0]);
    if(same||o.mode==='no-cors'||!extra.length&&/^(GET|HEAD|POST)$/.test(o.method)&&!o.upload){go();return ()=>{stopped=true;if(id)N.abort(id)}}
    const key=o.method+' '+o.url+' '+extra.join(),known=preflights.get(key);if(known>N.now()){go();return ()=>{stopped=true;if(id)N.abort(id)}}
    let ok=false,h;id=N.fetch(o.url,'OPTIONS',`Accept: */*\nAccess-Control-Request-Method: ${o.method}\n${extra.length?`Access-Control-Request-Headers: ${extra.join(',')}\n`:''}`,null,-1,6,0,(e,a,b,c,d)=>{
        if(e===0){h=readHeaders(b);const origin=h.get('access-control-allow-origin'),allow=(h.get('access-control-allow-methods')??'').split(/\s*,\s*/),names=(h.get('access-control-allow-headers')??'').toLowerCase().split(/\s*,\s*/),star=cred<1;ok=a>=200&&a<300&&(origin==='*'&&star||origin===info('origin'))&&(cred<1||h.get('access-control-allow-credentials')==='true')&&(/^(GET|HEAD|POST)$/.test(o.method)||allow.includes(o.method)||star&&allow.includes('*'))&&extra.every(k=>names.includes(k)||star&&names.includes('*')&&k!=='authorization')}
        else if(e===2){if(stopped)return;if(a||!ok){N.log('error',`CORS: the server of ${o.url} does not allow this request`);on.done('The server does not allow this request (CORS)')}else{preflights.set(key,N.now()+Math.min(num(h.get('access-control-max-age')??5,5),7200)*1000);go()}}
    });if(!id)later(()=>on.done('The policy of the page forbids this request'));
    return ()=>{stopped=true;if(id)N.abort(id)};
}
const preflights=new Map;
async function bodyBytes(o){return bodies.get(o).data===null?null:await consume(o)}
function fetch(u,i){return new Promise((ok,no)=>{
    const r=new Request(u,i),o=requestOf(r),signal=i?.signal??(u instanceof Request?u.signal:null),bad=t=>new TypeError('Failed to fetch: '+t);
    if(signal?.aborted)return no(signal.reason);
    if(o.mode==='same-origin'&&!sameOrigin(o.url))return no(bad('another origin'));
    const flow={list:[],done:false,error:null,wait:null};let stop=noop,there=false;const wake=()=>{const w=flow.wait;flow.wait=null;w?.()};
    const abort=()=>{stop();const e=signal.reason;flow.done=true;flow.error=e;flow.list=[];wake();no(e)};signal?.addEventListener('abort',abort,{once:true});const end=()=>signal?.removeEventListener('abort',abort);
    const local=blobUrls.get(o.url.split('#')[0]);if(local&&o.method==='GET'){end();return later(()=>ok(answer({type:'basic',url:o.url,headers:new Headers({'content-type':local.type,'content-length':str(local.size)}),statusText:'OK'},blobBytes(local))))}
    const went=body=>{if(signal?.aborted)return;stop=request({...o,body,manual:o.redirect!=='follow'},{
        head(status,headers,url,readable){
            if(!status)return;const redirected=url.split('#')[0]!==o.url.split('#')[0],cross=!sameOrigin(url);
            if(o.redirect!=='follow'&&status>=300&&status<400&&status!==304){stop();end();if(o.redirect==='error')return no(bad('a redirect'));there=true;return ok(answer({type:'opaqueredirect',status:0,url}))}
            if(cross&&o.mode==='no-cors'&&!readable){there=true;flow.hidden=true;return ok(answer({type:'opaque',status:0}))}
            if(!readable){stop();end();N.log('error',`CORS: the answer of ${url} may not be read by ${info('origin')}`);return no(bad('the answer may not be read (CORS)'))}
            let h=readHeaders(headers);if(cross){const shown=(h.get('access-control-expose-headers')??'').toLowerCase().split(/\s*,\s*/),all=shown.includes('*')&&o.credentials!=='include',k=new Headers;for(const [n,v] of h)if(all||shown.includes(n)||/^(cache-control|content-language|content-length|content-type|expires|last-modified|pragma)$/.test(n))k.append(n,v);h=k}
            there=true;flow.stop=()=>{stop();end()};const none=o.method==='HEAD'||status===204||status===205||status===304;ok(answer({status,statusText:reasons[status]??'',headers:h,url,redirected,type:cross?'cors':'basic'},none?null:flow));
        },
        data(b){if(!flow.hidden){flow.list.push(b);wake()}},done(e){end();flow.done=true;if(e){flow.error=bad(e);if(!there)no(flow.error)}else if(!there)no(bad('no answer'));wake()}})};
    const b=bodies.get(r);if(b.data===null||b.data instanceof Uint8Array)went(b.data);else bodyBytes(r).then(went,no);
})}
class XMLHttpRequestEventTarget extends EventTarget{constructor(){if(!open_)illegal();open_=false;super()}}
handlers(XMLHttpRequestEventTarget.prototype,'loadstart progress abort error load timeout loadend');
class XMLHttpRequestUpload extends XMLHttpRequestEventTarget{}
class XMLHttpRequest extends XMLHttpRequestEventTarget{
    #s=0;#o=null;#h=new Headers;#r=null;#list=[];#n=0;#type='';#mime=null;#stop=noop;#up;#timeout=0;#cred=false;#sent=false;#dec=null;#text='';#cache;#err=false;#timer=0;
    constructor(){open_=true;super();open_=true;this.#up=new XMLHttpRequestUpload}
    get readyState(){return this.#s}get upload(){return this.#up}get timeout(){return this.#timeout}set timeout(v){this.#timeout=num(v)>>>0}get withCredentials(){return this.#cred}set withCredentials(v){if(this.#sent)fail('InvalidStateError','The request is on the way');this.#cred=!!v}get responseType(){return this.#type}set responseType(v){v=str(v);if(this.#s>2)fail('InvalidStateError','The answer is there already');if(['','arraybuffer','blob','document','json','text'].includes(v))this.#type=v}
    get status(){return this.#r?.status??0}get statusText(){return this.#r?reasons[this.#r.status]??'':''}get responseURL(){return this.#r?.url.split('#')[0]??''}getResponseHeader(n){return this.#r?.headers.get(str(n))??null}getAllResponseHeaders(){let t='';if(this.#r)for(const [k,v] of this.#r.headers)t+=`${k}: ${v}\r\n`;return t}overrideMimeType(t){this.#mime=str(t)}
    get responseText(){if(this.#type!==''&&this.#type!=='text')fail('InvalidStateError','The answer is not text');return this.#s<3?'':this.#txt()}#txt(){const charset=/charset=\s*["']?([^"';\s]+)/i.exec(this.#mime??this.#r?.headers.get('content-type')??'')?.[1];this.#dec??=new TextDecoder(N.encodingName(charset??'')??'utf-8');while(this.#n<this.#list.length)this.#text+=this.#dec.decode(this.#list[this.#n++],{stream:true});return this.#text}
    get response(){if(this.#type===''||this.#type==='text')return this.responseText;if(this.#s!==4||this.#err)return null;if(this.#cache!==undefined)return this.#cache;const b=join(this.#list),t=this.#mime??this.#r?.headers.get('content-type')??'';let v=null;if(this.#type==='arraybuffer')v=b.slice().buffer;else if(this.#type==='blob')v=blobOf(b,t.toLowerCase());else if(this.#type==='json')try{v=JSON.parse(text8(b))}catch{}else v=this.#doc(t);return this.#cache=v}
    #doc(t){const x=/xml/i.test(t),h=/html/i.test(t)&&!x;if(!x&&!(h&&this.#type==='document'))return null;const d=new DOMParser().parseFromString(text8(join(this.#list)),h?'text/html':'text/xml');return d.querySelector('parsererror')?null:d}get responseXML(){if(this.#s!==4||this.#err)return null;return this.#doc(this.#mime??this.#r?.headers.get('content-type')??'text/xml')}
    open(m,u,a=true,user,pass){m=str(m);if(!token.test(m))fail('SyntaxError','Not a valid method');if(/^(connect|trace|track)$/i.test(m))fail('SecurityError','The method is not allowed');const url=N.resolve(null,str(u));if(!url)fail('SyntaxError','Not a valid URL');this.#stop();this.#stop=noop;this.#o={method:/^(get|head|post|put|delete|options)$/i.test(m)?m.toUpperCase():m,url,async:!!a};if(user!=null)this.#o.auth='Basic '+btoa(`${user}:${pass??''}`);this.#h=new Headers;this.#sent=false;this.#clear();this.#state(1)}
    #clear(){this.#r=null;this.#list=[];this.#n=0;this.#text='';this.#dec=null;this.#cache=undefined;this.#err=false}#state(s){this.#s=s;dispatch(this,new Event('readystatechange'),true)}setRequestHeader(k,v){if(this.#s!==1||this.#sent)fail('InvalidStateError','The request is not open');k=str(k);if(!token.test(k))fail('SyntaxError','Not a valid header');if(!forbidden.test(k.toLowerCase()))this.#h.append(k,v)}
    #fire(t,loaded=0,total=0,to=this){dispatch(to,new ProgressEvent(t,{loaded,total,lengthComputable:total>0}),true)}#fail(type){clearTimeout(this.#timer);const up=this.#sent&&!this.#r&&this.#o.body;this.#sent=false;this.#clear();this.#err=true;this.#state(4);if(up){this.#fire(type,0,0,this.#up);this.#fire('loadend',0,0,this.#up)}this.#fire(type);this.#fire('loadend')}
    send(v){
        if(this.#s!==1||this.#sent)fail('InvalidStateError','The request is not open');const o=this.#o;let [body,type]=o.method==='GET'||o.method==='HEAD'?[null,null]:packed(v);if(type&&!this.#h.has('content-type'))this.#h.set('content-type',type);if(!this.#h.has('accept'))this.#h.set('accept','*/*');if(o.auth&&!this.#h.has('authorization'))this.#h.set('authorization',o.auth);o.body=body;
        const q={...o,headers:this.#h,body,mode:'cors',credentials:this.#cred?'include':'same-origin',cache:'default'};
        if(!o.async){const a=N.fetchWait(o.url,o.method,headerLines(this.#h),body,this.#cred?1:0,this.#timeout);this.#sent=false;if(!a||!a[0]||!a[4]){this.#err=true;this.#s=4;fail('NetworkError',`The request of ${o.url} failed`)}this.#r={status:a[0],headers:readHeaders(a[1]),url:a[2]};if(a[3].byteLength)this.#list.push(new Uint8Array(a[3]));this.#state(4);this.#fire('load',a[3].byteLength,a[3].byteLength);this.#fire('loadend',a[3].byteLength,a[3].byteLength);return}
        this.#sent=true;this.#fire('loadstart');if(body)this.#fire('loadstart',0,body.length,this.#up);if(!this.#sent)return;let got=0,total=0,last=0;
        this.#stop=request({...q,upload:!!this.#up[$]?.size},{
            head:(status,headers,url,readable)=>{if(!status)return;if(!readable){this.#stop();N.log('error',`CORS: the answer of ${url} may not be read by ${info('origin')}`);return this.#fail('error')}if(body){const n=body.length;this.#fire('progress',n,n,this.#up);this.#fire('load',n,n,this.#up);this.#fire('loadend',n,n,this.#up)}this.#r={status,headers:readHeaders(headers),url};total=this.#r.headers.has('content-encoding')?0:num(this.#r.headers.get('content-length'));this.#state(2)},
            data:b=>{got+=b.length;this.#list.push(b);if(this.#s!==3||N.now()-last>50){last=N.now();this.#state(3);this.#fire('progress',got,total)}},
            done:e=>{if(e||!this.#r)return this.#fail('error');clearTimeout(this.#timer);this.#sent=false;this.#state(4);this.#fire('load',got,total||got);this.#fire('loadend',got,total||got)}});
        if(this.#timeout)this.#timer=setTimeout(()=>{this.#stop();this.#fail('timeout')},this.#timeout);
    }
    abort(){const was=this.#sent||this.#s===2||this.#s===3;this.#stop();this.#stop=noop;if(was&&this.#s!==4)this.#fail('abort');if(this.#s===4)this.#s=0}
}
constants(XMLHttpRequest,{UNSENT:0,OPENED:1,HEADERS_RECEIVED:2,LOADING:3,DONE:4});handlers(XMLHttpRequest.prototype,'readystatechange');
class EventSource extends EventTarget{
    #u;#s=0;#stop=noop;#id='';#wait=3000;#c;#t=0;constructor(u,o){super();this.#u=N.resolve(null,str(u));if(!this.#u)fail('SyntaxError','Not a valid URL');this.#c=!!o?.withCredentials;this.#go()}get url(){return this.#u}get readyState(){return this.#s}get withCredentials(){return this.#c}close(){this.#s=2;this.#stop();clearTimeout(this.#t)}
    #go(){let rest='',data=[],type='',ok=false;const dec=new TextDecoder,again=()=>{if(this.#s===2)return;this.#s=0;dispatch(this,new Event('error'),true);if(this.#s!==2)this.#t=setTimeout(()=>this.#go(),this.#wait)},h=new Headers({accept:'text/event-stream'});if(this.#id)h.set('last-event-id',this.#id);
        this.#stop=request({url:this.#u,method:'GET',headers:h,body:null,mode:'cors',credentials:this.#c?'include':'same-origin',cache:'no-store'},{head:(s,t,u,readable)=>{if(!s)return;if(s!==200||!readable||!/^text\/event-stream/i.test(readHeaders(t).get('content-type')??'')){this.#s=2;this.#stop();dispatch(this,new Event('error'),true);return}ok=true;this.#s=1;dispatch(this,new Event('open'),true)},
            data:b=>{if(!ok)return;rest+=dec.decode(b,{stream:true});const l=rest.split(/\r\n|\n|\r(?!$)/);rest=l.pop();for(const x of l){if(x===''){if(data.length)dispatch(this,new MessageEvent(type||'message',{data:data.join('\n'),origin:N.split(this.#u)[ORIGIN],lastEventId:this.#id}),true);data=[];type='';if(this.#s===2)return;continue}const i=x.indexOf(':'),k=i<0?x:x.slice(0,i),v=i<0?'':x.slice(x[i+1]===' '?i+2:i+1);if(k==='data')data.push(v);else if(k==='event')type=v;else if(k==='id')this.#id=v;else if(k==='retry'&&/^\d+$/.test(v))this.#wait=+v}},done:again})}
}
constants(EventSource,{CONNECTING:0,OPEN:1,CLOSED:2});handlers(EventSource.prototype,'open message error');
class WebSocket extends EventTarget{
    #u;#s=0;#id;#p='';#b='blob';#n=0;
    constructor(u,p=[]){super();const t=N.resolve(null,str(u))?.replace(/^http/,'ws');if(!t||!/^wss?:/.test(t)||t.includes('#'))fail('SyntaxError',`'${u}' is not an address of a WebSocket`);if(info('url').startsWith('https:')&&t.startsWith('ws:')&&!/^ws:\/\/(localhost|127\.)/.test(t))fail('SecurityError','A secure page can\'t use an open connection');p=typeof p==='string'?[p]:[...p];if(p.some(k=>!token.test(k))||new Set(p).size<p.length)fail('SyntaxError','Not a valid protocol');this.#u=t;
        this.#id=N.socket(t,p.join(', '),(e,d,c)=>{const o=N.split(t)[ORIGIN];if(e===0){this.#p=d;this.#s=1;dispatch(this,new Event('open'),true)}else if(e===1)dispatch(this,new MessageEvent('message',{data:d,origin:o}),true);else if(e===2)dispatch(this,new MessageEvent('message',{data:this.#b==='blob'?blobOf(new Uint8Array(d),''):d,origin:o}),true);else{this.#s=3;if(e===4)dispatch(this,new Event('error'),true);dispatch(this,new CloseEvent('close',{wasClean:e===3,code:c,reason:e===3?d:''}),true)}});if(!this.#id){this.#s=3;later(()=>{dispatch(this,new Event('error'),true);dispatch(this,new CloseEvent('close',{code:1006}),true)})}}
    get url(){return this.#u}get readyState(){return this.#s}get protocol(){return this.#p}get extensions(){return ''}get bufferedAmount(){return 0}get binaryType(){return this.#b}set binaryType(v){if(v==='blob'||v==='arraybuffer')this.#b=v}
    send(v){if(this.#s===0)fail('InvalidStateError','The connection is not open yet');if(this.#s!==1)return;N.socketSend(this.#id,v instanceof Blob?blobBytes(v):bytesOf(v)??str(v))}close(c,r=''){if(c!==undefined&&c!==1000&&!(c>=3000&&c<5000))fail('InvalidAccessError','Not a valid code');if(this.#s>1)return;this.#s=2;N.socketClose(this.#id,c??0,str(r))}
}
constants(WebSocket,{CONNECTING:0,OPEN:1,CLOSING:2,CLOSED:3});handlers(WebSocket.prototype,'open error close message');
// ---- cloning and messages ----
const tagOf=v=>Object.prototype.toString.call(v).slice(8,-1),errorKinds={Error,EvalError,RangeError,ReferenceError,SyntaxError,TypeError,URIError};
// A value as a list of its objects, [what the value is, objects]: numbers and texts stand for themselves, [i] is an
// object. far: for another thread or a file, then only text, lists and ArrayBuffers are in it (ports.c writes it as
// bytes); else an object that is shared stands in it as ['@', object]. keep: for a file, which can't have ports.
const plainTypes={DOMRect:'x y width height',DOMRectReadOnly:'x y width height',DOMPoint:'x y z w',DOMPointReadOnly:'x y z w'},movable=new Set(['MessagePort','ReadableStream','WritableStream','TransformStream','ImageBitmap','OffscreenCanvas']),farTypes={};
function pack(v,transfer=[],far=false,keep=false){
    const seen=new Map,all=[],gone=new Set,bad=x=>fail('DataCloneError',`${typeof x==='function'||typeof x==='symbol'?typeof x:tagOf(x)} can't be cloned`);
    for(const t of transfer){if(!(t instanceof ArrayBuffer)&&tagOf(t)!=='ArrayBuffer'&&!movable.has(tagOf(t))||t.detached||gone.has(t))fail('DataCloneError','This object can\'t be transferred');gone.add(t)}
    const go=x=>{
        if(typeof x==='function'||typeof x==='symbol')bad(x);if(typeof x!=='object'||x===null)return x;const had=seen.get(x);if(had)return had;const me=[all.length],o=[],t=tagOf(x);seen.set(x,me);all.push(o);
        switch(t){
        case 'Boolean':case 'Number':case 'String':case 'BigInt':o.push('box',x.valueOf());return me;case 'Date':o.push('date',+x);return me;case 'RegExp':o.push('re',x.source,x.flags);return me;
        case 'ArrayBuffer':o.push('buf',far?x:x.slice(0),x.resizable?x.maxByteLength:-1);return me;case 'DataView':o.push('view',t,go(x.buffer),x.byteOffset,x.byteLength);return me;
        case 'Map':o.push('map');for(const [k,y] of [...x])o.push(go(k),go(y));return me;case 'Set':o.push('set');for(const y of [...x])o.push(go(y));return me;
        case 'Error':o.push('err',errorKinds[x.name]?x.name:'Error',str(x.message),x.stack===undefined?null:str(x.stack),'cause' in x,go(x.cause));return me;case 'DOMException':o.push('dom',x.message,x.name);return me;
        case 'ImageData':o.push('pix',go(x.data),x.width,x.height);return me;case 'DOMMatrix':case 'DOMMatrixReadOnly':o.push('new',t,[...x.toFloat64Array()]);return me;
        case 'FileList':if(far){o.push('files',...[...x].map(go));return me}break;
        case 'Array':o.push('arr',x.length);{const k=Object.keys(x);if(k.length===x.length&&(!k.length||k[k.length-1]===str(x.length-1)))for(let i=0;i<x.length;i++)o.push(go(x[i]));else{o[0]='gaps';for(const n of k)o.push(n,go(x[n]))}}return me;
        }
        if(plainTypes[t]){o.push('new',t,...plainTypes[t].split(' ').map(k=>x[k]));return me}
        if(movable.has(t)){if(!gone.has(x)&&t!=='ImageBitmap'||keep)bad(x);if(far){if(!farTypes[t])bad(x);o.push('far',t,...farTypes[t][0](x,go,gone.has(x)))}else o.push('@',x);return me}
        if(['Blob','File','CryptoKey','WebAssembly.Module','SharedArrayBuffer'].includes(t)){if(far){if(!farTypes[t])bad(x);o.push('far',t,...farTypes[t][0](x,go))}else o.push('@',x);return me}
        if(ArrayBuffer.isView(x)){o.push('view',t,go(x.buffer),x.byteOffset,x.length);return me}
        if(x.nodeType||x===G||t==='Window'||t==='Promise'||t==='WeakMap'||t==='WeakSet'||t==='WeakRef'||x instanceof EventTarget||['Response','Request','Headers','FileList'].includes(t))bad(x);
        o.push('obj');for(const k of Object.keys(x))o.push(k,go(x[k]));return me;
    };
    return [go(v),all];
}
function unpack([root,all]){
    const made=[],get=v=>{
        if(!isArray(v))return v;const i=v[0];if(i in made)return made[i];const o=all[i],put=x=>made[i]=x;
        switch(o[0]){
        case '@':return put(o[1]);case 'box':return put(Object(o[1]));case 'date':return put(new Date(o[1]));case 're':return put(new RegExp(o[1],o[2]));
        case 'buf':if(o[2]>=0){const b=new ArrayBuffer(o[1].byteLength,{maxByteLength:o[2]});new Uint8Array(b).set(new Uint8Array(o[1]));return put(b)}return put(o[1]);case 'view':return put(new G[o[1]](get(o[2]),o[3],o[4]));
        case 'map':{const m=put(new Map);for(let k=1;k<o.length;k+=2)m.set(get(o[k]),get(o[k+1]));return m}case 'set':{const m=put(new Set);for(let k=1;k<o.length;k++)m.add(get(o[k]));return m}
        case 'err':{const e=put(new errorKinds[o[1]](o[2]));if(o[3]!==null)defineProperty(e,'stack',{value:o[3],writable:true,configurable:true});if(o[4])defineProperty(e,'cause',{value:get(o[5]),writable:true,configurable:true});return e}
        case 'dom':return put(new DOMException(o[1],o[2]));case 'pix':return put(new ImageData(get(o[1]),o[2],o[3]));case 'new':return put(new G[o[1]](...o.slice(2)));case 'files':return put(new FileList($key,o.slice(1).map(get)));
        case 'arr':{const l=put(new Array(o[1]));for(let k=2;k<o.length;k++)l[k-2]=get(o[k]);return l}case 'gaps':{const l=put(new Array(o[1]));for(let k=2;k<o.length;k+=2)l[o[k]]=get(o[k+1]);return l}
        case 'far':return put(farTypes[o[1]][1](get,...o.slice(2)));
        case 'obj':{const m=put({});for(let k=1;k<o.length;k+=2)if(o[k]==='__proto__')defineProperty(m,o[k],{value:get(o[k+1]),writable:true,enumerable:true,configurable:true});else m[o[k]]=get(o[k+1]);return m}
        }
        throw new TypeError('The message is broken');
    };
    return get(root);
}
const detachAll=l=>{for(const t of l)if(tagOf(t)==='ArrayBuffer')N.detach(t)},clone=(v,transfer=[])=>{const p=pack(v,transfer);detachAll(transfer);return unpack(p)};
farTypes.Blob=[b=>[exact(blobBytes(b)),b.type],(get,b,t)=>blobOf(new Uint8Array(b),t)];
farTypes.File=[b=>[exact(blobBytes(b)),b.type,b.name,b.lastModified],(get,b,type,n,lastModified)=>new File([b],n,{type,lastModified})];
farTypes.CryptoKey=[(k,go)=>[exact(keyData(k)),go({type:k.type,extractable:k.extractable,algorithm:k.algorithm,usages:k.usages})],(get,b,o)=>newKey(new Uint8Array(b),get(o))];
const transferOf=o=>isArray(o)?o:o?.transfer?[...o.transfer]:[];
// ---- ports ----
// Both ends of a channel in this thread know each other. An end that went to another thread has a number (ports.c).
let linkPorts,farPort,nearPort;const farPorts=new Map;
const portMessage=(t,m,more)=>{let e;try{const data=unpack(m);e=new MessageEvent('message',{data,ports:m[2]?m[2].map(i=>farTypes.MessagePort[1](null,i)):[],...more})}catch(x){e=new MessageEvent('messageerror',more)}dispatch(t,e,true)};
// What goes to the other thread: [kind, value, objects, ports]. 0 a message, 1 an error, 2 the end, 3 a page for a shared worker
let sent=null;const farSend=(id,v,l)=>{const was=sent;sent=new Map;try{const p=pack(v,l,true);N.portSend(id,[0,...p,l.filter(x=>tagOf(x)==='MessagePort').map(x=>sent.get(x)??farPort(x))])}finally{sent=was}detachAll(l)};
class MessagePort extends EventTarget{
    #o=null;#q=[];#on=false;#id=0;constructor(){if(!open_)illegal();open_=false;super()}
    static{
        linkPorts=(a,b)=>{a.#o=b;b.#o=a};nearPort=id=>{open_=true;const p=new MessagePort;p.#id=id;return p};
        farPort=p=>{ // this end leaves: its number
            let id=p.#id;if(id){N.portGive(id);farPorts.delete(id);p.#id=0;return id}if(p.#gone)fail('DataCloneError','The port is gone already');p.#gone=true;const [a,b]=N.portPair(),o=p.#o,q=p.#q;p.#o=null;p.#q=[];p.#on=false;
            if(o){o.#o=null;o.#id=a;if(o.#on){farPorts.set(a,m=>o.#far(m));N.portTake(a)}}for(const [v,ports] of q)farSend(a,v,ports);if(!o)N.portClose(a);return b;
        };
    }
    #gone=false;#far(m){if(m[0]===0)portMessage(this,m.slice(1))}
    postMessage(v,t){const l=transferOf(t);if(l.includes(this))fail('DataCloneError','A port can\'t send itself');if(this.#id){farSend(this.#id,v,l);return}const d=clone(v,l),o=this.#o;if(!o){if(o===null&&l.length)detachAll(l);return}o.#take([d,l.filter(p=>tagOf(p)==='MessagePort')])}
    #take(m){if(this.#id){farSend(this.#id,m[0],m[1]);return}this.#q.push(m);if(this.#on)later(()=>this.#next())}#next(){if(!this.#on||!this.#q.length)return;const m=this.#q.shift();dispatch(this,new MessageEvent('message',{data:m[0],ports:m[1]}),true)}
    start(){if(this.#on)return;this.#on=true;if(this.#id){farPorts.set(this.#id,m=>this.#far(m));N.portTake(this.#id)}for(const m of this.#q)later(()=>this.#next())}
    close(){this.#on=false;if(this.#id){N.portClose(this.#id);farPorts.delete(this.#id);this.#id=0}if(this.#o)this.#o.#o=null;this.#o=null}
    get onmessage(){return handlerOf(this,'message')?.f??null}set onmessage(f){setHandler(this,'message',f);this.start()}
}
farTypes.MessagePort=[p=>{const id=farPort(p);sent.set(p,id);return [id]},(get,id)=>{let p=arrivedPorts.get(id);if(!p)arrivedPorts.set(id,p=nearPort(id));return p}];
const arrivedPorts=new Map;
H.port=(id,m)=>{farPorts.get(id)?.(m);arrivedPorts.clear()};
handlers(MessagePort.prototype,'messageerror close');
class MessageChannel{constructor(){open_=true;const a=new MessagePort;open_=true;const b=new MessagePort;linkPorts(a,b);defineProperties(this,{port1:{value:a,enumerable:true},port2:{value:b,enumerable:true}})}}
class BroadcastChannel extends EventTarget{#n;#id;constructor(n){need(arguments,1,'BroadcastChannel');super();this.#n=str(n);this.#id=N.channel(this.#n);farPorts.set(this.#id,m=>portMessage(this,m.slice(1),{origin:info('origin')}))}get name(){return this.#n}postMessage(v){need(arguments,1,'postMessage');if(!this.#id)fail('InvalidStateError','The channel is closed');farSend(this.#id,v,[])}close(){N.portClose(this.#id);farPorts.delete(this.#id);this.#id=0}}
// ---- workers ----
class Worker extends EventTarget{
    #id=0;#port=0;
    constructor(u,o){need(arguments,1,'Worker');super();const url=N.resolve(null,str(u));if(url===null)fail('SyntaxError',`'${u}' is not a valid URL`);if(!/^(blob|data):/.test(url)&&!sameOrigin(url))fail('SecurityError','A worker is from the same origin');
        const [a,b]=N.portPair();this.#port=a;this.#id=N.worker(url,o?.type==='module',str(o?.name??''),b,false);if(!this.#id){N.portClose(a);N.portClose(b);later(()=>dispatch(this,new Event('error',{cancelable:true}),true));return}
        farPorts.set(a,m=>{if(m[0]===0)portMessage(this,m.slice(1));else if(m[0]===2)this.terminate();else if(m[0]===1){const [message,filename,lineno,colno]=m.slice(1),e=new ErrorEvent('error',{cancelable:true,message,filename,lineno,colno});if(dispatch(this,e,true)&&!scopeError?.(e))N.log('error',`${message} (${filename}:${lineno})`)}});N.portTake(a)}
    postMessage(v,t){if(this.#id)farSend(this.#port,v,transferOf(t));else pack(v,transferOf(t))}terminate(){if(!this.#id)return;const id=this.#id;this.#id=0;farPorts.delete(this.#port);N.portClose(this.#port);later(()=>N.workerEnd(id))}
}
let scopeError=null;handlers(Worker.prototype,'message messageerror error');
class SharedWorker extends EventTarget{
    #p;constructor(u,o){need(arguments,1,'SharedWorker');super();const url=N.resolve(null,str(u));if(url===null)fail('SyntaxError',`'${u}' is not a valid URL`);if(!/^(blob|data):/.test(url)&&!sameOrigin(url))fail('SecurityError','A worker is from the same origin');
        const [a,b]=N.portPair();this.#p=nearPort(a);if(!N.worker(url,o?.type==='module',str((typeof o==='string'?o:o?.name)??''),b,true))later(()=>dispatch(this,new Event('error',{cancelable:true}),true))}get port(){return this.#p}
}
handlers(SharedWorker.prototype,'error');
handlers(BroadcastChannel.prototype,'message messageerror');
// ---- storage ----
class Storage{constructor(){illegal()}}
const storeSession=new WeakMap,room=ok=>{if(!ok)fail('QuotaExceededError','There is no more room')};
def(Storage.prototype,{get length(){return N.storeLength(storeSession.get(this))},key(i){return N.storeKey(storeSession.get(this),i>>>0)},getItem(k){return N.storeGet(storeSession.get(this),str(k))},setItem(k,v){need(arguments,2,'setItem');room(N.storeSet(storeSession.get(this),str(k),str(v)))},removeItem(k){N.storeSet(storeSession.get(this),str(k),null)},clear(){N.storeClear(storeSession.get(this))}});
const makeStorage=s=>{const t=create(Storage.prototype);const p=new Proxy(t,{get(t,k){if(typeof k!=='string'||k in t)return Reflect.get(t,k,p);return N.storeGet(s,k)??undefined},set(t,k,v){if(typeof k==='string')room(N.storeSet(s,k,str(v)));return true},has(t,k){return k in t||typeof k==='string'&&N.storeGet(s,k)!==null},deleteProperty(t,k){N.storeSet(s,k,null);return true},ownKeys(){const l=[];for(let i=0,n=N.storeLength(s);i<n;i++)l.push(N.storeKey(s,i));return l},getOwnPropertyDescriptor(t,k){const v=typeof k==='string'?N.storeGet(s,k):null;return v===null?undefined:{value:v,writable:true,enumerable:true,configurable:true}},defineProperty(t,k,d){room(N.storeSet(s,k,str(d.value)));return true}});storeSession.set(t,s);storeSession.set(p,s);return p};
const storages=[null,null];for(const [i,n] of ['localStorage','sessionStorage'].entries())defineProperty(G,n,{get(){if(info('opaque'))fail('SecurityError','This page has no storage');return storages[i]??=makeStorage(i)},enumerable:true,configurable:true});
// ---- crypto ----
const hashOf=a=>{const n=str(typeof a==='string'?a:a?.name??'').toUpperCase();if(!/^SHA-(1|256|384|512)$/.test(n))fail('NotSupportedError',`The hash '${n}' is not known`);return n},algo=a=>{const o=typeof a==='string'?{name:a}:{...a};const n=str(o.name).toUpperCase();o.name={'AES-GCM':'AES-GCM','AES-CBC':'AES-CBC','AES-CTR':'AES-CTR','AES-KW':'AES-KW',HMAC:'HMAC',PBKDF2:'PBKDF2',HKDF:'HKDF','SHA-1':'SHA-1','SHA-256':'SHA-256','SHA-384':'SHA-384','SHA-512':'SHA-512','RSASSA-PKCS1-V1_5':'RSASSA-PKCS1-v1_5','RSA-PSS':'RSA-PSS','RSA-OAEP':'RSA-OAEP',ECDSA:'ECDSA',ECDH:'ECDH',ED25519:'Ed25519',X25519:'X25519'}[n];if(!o.name)fail('NotSupportedError',`The algorithm '${n}' is not known`);return o};
const b64url=b=>N.toBase64(b).replace(/\+/g,'-').replace(/\//g,'_').replace(/=+$/,''),fromB64url=t=>new Uint8Array(N.fromBase64(str(t).replace(/-/g,'+').replace(/_/g,'/')));
let newKey,keyData;
class CryptoKey{#d;#o;constructor(){if(!open_)illegal();open_=false}static{newKey=(d,o)=>{open_=true;const k=new CryptoKey;k.#d=d;k.#o=o;return k};keyData=k=>k.#d}get type(){return this.#o.type??'secret'}get extractable(){return this.#o.extractable}get algorithm(){return this.#o.algorithm}get usages(){return this.#o.usages}}
const usable=(k,a,u)=>{if(k.algorithm.name!==a.name)fail('InvalidAccessError','The key is for another algorithm');if(!k.usages.includes(u))fail('InvalidAccessError',`The key may not be used to ${u}`)},done_=b=>b??fail('OperationError','The operation failed'),bytesIn=v=>{const b=bytesOf(v);if(!b)throw new TypeError('The argument is not bytes');return b.slice()};
const crypt=(on,a,k,d)=>{const key=keyData(k);if(a.name==='AES-GCM')return done_(N.aes('gcm',on,key,bytesIn(a.iv),d,a.additionalData?bytesIn(a.additionalData):new Uint8Array,(a.tagLength??128)/8));if(a.name==='AES-CBC')return done_(N.aes('cbc',on,key,bytesIn(a.iv),d,null,0));if(a.name==='AES-CTR')return done_(N.aes('ctr',on,key,bytesIn(a.counter),d,null,a.length));if(a.name==='RSA-OAEP')return done_(N.rsa(on?'encrypt':'decrypt',key,k.algorithm.hash.name,d,a.label?bytesIn(a.label):new Uint8Array));fail('NotSupportedError','This algorithm can\'t do it')};
const derive=(a,k,n)=>{if(!n||n%8)fail('OperationError','Not a valid length');if(a.name==='PBKDF2')return done_(N.derive('pbkdf2',hashOf(a.hash),keyData(k),bytesIn(a.salt),a.iterations,n/8));if(a.name==='HKDF')return done_(N.derive('hkdf',hashOf(a.hash),keyData(k),bytesIn(a.salt),bytesIn(a.info),n/8));if(a.name==='ECDH')return done_(N.ec('derive',keyData(k),keyData(a.public),k.algorithm.namedCurve)).slice(0,n/8);fail('NotSupportedError','This algorithm can\'t do it')};
const keyFor=(a,b,x,u)=>{if(/^AES/.test(a.name)){if(![16,24,32].includes(b.length))fail('DataError','Not a valid length of a key');return newKey(b,{algorithm:{name:a.name,length:b.length*8},extractable:x,usages:u})}if(a.name==='HMAC')return newKey(b,{algorithm:{name:'HMAC',hash:{name:hashOf(a.hash)},length:b.length*8},extractable:x,usages:u});return newKey(b,{algorithm:{name:a.name},extractable:false,usages:u})};
const asymmetric=/^(RSA|EC)/;
class SubtleCrypto{
    constructor(k){if(k!==$key)illegal()}
    async digest(a,d){return done_(N.digest(hashOf(a),bytesIn(d)))}async encrypt(a,k,d){a=algo(a);usable(k,a,'encrypt');return crypt(true,a,k,bytesIn(d))}async decrypt(a,k,d){a=algo(a);usable(k,a,'decrypt');return crypt(false,a,k,bytesIn(d))}
    async sign(a,k,d){a=algo(a);usable(k,a,'sign');d=bytesIn(d);if(a.name==='HMAC')return done_(N.hmac(k.algorithm.hash.name,keyData(k),d));if(a.name==='ECDSA')return done_(N.ec('sign',keyData(k),d,k.algorithm.namedCurve,hashOf(a.hash)));return done_(N.rsa(a.name==='RSA-PSS'?'sign-pss':'sign',keyData(k),k.algorithm.hash.name,d,null,a.saltLength))}
    async verify(a,k,s,d){a=algo(a);usable(k,a,'verify');d=bytesIn(d);s=bytesIn(s);if(a.name==='HMAC'){const m=new Uint8Array(done_(N.hmac(k.algorithm.hash.name,keyData(k),d)));let r=m.length^s.length;for(let i=0;i<m.length;i++)r|=m[i]^s[i];return r===0}if(a.name==='ECDSA')return N.ec('verify',keyData(k),d,k.algorithm.namedCurve,hashOf(a.hash),s);return N.rsa(a.name==='RSA-PSS'?'verify-pss':'verify',keyData(k),k.algorithm.hash.name,d,s,a.saltLength)}
    async generateKey(a,x,u){a=algo(a);if(asymmetric.test(a.name)){const ec=/^EC/.test(a.name),p=done_(ec?N.ec('make',a.namedCurve):N.rsa('make',a.modulusLength)),al=ec?{name:a.name,namedCurve:a.namedCurve}:{name:a.name,modulusLength:a.modulusLength,publicExponent:new Uint8Array([1,0,1]),hash:{name:hashOf(a.hash)}},pub=/^(verify|encrypt|wrapKey)$/;return {publicKey:newKey(new Uint8Array(p[0]),{type:'public',algorithm:al,extractable:true,usages:u.filter(k=>pub.test(k))}),privateKey:newKey(new Uint8Array(p[1]),{type:'private',algorithm:al,extractable:!!x,usages:u.filter(k=>!pub.test(k))})}}const n=a.name==='HMAC'?a.length??(/384|512/.test(hashOf(a.hash))?1024:512):a.length;if(!n)throw new TypeError('The length is missing');const b=new Uint8Array(n/8);N.random(b);return keyFor(a,b,!!x,[...u])}
    async importKey(f,d,a,x,u){a=algo(a);u=[...u];if(asymmetric.test(a.name)){const ec=/^EC/.test(a.name),names=ec?['x','y','d']:['n','e','d','p','q'];if(f==='jwk'&&d?.kty!==(ec?'EC':'RSA'))fail('DataError','The key is of another kind');const r=(ec?N.ec:N.rsa)('read',f,f==='jwk'?names.map(k=>d[k]===undefined?null:fromB64url(d[k])):bytesIn(d),a.namedCurve??null)??fail('DataError','The key can\'t be read');const al=ec?{name:a.name,namedCurve:a.namedCurve}:{name:a.name,modulusLength:r[2],publicExponent:new Uint8Array([1,0,1]),hash:{name:hashOf(a.hash)}};return newKey(new Uint8Array(r[0]),{type:r[1]?'private':'public',algorithm:al,extractable:!!x,usages:u})}if(f==='raw')return keyFor(a,bytesIn(d),!!x,u);if(f==='jwk'){if(d?.kty!=='oct')fail('DataError','Not a secret key');return keyFor(a,fromB64url(d.k),!!x,u)}fail('NotSupportedError',`The format '${f}' is not known`)}
    async exportKey(f,k){if(!k.extractable)fail('InvalidAccessError','The key may not leave');if(k.type!=='secret'){const ec=/^EC/.test(k.algorithm.name),r=done_((ec?N.ec:N.rsa)('write',f,keyData(k)));if(f!=='jwk')return r;const o=ec?{kty:'EC',crv:k.algorithm.namedCurve}:{kty:'RSA'};(ec?['x','y','d']:['n','e','d','p','q','dp','dq','qi']).forEach((n,i)=>{if(r[i])o[n]=b64url(new Uint8Array(r[i]))});return {...o,ext:true,key_ops:k.usages}}const b=keyData(k);if(f==='raw')return b.slice().buffer;if(f==='jwk')return {kty:'oct',k:b64url(b),alg:k.algorithm.name==='HMAC'?'HS'+k.algorithm.hash.name.slice(4):`A${b.length*8}${k.algorithm.name.slice(4)}`,ext:true,key_ops:k.usages};fail('NotSupportedError',`The format '${f}' is not known`)}
    async deriveBits(a,k,n){a=algo(a);usable(k,a,'deriveBits');return derive(a,k,n)}async deriveKey(a,k,t,x,u){a=algo(a);usable(k,a,'deriveKey');t=algo(t);return keyFor(t,new Uint8Array(derive(a,k,t.length??(t.name==='HMAC'?512:256))),!!x,[...u])}
    async wrapKey(f,k,w,a){a=algo(a);const d=await this.exportKey(f,k);return crypt(true,a,w,f==='jwk'?utf8(JSON.stringify(d)):new Uint8Array(d))}async unwrapKey(f,d,w,a,t,x,u){a=algo(a);const b=crypt(false,a,w,bytesIn(d));return this.importKey(f,f==='jwk'?JSON.parse(text8(new Uint8Array(b))):b,t,x,u)}
}
class Crypto{#s=new SubtleCrypto($key);constructor(k){if(k!==$key)illegal()}get subtle(){return info('secure')?this.#s:undefined}getRandomValues(v){if(!ArrayBuffer.isView(v)||v instanceof DataView||/^Float/.test(tagOf(v)))fail('TypeMismatchError','The argument is not a list of whole numbers');if(v.byteLength>65536)fail('QuotaExceededError','More than 65536 bytes');N.random(v);return v}randomUUID(){const b=new Uint8Array(16);N.random(b);b[6]=b[6]&15|64;b[8]=b[8]&63|128;const h=[...b].map(x=>x.toString(16).padStart(2,'0')).join('');return `${h.slice(0,8)}-${h.slice(8,12)}-${h.slice(12,16)}-${h.slice(16,20)}-${h.slice(20)}`}}
const crypto=new Crypto($key);
function atob(t){const b=N.fromBase64(str(t));if(!b)fail('InvalidCharacterError','The text is not base64');return N.latinText(b)}
function btoa(t){const b=N.latinBytes(str(t));if(!b)fail('InvalidCharacterError','A character is above 255');return N.toBase64(b)}
const structuredClone=(v,o)=>clone(v,transferOf(o));
expose({URL,URLSearchParams,Blob,File,FileList,FileReader,FormData,ReadableStream,ReadableStreamDefaultController,ReadableByteStreamController,ReadableStreamDefaultReader,ReadableStreamBYOBReader,WritableStream,WritableStreamDefaultController,WritableStreamDefaultWriter,TransformStream,TransformStreamDefaultController,CountQueuingStrategy,ByteLengthQueuingStrategy,TextEncoder,TextDecoder,TextEncoderStream,TextDecoderStream,CompressionStream,DecompressionStream,Headers,Request,Response,XMLHttpRequestEventTarget,XMLHttpRequestUpload,XMLHttpRequest,EventSource,WebSocket,MessagePort,MessageChannel,BroadcastChannel,Worker,SharedWorker,Storage,CryptoKey,SubtleCrypto,Crypto});
defineProperty(G,'webkitURL',{value:URL,writable:true,configurable:true});
