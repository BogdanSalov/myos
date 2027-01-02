// IndexedDB and the Cache API over the sorted tables of db.c. Table 0 is the
// catalogue: ['db', name] -> version and stores, ['n', table] -> the next
// number of a key generator, ['c', name] -> the table of a cache. The rows of
// an index have the key in the index and behind it the key of the record.
const dbKey=v=>N.dbKey(v)??fail('DataError','The value is not a valid key'),above=k=>{const b=new Uint8Array(k.byteLength+1);b.set(new Uint8Array(k));b[k.byteLength]=255;return b.buffer},joined=(a,b)=>{const o=new Uint8Array(a.byteLength+b.byteLength);o.set(new Uint8Array(a));o.set(new Uint8Array(b),a.byteLength);return o.buffer},behind=k=>k.slice(N.dbKeyEnd(k)),readKey=N.dbReadKey,sameBytes=(a,b)=>{if(a.byteLength!==b.byteLength)return false;a=new Uint8Array(a);b=new Uint8Array(b);for(let i=0;i<a.length;i++)if(a[i]!==b[i])return false;return true};
const noDb=()=>{if(info('opaque')||info('origin')==='null')fail('SecurityError','This page has no databases')};
const waitLock=(locks,f)=>{const id=N.dbBegin(locks);if(id===undefined)fail('UnknownError','The databases can\'t be opened');farPorts.set(id,()=>{farPorts.delete(id);f(id)});return id};
class DOMStringList{#l;constructor(k,l){if(k!==$key)illegal();this.#l=l;l.forEach((v,i)=>defineProperty(this,i,{value:v,enumerable:true}))}get length(){return this.#l.length}item(i){return this.#l[i>>>0]??null}contains(v){return this.#l.includes(str(v))}}hide(DOMStringList.prototype,{[Symbol.iterator]:Array.prototype.values});
const sorted=l=>new DOMStringList($key,[...l].sort((a,b)=>a<b?-1:a>b?1:0));
class IDBKeyRange{
    #a;#b;#c;#d;constructor(k,a,b,c,d){if(k!==$key)illegal();this.#a=a;this.#b=b;this.#c=c;this.#d=d}get lower(){return this.#a}get upper(){return this.#b}get lowerOpen(){return this.#c}get upperOpen(){return this.#d}
    static only(v){dbKey(v);return new IDBKeyRange($key,v,v,false,false)}static lowerBound(v,o=false){dbKey(v);return new IDBKeyRange($key,v,undefined,!!o,true)}static upperBound(v,o=false){dbKey(v);return new IDBKeyRange($key,undefined,v,true,!!o)}
    static bound(a,b,c=false,d=false){const n=indexedDB.cmp(a,b);if(n>0||n===0&&(c||d))fail('DataError','The range is empty');return new IDBKeyRange($key,a,b,!!c,!!d)}
    includes(v){const k=dbKey(v),[a,b]=limits(this),less=(x,y)=>compareBytes(x,y)<0;return !(a&&less(k,a))&&!(b&&!less(k,b))}
}
const compareBytes=(a,b)=>{a=new Uint8Array(a);b=new Uint8Array(b);const n=Math.min(a.length,b.length);for(let i=0;i<n;i++)if(a[i]!==b[i])return a[i]-b[i];return a.length-b.length};
const limits=q=>{if(q==null)return [];if(q instanceof IDBKeyRange)return [q.lower===undefined?undefined:q.lowerOpen?above(dbKey(q.lower)):dbKey(q.lower),q.upper===undefined?undefined:q.upperOpen?dbKey(q.upper):above(dbKey(q.upper))];const k=dbKey(q);return [k,above(k)]},needed=q=>{if(q===undefined||q===null)fail('DataError','The key is missing');return limits(q)};
// ---- key paths ----
const goodPath=p=>isArray(p)?p.length>0&&p.every(k=>typeof k!=='object'&&goodPath(str(k))):str(p)===''||/^[\p{ID_Start}$_][\p{ID_Continue}$\u200c\u200d]*(\.[\p{ID_Start}$_][\p{ID_Continue}$\u200c\u200d]*)*$/u.test(str(p));
const atPath=(v,p)=>{if(isArray(p)){const l=[];for(const k of p){const x=atPath(v,k);if(x===undefined)return undefined;l.push(x)}return l}if(p==='')return v;for(const k of p.split('.')){if(v===null||v===undefined)return undefined;if(typeof v==='string'){if(k!=='length')return undefined;v=v.length;continue}if(typeof v!=='object'||!Object.hasOwn(v,k)&&!(isArray(v)&&k==='length')&&!(v instanceof Blob))return undefined;v=v[k]}return v};
const putPath=(v,p,k)=>{const l=p.split('.'),last=l.pop();for(const n of l)v=Object.hasOwn(v,n)?v[n]:v[n]={};v[last]=k},canPut=(v,p)=>{if(typeof v!=='object'||v===null)return false;for(const n of p.split('.').slice(0,-1)){if(!Object.hasOwn(v,n))return true;v=v[n];if(typeof v!=='object'||v===null)return false}return true};
const indexKeys=(x,v)=>{const k=atPath(v,x.keyPath);if(k===undefined)return [];if(x.multi&&isArray(k)){const l=[];for(const e of k){const b=N.dbKey(e);if(b&&!l.some(o=>sameBytes(o,b)))l.push(b)}return l}const b=N.dbKey(k);return b?[b]:[]};
// ---- requests and transactions ----
let setRequest,requestOf_,txOf,dbOf;
class IDBRequest extends EventTarget{
    _s={done:false,result:undefined,error:null,source:null,tx:null};constructor(){if(!open_)illegal();open_=false;super();const s=this._s;delete this._s;setRequest(this,s)}
    get result(){const s=requestOf_(this);if(!s.done)fail('InvalidStateError','The request is not finished');return s.result}get error(){const s=requestOf_(this);if(!s.done)fail('InvalidStateError','The request is not finished');return s.error}get source(){return requestOf_(this).source}get transaction(){return requestOf_(this).tx}get readyState(){return requestOf_(this).done?'done':'pending'}
    [up](){const s=requestOf_(this),t=s.tx;return t&&!s.open?[this,this,t,t,txOf(t).db,txOf(t).db]:null}
}
{const all=new WeakMap;setRequest=(r,s)=>all.set(r,s);requestOf_=r=>all.get(r)??illegal()}
handlers(IDBRequest.prototype,'success error');
class IDBOpenDBRequest extends IDBRequest{}handlers(IDBOpenDBRequest.prototype,'blocked upgradeneeded');
const newRequest=(C,o)=>{open_=true;const r=new C;Object.assign(requestOf_(r),o);return r};
class IDBVersionChangeEvent extends Event{#o;#n;constructor(t,i){super(t,i);this.#o=i?.oldVersion??0;this.#n=i?.newVersion??null}get oldVersion(){return this.#o}get newVersion(){return this.#n}}
const stop=Symbol('stop');
class IDBTransaction extends EventTarget{
    constructor(k,s){if(k!==$key)illegal();super();txs.set(this,s)}get db(){return txOf(this).db}get mode(){return txOf(this).mode}get durability(){return txOf(this).durability??'default'}get error(){return txOf(this).error}get objectStoreNames(){const s=txOf(this);return sorted(s.mode==='versionchange'?dbOf(s.db).meta.stores.keys():s.names)}
    objectStore(n){n=str(n);const s=txOf(this);if(s.state==='done')fail('InvalidStateError','The transaction is over');const m=dbOf(s.db).meta.stores.get(n);if(!m||s.mode!=='versionchange'&&!s.names.includes(n))fail('NotFoundError',`The transaction has no store '${n}'`);let o=s.stores.get(m);if(!o)s.stores.set(m,o=new IDBObjectStore($key,this,m));return o}
    commit(){const s=txOf(this);if(s.state!=='active')fail('InvalidStateError','The transaction is not active');s.state='inactive';s.committing=true}abort(){const s=txOf(this);if(s.state==='done'||s.committing)fail('InvalidStateError','The transaction is over');abortTx(this,null)}
    [up](){return [this,this,txOf(this).db,txOf(this).db]}
}
const txs=new WeakMap;txOf=t=>txs.get(t)??illegal();handlers(IDBTransaction.prototype,'abort complete error');
const makeTx=(db,names,mode,o)=>{const t=new IDBTransaction($key,{db,names,mode,state:'active',queue:[],stores:new Map,error:null,id:0,running:false,...o});dbOf(db).txs.add(t);return t};
const live=t=>{const s=txOf(t);if(s.state!=='active')fail('TransactionInactiveError','The transaction is not active');return s},writes=t=>{const s=live(t);if(s.mode==='readonly')fail('ReadOnlyError','The transaction only reads');return s};
function ask(t,source,f,again){const s=live(t),r=again??newRequest(IDBRequest,{source,tx:t});if(again)requestOf_(r).done=false;s.queue.push([r,f]);return r}
// One request for each task: its event may ask for more, and without more the transaction is done.
function stepTx(t){
    const s=txOf(t);if(s.state==='done')return;const q=s.queue.shift();s.running=true;
    if(!q){endTx(t);return}
    const [r,f]=q,o=requestOf_(r);let e;
    try{o.result=f(s.id);o.error=null;e=new Event('success')}catch(x){o.result=undefined;o.error=x instanceof DOMException?x:new DOMException(str(x?.message??x),'UnknownError');e=new Event('error',{bubbles:true,cancelable:true})}
    o.done=true;if(!s.committing)s.state='active';const ok=dispatch(r,e,true);if(s.state==='done')return;if(o.error&&ok){abortTx(t,o.error);return}later(stepTx,t);
}
function closeTx(t){const s=txOf(t),d=dbOf(s.db);s.state='done';d.txs.delete(t);if(d.closed&&!d.txs.size)unlinkDb(s.db)}
function endTx(t){const s=txOf(t);if(s.mode==='versionchange')saveMeta(s.id,s.db);if(!N.dbEnd(s.id,true)){s.id=0;abortTx(t,new DOMException('There is no room for the data','QuotaExceededError'));return}closeTx(t);dispatch(t,new Event('complete'),true);s.over?.(true)}
function abortTx(t,e){
    const s=txOf(t);s.error=e;if(s.id)N.dbEnd(s.id,false);if(s.undo)s.undo();closeTx(t);const l=s.queue;s.queue=[];farPorts.delete(s.id);
    later(()=>{for(const [r] of l){const o=requestOf_(r);o.done=true;o.result=undefined;o.error=new DOMException('The transaction was aborted','AbortError');dispatch(r,new Event('error',{bubbles:true,cancelable:true}),true)}dispatch(t,new Event('abort',{bubbles:true}),true);s.over?.(false)});
}
// ---- stores and indexes ----
const noRoom=n=>{if(n)fail('QuotaExceededError','There is no room for the data')},rowAt=(t,k)=>N.dbScan(t,k,above(k),false,0,1,true)[1],genKey=m=>dbKey(['n',m.id]);
function putRow(tx,m,k,p,x,only){ // k: bytes of the key, p: the packed value, x: [index, its keys]
    const old=rowAt(m.id,k);if(old&&only)fail('ConstraintError','A record with this key is there already');
    const mine=old&&m.indexes.size?recordIndexes(m,unpack(old)):[];
    for(const [i,l] of x)if(i.unique)for(const b of l){const had=N.dbScan(i.id,b,above(b),false,0,2,false);for(let j=0;j<had.length;j+=2)if(!sameBytes(behind(had[j]),k))fail('ConstraintError',`The index '${i.name}' has this key already`)}
    for(const [i,l] of mine)for(const b of l){const c=joined(b,k);N.dbDrop(tx,i.id,c,above(c))}noRoom(N.dbPut(tx,m.id,k,p));for(const [i,l] of x)for(const b of l)noRoom(N.dbPut(tx,i.id,joined(b,k)));
}
const recordIndexes=(m,v)=>[...m.indexes.values()].map(i=>[i,indexKeys(i,v)]);
function dropRows(tx,m,a,b){if(m.indexes.size){const l=N.dbScan(m.id,a,b,false,0,0xffffffff,true);for(let j=0;j<l.length;j+=2)for(const [i,ks] of recordIndexes(m,unpack(l[j+1])))for(const k of ks){const c=joined(k,l[j]);N.dbDrop(tx,i.id,c,above(c))}}N.dbDrop(tx,m.id,a,b)}
const readMany=f=>(q,n)=>{const o=typeof q==='object'&&q&&!(q instanceof IDBKeyRange)&&!isArray(q)&&!(q instanceof Date)&&!ArrayBuffer.isView(q)&&!(q instanceof ArrayBuffer)?q:null;if(o){q=o.query;n=o.count}const back=/^prev/.test(o?.direction??'');return [limits(q),back,n===undefined||n>>>0===0?0xffffffff:n>>>0,f]};
const pairs=(l,f)=>{const o=[];for(let i=0;i<l.length;i+=2)o.push(f(l[i],l[i+1]));return o};
class IDBRecord{constructor(k,a,b,c){if(k!==$key)illegal();defineProperties(this,{key:{value:a,enumerable:true},primaryKey:{value:b,enumerable:true},value:{value:c,enumerable:true}})}}
const sources=new WeakMap,src=s=>{const o=sources.get(s)??illegal();if(o.meta.gone)fail('InvalidStateError','The store or index was deleted');return o};
const readable=(name,C)=>def(C.prototype,{
    get(q){const o=src(this);live(o.tx);const [a,b]=needed(q);return ask(o.tx,this,()=>{const l=N.dbScan(o.meta.id,a,b,false,0,1,!o.store);if(!l.length)return undefined;return unpack(o.store?rowAt(o.store.id,behind(l[0])):l[1])})},
    getKey(q){const o=src(this);live(o.tx);const [a,b]=needed(q);return ask(o.tx,this,()=>{const l=N.dbScan(o.meta.id,a,b,false,0,1,false);return l.length?readKey(o.store?behind(l[0]):l[0]):undefined})},
    getAll(q,n){const o=src(this);live(o.tx);const [[a,b],back,most]=readMany()(q,n);return ask(o.tx,this,()=>pairs(N.dbScan(o.meta.id,a,b,back,0,most,!o.store),(k,v)=>unpack(o.store?rowAt(o.store.id,behind(k)):v)))},
    getAllKeys(q,n){const o=src(this);live(o.tx);const [[a,b],back,most]=readMany()(q,n);return ask(o.tx,this,()=>pairs(N.dbScan(o.meta.id,a,b,back,0,most,false),k=>readKey(o.store?behind(k):k)))},
    getAllRecords(q){const o=src(this);live(o.tx);const [[a,b],back,most]=readMany()(q??{});return ask(o.tx,this,()=>pairs(N.dbScan(o.meta.id,a,b,back,0,most,!o.store),(k,v)=>new IDBRecord($key,readKey(k),readKey(o.store?behind(k):k),unpack(o.store?rowAt(o.store.id,behind(k)):v))))},
    count(q){const o=src(this);live(o.tx);const [a,b]=limits(q);return ask(o.tx,this,()=>N.dbCount(o.meta.id,a,b))},
    openCursor(q,d){return openCursor(this,q,d,true)},openKeyCursor(q,d){return openCursor(this,q,d,false)}});
class IDBObjectStore{
    constructor(k,tx,meta){if(k!==$key)illegal();sources.set(this,{tx,meta,indexes:new Map})}get name(){return src(this).meta.name}set name(n){const o=src(this),l=dbOf(txOf(o.tx).db).meta.stores;n=str(n);if(live(o.tx).mode!=='versionchange')fail('InvalidStateError','Names change only in an upgrade');if(n===o.meta.name)return;if(l.has(n))fail('ConstraintError',`There is a store '${n}'`);l.delete(o.meta.name);o.meta.name=n;l.set(n,o.meta)}
    get keyPath(){return src(this).meta.keyPath}get indexNames(){return sorted(src(this).meta.indexes.keys())}get transaction(){return src(this).tx}get autoIncrement(){return src(this).meta.auto}
    put(v,k){return this.#put(v,k,false)}add(v,k){return this.#put(v,k,true)}
    #put(v,k,only){
        const o=src(this),m=o.meta,given=k!==undefined;writes(o.tx);if(m.keyPath!==null&&given)fail('DataError','The store takes the key from the value');if(m.keyPath===null&&!m.auto&&!given)fail('DataError','The key is missing');
        const p=pack(v,[],true,true),c=unpack(p);let key=given?dbKey(k):null;if(m.keyPath!==null){const x=atPath(c,m.keyPath);if(x!==undefined)key=dbKey(x);else if(!m.auto)fail('DataError','The value has no key at the key path');else if(!canPut(c,m.keyPath))fail('DataError','The key can\'t be put into the value')}
        const x=key&&recordIndexes(m,c);
        return ask(o.tx,this,tx=>{
            let b=key,t=p,l=x;if(m.auto){const g=genKey(m),next=rowAt(0,g)??1;if(!b){if(next>2**53)fail('ConstraintError','The key generator is at its end');b=dbKey(next);noRoom(N.dbPut(tx,0,g,next+1));if(m.keyPath!==null){putPath(c,m.keyPath,next);t=pack(c,[],true,true)}l=recordIndexes(m,c)}else{const n=readKey(b);if(typeof n==='number'&&n>=next)noRoom(N.dbPut(tx,0,g,Math.min(Math.floor(n),2**53)+1))}}
            putRow(tx,m,b,t,l,only);return readKey(b);
        });
    }
    delete(q){const o=src(this);writes(o.tx);const [a,b]=needed(q);return ask(o.tx,this,tx=>{dropRows(tx,o.meta,a,b)})}clear(){const o=src(this);writes(o.tx);return ask(o.tx,this,tx=>{N.dbDrop(tx,o.meta.id);for(const i of o.meta.indexes.values())N.dbDrop(tx,i.id)})}
    index(n){n=str(n);const o=src(this);if(txOf(o.tx).state==='done')fail('InvalidStateError','The transaction is over');const m=o.meta.indexes.get(n);if(!m)fail('NotFoundError',`There is no index '${n}'`);let i=o.indexes.get(m);if(!i)o.indexes.set(m,i=new IDBIndex($key,this,m));return i}
    createIndex(n,path,opt){
        n=str(n);const o=src(this);if(txOf(o.tx).mode!=='versionchange')fail('InvalidStateError','Indexes are made in an upgrade');const s=live(o.tx);if(o.meta.indexes.has(n))fail('ConstraintError',`There is an index '${n}'`);path=isArray(path)?path.map(str):str(path);if(!goodPath(path))fail('SyntaxError','Not a valid key path');if(isArray(path)&&opt?.multiEntry)fail('InvalidAccessError','A list of paths can\'t have multiEntry');
        const m={name:n,id:N.dbTable(),keyPath:path,unique:!!opt?.unique,multi:!!opt?.multiEntry};o.meta.indexes.set(n,m);s.queue.push([newRequest(IDBRequest,{tx:o.tx}),tx=>{const l=N.dbScan(o.meta.id,undefined,undefined,false,0,0xffffffff,true);for(let j=0;j<l.length;j+=2)for(const b of indexKeys(m,unpack(l[j+1]))){if(m.unique&&N.dbCount(m.id,b,above(b)))fail('ConstraintError',`Two records have the same key in the index '${n}'`);noRoom(N.dbPut(tx,m.id,joined(b,l[j])))}}]);return this.index(n);
    }
    deleteIndex(n){n=str(n);const o=src(this);if(txOf(o.tx).mode!=='versionchange')fail('InvalidStateError','Indexes are deleted in an upgrade');const s=live(o.tx),m=o.meta.indexes.get(n);if(!m)fail('NotFoundError',`There is no index '${n}'`);o.meta.indexes.delete(n);m.gone=true;s.queue.push([newRequest(IDBRequest,{tx:o.tx}),tx=>{N.dbDrop(tx,m.id)}])}
}
class IDBIndex{constructor(k,store,meta){if(k!==$key)illegal();const o=src(store);sources.set(this,{tx:o.tx,meta,store:o.meta,owner:store})}get name(){return src(this).meta.name}set name(n){const o=src(this);n=str(n);if(live(o.tx).mode!=='versionchange')fail('InvalidStateError','Names change only in an upgrade');if(n===o.meta.name)return;if(o.store.indexes.has(n))fail('ConstraintError',`There is an index '${n}'`);o.store.indexes.delete(o.meta.name);o.meta.name=n;o.store.indexes.set(n,o.meta)}get objectStore(){return src(this).owner}get keyPath(){return src(this).meta.keyPath}get multiEntry(){return src(this).meta.multi}get unique(){return src(this).meta.unique}}
readable('store',IDBObjectStore);readable('index',IDBIndex);
// ---- cursors ----
const cursors=new WeakMap,cur=c=>cursors.get(c)??illegal();
function openCursor(source,q,d='next',full){const o=src(source);live(o.tx);d=str(d);if(!['next','nextunique','prev','prevunique'].includes(d))throw new TypeError(`'${d}' is not a direction`);const [a,b]=limits(q),s={o,source,d,full,a,b,at:null,key:undefined,primary:undefined,value:undefined,got:false,cursor:null,request:null};s.request=ask(o.tx,source,()=>moveCursor(s,1));return s.request}
function moveCursor(s,n,a=s.a,b=s.b){
    const back=s.d.startsWith('prev'),once=s.o.store&&s.d.endsWith('unique');let l;
    for(let i=once?n:1;i>0;i--){l=N.dbScan(s.o.meta.id,a,b,back,once?0:n-1,1,s.full&&!s.o.store);if(!l.length)break;if(once){const k=l[0].slice(0,N.dbKeyEnd(l[0]));if(back){l=N.dbScan(s.o.meta.id,k,above(k),false,0,1,false);b=k}else a=above(k)}}
    if(!l.length){s.got=false;s.value=s.key=s.primary=undefined;return null}
    s.at=l[0];s.key=readKey(s.at);s.pk=s.o.store?behind(s.at):s.at;s.primary=readKey(s.pk);if(s.full)s.value=unpack(s.o.store?rowAt(s.o.store.id,s.pk):l[1]);s.got=true;
    if(!s.cursor){const C=s.full?IDBCursorWithValue:IDBCursor;open_=true;s.cursor=new C;cursors.set(s.cursor,s)}return s.cursor;
}
const after=s=>s.d.startsWith('prev')?[s.a,s.o.store&&s.d.endsWith('unique')?s.at.slice(0,N.dbKeyEnd(s.at)):s.at]:[s.o.store&&s.d.endsWith('unique')?above(s.at.slice(0,N.dbKeyEnd(s.at))):above(s.at),s.b],goOn=(s,n,a,b)=>{s.got=false;ask(s.o.tx,s.source,()=>moveCursor(s,n,a,b),s.request)},ready_=s=>{live(s.o.tx);if(s.o.meta.gone||!s.got)fail('InvalidStateError','The cursor is on its way or at the end');return s};
class IDBCursor{
    constructor(){if(!open_)illegal();open_=false}get source(){return cur(this).source}get direction(){return cur(this).d}get key(){return cur(this).key}get primaryKey(){return cur(this).primary}get request(){return cur(this).request}
    advance(n){n=Math.trunc(num(n));if(!(n>0))throw new TypeError('The number is above zero');const s=ready_(cur(this));goOn(s,n,...after(s))}
    continue(k){const s=ready_(cur(this));let [a,b]=after(s);if(k!==undefined){const x=dbKey(k),back=s.d.startsWith('prev'),n=compareBytes(x,s.at.slice(0,N.dbKeyEnd(s.at)));if(back?n>=0:n<=0)fail('DataError','The key is not further on');if(back)b=above(x);else a=x}goOn(s,1,a,b)}
    continuePrimaryKey(k,p){const s=ready_(cur(this));if(!s.o.store||s.d.endsWith('unique'))fail('InvalidAccessError','The cursor is not on all rows of an index');const x=joined(dbKey(k),dbKey(p)),[a,b]=after(s),back=s.d==='prev',n=compareBytes(x,s.at);if(back?n>=0:n<=0)fail('DataError','The key is not further on');if(back)goOn(s,1,a,above(x));else goOn(s,1,x,b)}
    update(v){const s=cur(this);writes(s.o.tx);ready_(s);if(!s.full)fail('InvalidStateError','The cursor has no value');const m=s.o.store??s.o.meta,p=pack(v,[],true,true),c=unpack(p);if(m.keyPath!==null){const x=atPath(c,m.keyPath);if(x===undefined||!sameBytes(dbKey(x),s.pk))fail('DataError','The value has another key')}const k=s.pk,x=recordIndexes(m,c);return ask(s.o.tx,this,tx=>{putRow(tx,m,k,p,x,false);return readKey(k)})}
    delete(){const s=cur(this);writes(s.o.tx);ready_(s);if(!s.full)fail('InvalidStateError','The cursor has no value');const k=s.pk;return ask(s.o.tx,this,tx=>{dropRows(tx,s.o.store??s.o.meta,k,above(k))})}
}
class IDBCursorWithValue extends IDBCursor{get value(){return cur(this).value}}
// ---- databases ----
const metaKey=n=>dbKey(['db',n]),readMeta=n=>{const v=rowAt(0,metaKey(n));if(!v)return null;const m=unpack(v);return {version:m.version,stores:new Map(m.stores.map(s=>[s.name,{...s,indexes:new Map(s.indexes.map(i=>[i.name,i]))}]))}},saveMeta=(tx,db)=>{const {name,meta}=dbOf(db);N.dbPut(tx,0,metaKey(name),pack({version:meta.version,stores:[...meta.stores.values()].map(s=>({...s,indexes:[...s.indexes.values()]}))},[],true,true))};
const dbs=new WeakMap;dbOf=d=>dbs.get(d)??illegal();
class IDBDatabase extends EventTarget{
    constructor(k,s){if(k!==$key)illegal();super();dbs.set(this,s);farPorts.set(s.link,t=>{if(!s.closed){const [o,n]=JSON.parse(t);dispatch(this,new IDBVersionChangeEvent('versionchange',{oldVersion:o,newVersion:n}),true)}})}
    get name(){return dbOf(this).name}get version(){return dbOf(this).meta.version}get objectStoreNames(){return sorted(dbOf(this).meta.stores.keys())}
    transaction(l,mode='readonly',o){
        const d=dbOf(this);if(d.upgrade)fail('InvalidStateError','An upgrade is running');if(d.closed)fail('InvalidStateError','The database is closed');l=[...new Set(typeof l==='object'&&l&&typeof l[Symbol.iterator]==='function'?[...l].map(str):[str(l)])];for(const n of l)if(!d.meta.stores.has(n))fail('NotFoundError',`There is no store '${n}'`);if(!l.length)fail('InvalidAccessError','The list of stores is empty');mode=str(mode);if(mode!=='readonly'&&mode!=='readwrite')throw new TypeError(`'${mode}' is not a mode`);
        const t=makeTx(this,l,mode,{durability:o?.durability}),s=txOf(t);s.id=waitLock([d.hash,false,...l.flatMap(n=>[d.meta.stores.get(n).id,mode==='readwrite'])],()=>later(stepTx,t));later(()=>{if(s.state==='active'&&!s.running)s.state='inactive'});return t;
    }
    createObjectStore(n,o){n=str(n);const d=dbOf(this),t=d.upgrade;if(!t)fail('InvalidStateError','Stores are made in an upgrade');live(t);const path=o?.keyPath==null?null:isArray(o.keyPath)?o.keyPath.map(str):str(o.keyPath);if(path!==null&&!goodPath(path))fail('SyntaxError','Not a valid key path');if(d.meta.stores.has(n))fail('ConstraintError',`There is a store '${n}'`);if(o?.autoIncrement&&(path===''||isArray(path)))fail('InvalidAccessError','The generated key needs a place in the value');d.meta.stores.set(n,{name:n,id:N.dbTable(),keyPath:path,auto:!!o?.autoIncrement,indexes:new Map});return t.objectStore(n)}
    deleteObjectStore(n){n=str(n);const d=dbOf(this),t=d.upgrade;if(!t)fail('InvalidStateError','Stores are deleted in an upgrade');const s=live(t),m=d.meta.stores.get(n);if(!m)fail('NotFoundError',`There is no store '${n}'`);d.meta.stores.delete(n);m.gone=true;s.queue.push([newRequest(IDBRequest,{tx:t}),tx=>dropStore(tx,m)])}
    close(){const d=dbOf(this);if(d.closed)return;d.closed=true;if(!d.txs.size)unlinkDb(this)}
}
const dropStore=(tx,m)=>{N.dbDrop(tx,m.id);for(const i of m.indexes.values())N.dbDrop(tx,i.id);const g=genKey(m);N.dbDrop(tx,0,g,above(g))},unlinkDb=db=>{const d=dbOf(db);N.dbUnlink(d.link);farPorts.delete(d.link)};
handlers(IDBDatabase.prototype,'abort close error versionchange');
const finish=(r,type,o,e)=>{const s=requestOf_(r);s.done=true;Object.assign(s,o);dispatch(r,e??new Event(type,type==='error'?{bubbles:true,cancelable:true}:undefined),true)},failed_=(r,n,t)=>finish(r,'error',{result:undefined,error:new DOMException(t,n)});
// Waits until nobody has the database open, then until it is free, and calls f with the lock.
function aloneWith(r,name,hash,was,next,f){let times=0;const look=()=>{const n=N.dbLinks(hash,times?undefined:JSON.stringify([was,next]));if(n){if(times++===2)dispatch(r,new IDBVersionChangeEvent('blocked',{oldVersion:was,newVersion:next}),true);N.timer(look,times<5?1:20);return}waitLock([hash,true],tx=>{if(N.dbLinks(hash)){N.dbEnd(tx,false);look()}else f(tx)})};look()}
function openDb(r,name,want){
    const hash=N.dbHash(name),connect=meta=>{const s={name,hash,meta,link:N.dbLink(hash),txs:new Set,closed:false,upgrade:null};return new IDBDatabase($key,s)};
    waitLock([hash,false],tx=>{
        const meta=readMeta(name),had=meta?.version??0,to=want??(had||1);if(to<had){N.dbEnd(tx,false);failed_(r,'VersionError',`The database has the version ${had}, more than ${to}`);return}
        if(meta&&to===had){const db=connect(meta);N.dbEnd(tx,false);finish(r,'success',{result:db});return}
        N.dbEnd(tx,false);aloneWith(r,name,hash,had,to,tx=>{
            const meta=readMeta(name)??{version:0,stores:new Map},had=meta.version;if(had>=to){N.dbEnd(tx,false);openDb(r,name,want);return}
            const db=connect({...meta,version:to}),d=dbOf(db),t=makeTx(db,null,'versionchange',{id:tx,undo(){d.meta=readMeta(name)??{version:0,stores:new Map};d.upgrade=null},over(ok){d.upgrade=null;const o=requestOf_(r);o.tx=null;o.open=false;if(ok&&!d.closed)finish(r,'success',{result:db});else{db.close();failed_(r,'AbortError','The upgrade was aborted')}}});
            d.upgrade=t;Object.assign(requestOf_(r),{tx:t,open:true});finish(r,'',{result:db},new IDBVersionChangeEvent('upgradeneeded',{oldVersion:had,newVersion:to}));if(txOf(t).state!=='done')later(stepTx,t);
        });
    });
}
class IDBFactory{
    constructor(k){if(k!==$key)illegal()}open(n,v){need(arguments,1,'open');n=str(n);if(v!==undefined){v=Math.trunc(num(v));if(!(v>=1&&v<=2**53-1))throw new TypeError('The version is a number from 1')}noDb();const r=newRequest(IDBOpenDBRequest,{});later(openDb,r,n,v);return r}
    deleteDatabase(n){need(arguments,1,'deleteDatabase');n=str(n);noDb();const r=newRequest(IDBOpenDBRequest,{}),hash=N.dbHash(n);later(()=>{const was=readMeta(n)?.version??0;aloneWith(r,n,hash,was,null,tx=>{const m=readMeta(n);if(m){for(const s of m.stores.values())dropStore(tx,s);const k=metaKey(n);N.dbDrop(tx,0,k,above(k))}N.dbEnd(tx,true);finish(r,'success',{result:undefined},new IDBVersionChangeEvent('success',{oldVersion:m?.version??0,newVersion:null}))})});return r}
    async databases(){noDb();const a=N.dbKey(['db']).slice(0,-1);return pairs(N.dbScan(0,a,above(a),false,0,0xffffffff,true),(k,v)=>({name:readKey(k)[1],version:unpack(v).version}))}cmp(a,b){return Math.sign(compareBytes(dbKey(a),dbKey(b)))}
}
const indexedDB=new IDBFactory($key);
// ---- caches ----
const withTable=(id,alone,f)=>new Promise((ok,no)=>waitLock([id,alone],async tx=>{try{const v=f(tx);if(N.dbEnd(tx,alone))ok(v);else if(alone)no(new DOMException('There is no room for the data','QuotaExceededError'));else ok(v)}catch(e){N.dbEnd(tx,false);no(e)}}));
const cacheKey=n=>dbKey(['c',n]),cacheList=()=>{const a=N.dbKey(['c']).slice(0,-1);return pairs(N.dbScan(0,a,above(a),false,0,0xffffffff,true),(k,v)=>({name:readKey(k)[1],id:v[0],at:v[1]})).sort((a,b)=>a.at-b.at)},tableOf_=new WeakMap;
const asRequest=q=>q instanceof Request?q:new Request(q),bare=u=>u.split('#')[0],hits=(t,q,o)=>{ // rows [number, url, headers of the request, status, text, headers, address, type, bytes]
    if(q!==undefined)q=asRequest(q);if(q&&q.method!=='GET'&&!o?.ignoreMethod)return [];const cut=u=>o?.ignoreSearch?bare(u).split('?')[0]:bare(u),want=q&&cut(q.url),l=[];
    for(const [k,v] of pairs(N.dbScan(t,undefined,undefined,false,0,0xffffffff,true),(k,v)=>[k,v])){if(!v||want!==undefined&&cut(v[1])!==want)continue;if(q&&!o?.ignoreVary){const vary=new Headers(v[5]).get('vary'),h=new Headers(v[2]);if(vary&&vary.split(/\s*,\s*/).some(n=>n==='*'||(h.get(n)??'')!==(q.headers.get(n)??'')))continue}l.push([k,v])}return l;
};
const cached=v=>answer({status:v[3],statusText:v[4],headers:new Headers(v[5]),url:v[6],type:v[7]},v[8]===null?null:new Uint8Array(v[8]));
class Cache{
    constructor(k,id){if(k!==$key)illegal();tableOf_.set(this,id)}
    async match(q,o){need(arguments,1,'match');const l=await this.matchAll(q,o);return l[0]}async matchAll(q,o){const t=tableOf_.get(this);return withTable(t,false,()=>hits(t,q,o).map(([,v])=>cached(v)))}async keys(q,o){const t=tableOf_.get(this);return withTable(t,false,()=>hits(t,q,o).map(([,v])=>new Request(v[1],{headers:v[2]})))}
    async add(q){return this.addAll([q])}async addAll(l){l=[...l].map(asRequest);const a=await Promise.all(l.map(async q=>{const r=await fetch(q);if(!r.ok||r.status===206)throw new TypeError(`The answer of ${q.url} can't be kept`);return r}));for(let i=0;i<l.length;i++)await this.put(l[i],a[i])}
    async put(q,r){need(arguments,2,'put');q=asRequest(q);if(!/^https?:/.test(q.url)||q.method!=='GET')throw new TypeError('Only answers to GET over HTTP can be kept');if(r.status===206||/(^|,)\s*\*\s*(,|$)/.test(r.headers.get('vary')??''))throw new TypeError('This answer can\'t be kept');if(r.bodyUsed)throw new TypeError('The body was read already');const none=r.body===null,b=none?null:await r.arrayBuffer(),t=tableOf_.get(this);
        await withTable(t,true,tx=>{for(const [k] of hits(t,q))N.dbDrop(tx,t,k,above(k));const last=N.dbScan(t,undefined,undefined,true,0,1,false),n=last.length?readKey(last[0])+1:1;noRoom(N.dbPut(tx,t,dbKey(n),[n,bare(q.url),[...q.headers],r.status,r.statusText,[...r.headers],r.url,r.type,b]))})}
    async delete(q,o){need(arguments,1,'delete');const t=tableOf_.get(this);return withTable(t,true,tx=>{const l=hits(t,q,o);for(const [k] of l)N.dbDrop(tx,t,k,above(k));return l.length>0})}
}
class CacheStorage{
    constructor(k){if(k!==$key)illegal()}async open(n){need(arguments,1,'open');noDb();n=str(n);return new Cache($key,await withTable(0,true,tx=>{const k=cacheKey(n),v=rowAt(0,k);if(v)return v[0];const id=N.dbTable();noRoom(N.dbPut(tx,0,k,[id,Date.now()]));return id}))}async has(n){noDb();return rowAt(0,cacheKey(str(n)))!==undefined}async keys(){noDb();return cacheList().map(c=>c.name)}
    async delete(n){noDb();const k=cacheKey(str(n));return withTable(0,true,tx=>{const v=rowAt(0,k);if(!v)return false;N.dbDrop(tx,v[0]);N.dbDrop(tx,0,k,above(k));return true})}async match(q,o){noDb();for(const c of cacheList())if(o?.cacheName===undefined||o.cacheName===c.name){const r=await new Cache($key,c.id).match(q,o);if(r)return r}return undefined}
}
const caches=new CacheStorage($key);
def(StorageManager.prototype,{async estimate(){return {quota:1073741824,usage:N.dbUsed()??0}}});
replaced({get indexedDB(){return indexedDB},get caches(){return info('secure')?caches:undefined}});
expose({DOMStringList,IDBKeyRange,IDBRequest,IDBOpenDBRequest,IDBVersionChangeEvent,IDBTransaction,IDBObjectStore,IDBIndex,IDBCursor,IDBCursorWithValue,IDBRecord,IDBDatabase,IDBFactory,Cache,CacheStorage});
