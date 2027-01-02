// The scope of a worker: made of a window by taking away what workers don't
// have. Its thread and its page are in ports.c, the other side is Worker in net.js.
{const scope=N.scope();if(scope){
    const [shared,name,port]=scope,kept=new Set(('AbortController AbortSignal Blob BroadcastChannel ByteLengthQueuingStrategy Cache CacheStorage CanvasGradient CanvasPattern CloseEvent CompressionStream CountQueuingStrategy Crypto CryptoKey CustomEvent DOMException DOMMatrix DOMMatrixReadOnly DOMPoint DOMPointReadOnly DOMQuad DOMRect DOMRectReadOnly DOMStringList DecompressionStream ErrorEvent Event EventSource EventTarget File FileList FileReader FontFace FormData Headers '+
        'IDBCursor IDBCursorWithValue IDBDatabase IDBFactory IDBIndex IDBKeyRange IDBObjectStore IDBOpenDBRequest IDBRequest IDBTransaction IDBVersionChangeEvent ImageBitmap ImageBitmapRenderingContext ImageData Lock LockManager MessageChannel MessageEvent MessagePort OffscreenCanvas OffscreenCanvasRenderingContext2D Path2D Performance PerformanceEntry PerformanceMark PerformanceMeasure PerformanceObserver PerformanceObserverEntryList PerformanceResourceTiming PermissionStatus Permissions '+
        'ProgressEvent PromiseRejectionEvent ReadableByteStreamController ReadableStream ReadableStreamBYOBReader ReadableStreamDefaultController ReadableStreamDefaultReader Request Response Scheduler StorageManager SubtleCrypto TaskController TaskSignal TextDecoder TextDecoderStream TextEncoder TextEncoderStream TextMetrics TransformStream TransformStreamDefaultController URL URLSearchParams WebAssembly WebGL2RenderingContext WebGLActiveInfo WebGLBuffer WebGLContextEvent WebGLFramebuffer WebGLObject WebGLProgram WebGLQuery WebGLRenderbuffer WebGLRenderingContext WebGLSampler WebGLShader WebGLShaderPrecisionFormat WebGLSync WebGLTexture WebGLTransformFeedback WebGLUniformLocation WebGLVertexArrayObject WebSocket Worker WritableStream WritableStreamDefaultController WritableStreamDefaultWriter '+
        'XMLHttpRequest XMLHttpRequestEventTarget XMLHttpRequestUpload addEventListener removeEventListener dispatchEvent atob btoa caches cancelAnimationFrame clearInterval clearTimeout console createImageBitmap crossOriginIsolated crypto fetch indexedDB isSecureContext origin performance queueMicrotask reportError requestAnimationFrame scheduler self setInterval setTimeout structuredClone trustedTypes').split(' '));
    for(const k of own(G))if(typeof k==='string'&&!natives.has(k)&&!kept.has(k))delete G[k];
    if(shared)for(const k of ['requestAnimationFrame','cancelAnimationFrame','Worker'])delete G[k];
    class WorkerGlobalScope extends EventTarget{constructor(){illegal()}}class DedicatedWorkerGlobalScope extends WorkerGlobalScope{}class SharedWorkerGlobalScope extends WorkerGlobalScope{}
    const Scope=shared?SharedWorkerGlobalScope:DedicatedWorkerGlobalScope;
    class WorkerLocation{constructor(k){if(k!==$key)illegal()}get href(){return info('url')}get origin(){return info('origin')}toString(){return info('url')}}
    for(const k of ['protocol','host','hostname','port','pathname','search','hash'])defineProperty(WorkerLocation.prototype,k,{get(){return new URL(info('url'))[k]},enumerable:true,configurable:true});
    class WorkerNavigator{constructor(){illegal()}}
    for(const k of ['userAgent','appVersion','appName','appCodeName','product','platform','language','languages','onLine','hardwareConcurrency','deviceMemory','permissions','storage','locks'])defineProperty(WorkerNavigator.prototype,k,Object.getOwnPropertyDescriptor(Navigator.prototype,k));
    const place=new WorkerLocation($key),agent=create(WorkerNavigator.prototype),ended=()=>{N.portSend(port,[2]);N.portClose(port);farPorts.delete(port)};
    replaced({get self(){return G}});
    def(G,{get location(){return place},get navigator(){return agent},get name(){return name},set name(v){defineProperty(G,'name',{value:v,writable:true,enumerable:true,configurable:true})},close(){if(!shared)ended();N.scopeClose()},
        importScripts(...l){
            if(info('module'))throw new TypeError('A module can\'t use importScripts()');
            for(const u of l.map(u=>N.resolve(null,str(u))??fail('SyntaxError',`'${u}' is not a valid URL`))){
                const a=/^https?:/.test(u)?N.fetchWait(u,'GET','',null,1,0,true):[200,'',u,N.local(u)];if(!a||a[0]<200||a[0]>299||!a[3])fail('NetworkError',`The script ${u} can't be loaded`);N.run(text8(new Uint8Array(a[3])),a[2]);
            }
        }});
    for(const k of ['importScripts','close'])defineProperty(G,k,{writable:true});
    if(!shared)def(G,{postMessage(v,t){farSend(port,v,transferOf(t))}});
    setPrototypeOf(G,Scope.prototype);defineProperty(G,Symbol.toStringTag,{value:shared?'SharedWorkerGlobalScope':'DedicatedWorkerGlobalScope',configurable:true});
    handlers(G,'error languagechange offline online rejectionhandled unhandledrejection '+(shared?'connect':'message messageerror'));
    expose({WorkerGlobalScope,[Scope.name]:Scope,WorkerLocation,WorkerNavigator});
    for(const k of ['-interactive','-complete','-visible'])internal[k]=noop;
    // An error nobody here stops goes to the one who made the worker.
    const tell=(...l)=>{if(shared)N.log('error',l[0]);else N.portSend(port,[1,...l])};
    H.report=e=>{const message='Uncaught '+describe(e),[filename,lineno,colno]=placeOf(e);if(dispatch(G,new ErrorEvent('error',{cancelable:true,message,filename,lineno,colno,error:e}),true))tell(message,filename,lineno,colno)};
    scopeError=e=>!dispatch(G,new ErrorEvent('error',{cancelable:true,message:e.message,filename:e.filename,lineno:e.lineno,colno:e.colno}),true)||(tell(e.message,e.filename,e.lineno,e.colno),true);
    const named=H.named;H.named=(t,type,a,b,c)=>{if(type==='-failed')tell(a,info('url'),0,0);else if(type!=='-started')return named(t,type,a,b,c);else{farPorts.set(port,m=>{if(m[0]===0)portMessage(G,m.slice(1));else if(m[0]===3){const p=farTypes.MessagePort[1](null,m[1]);dispatch(G,new MessageEvent('connect',{data:'',ports:[p],source:p}),true)}});N.portTake(port)}return false};
}}
