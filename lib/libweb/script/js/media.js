// ---- films and sound: <video>, <audio>, MediaSource, <track> and the buttons of the player ----
// The state of an element lives here, the player itself in media/ (N.media*).
class TimeRanges{#l;constructor(k,l=[]){if(k!==$key)illegal();this.#l=l}get length(){return this.#l.length}start(i){if(!(i>=0&&i<this.#l.length))fail('IndexSizeError','There is no such range');return this.#l[i][0]}end(i){if(!(i>=0&&i<this.#l.length))fail('IndexSizeError','There is no such range');return this.#l[i][1]}}
class MediaError{constructor(c,m){defineProperties(this,{code:{value:c,enumerable:true},message:{value:m,enumerable:true}})}}constants(MediaError,{MEDIA_ERR_ABORTED:1,MEDIA_ERR_NETWORK:2,MEDIA_ERR_DECODE:3,MEDIA_ERR_SRC_NOT_SUPPORTED:4});
const medias=new WeakMap,mediaSources=new Map; // element -> state, address -> MediaSource
const mediaOf=e=>{let s=medias.get(e);if(!s)medias.set(e,s={src:'',network:0,ready:0,open:false,paused:true,waiting:[],rate:1,usual:1,volume:1,muted:e.hasAttribute('muted'),error:null,seeking:false,ended:false,time:0,duration:NaN,width:0,height:0,source:null,object:null,turn:0,auto:true,posterShown:true,tracks:null,frames:[],want:null,asked:0,ui:null,pictures:0,dropped:0,pitch:true,audio:false,video:false,played:[],pending:null,sleeps:0,lazy:false,ticking:0});return s};
const tell=(e,type)=>{const s=medias.get(e),t=s?.turn;N.timer(()=>{if(s?.turn===t)dispatch(e,new Event(type),true)},0)},tellNow=(e,type)=>dispatch(e,new Event(type),true);
const MP={play:0,seek:1,rate:2,volume:3,duration:4,finish:5,poster:6};
const sound=(e,s)=>{if(s.open)N.mediaDo(e,MP.volume,s.muted?0:s.volume**2)}; // loudness isn't linear for the ear
// Which address is played: srcObject, src, or the first <source> that works.
function chooseMedia(e,again){
    const s=mediaOf(e);N.mediaClose(e);if(s.source){detachSource(s.source);s.source=null}
    s.turn++;if(s.network===2||s.network===1)tell(e,'abort');
    if(s.network){s.network=0;s.ready=0;tell(e,'emptied');if(!s.paused&&!again){s.paused=true;rejectPlays(s,'AbortError','The play() request was interrupted by a new load request')}}
    s.open=false;s.ready=0;s.seeking=s.ended=false;s.time=0;s.duration=NaN;s.error=null;s.width=s.height=0;s.auto=true;s.posterShown=true;s.rate=s.usual;s.want=null;s.src='';s.played=[];s.mark=null;s.audio=s.video=false;s.lazy=false;N.mediaDo(e,MP.poster,1);mediaShow(e);
    const turn=s.turn;
    if(!s.object&&!e.hasAttribute('src')&&!e.querySelector(':scope>source')){s.network=3;queueMicrotask(()=>{if(s.turn===turn)s.network=0});return}
    s.network=3;s.pending=e.hasAttribute('src')||s.object?null:{next:null};
    queueMicrotask(()=>{
        if(s.turn!==turn)return;
        s.network=2;tell(e,'loadstart');
        if(s.object){s.object instanceof MediaSource?openSource(e,s.object):s.object instanceof Blob?openMedia(e,URL.createObjectURL(s.object)):mediaFailed(e,4,'This kind of srcObject can\'t be played');return}
        if(s.pending){nextMedia(e);return}
        const u=e.getAttribute('src');if(!u){mediaFailed(e,4,'The src attribute is empty');return}
        openMedia(e,N.resolve(null,u)??u);
    });
}
function nextMedia(e){
    const s=mediaOf(e);let k=s.pending.next?s.pending.next.nextElementSibling:e.firstElementChild;
    for(;k;k=k.nextElementSibling){
        if(k.localName!=='source')continue;
        s.pending.next=k;const u=k.getAttribute('src'),t=k.getAttribute('type'),m=k.getAttribute('media');
        if(!u||t&&!N.mediaCan(t)||m&&!matchMedia(m).matches){N.timer(()=>dispatch(k,new Event('error'),true),0);continue}
        openMedia(e,N.resolve(null,u)??u);return;
    }
    s.network=3;s.error=null;rejectPlays(s,'NotSupportedError','There is no source that can be played');mediaShow(e);
}
function openMedia(e,url){
    const s=mediaOf(e);s.src=url;const from=mediaSources.get(url);if(from){openSource(e,from);return}
    if(e.preload==='none'&&!e.autoplay&&s.paused&&!s.want){s.lazy=true;s.network=1;tell(e,'suspend');mediaShow(e);return}
    s.lazy=false;s.network=2;const c=e.crossOrigin;
    if(!N.mediaOpen(e,url,c==null?-1:c==='use-credentials'?1:0)){mediaFailed(e,4,'There is no decoder for this media');return}
    opened(e);
}
function opened(e){const s=mediaOf(e);s.open=true;s.opened=N.now();sound(e,s);if(s.rate!==1)N.mediaDo(e,MP.rate,s.rate);if(!s.paused)N.mediaDo(e,MP.play,1);const t=/[#&]t=(?:npt:)?([\d.]+)/.exec(s.src);if(s.want==null&&t)s.want=+t[1];if(s.want!=null){N.mediaDo(e,MP.seek,s.want);s.time=s.want;s.want=null}mediaShow(e);ticking(e)}
function mediaFailed(e,code,text){
    const s=mediaOf(e);N.mediaClose(e);s.open=false;
    if(s.ready===0&&s.pending?.next){const k=s.pending.next;N.timer(()=>dispatch(k,new Event('error'),true),0);nextMedia(e);return}
    s.error=new MediaError(code,text);s.network=code===4?3:1;if(code===4)s.ready=0;rejectPlays(s,code===4?'NotSupportedError':'AbortError',text);tell(e,'error');mediaShow(e);
}
const rejectPlays=(s,name,text)=>{for(const p of s.waiting.splice(0))p.reject(new DOMException(text,name))},resolvePlays=s=>{for(const p of s.waiting.splice(0))p.resolve()};
// Something changed in the player: the events that tell the page about it.
internal['-media']=e=>{
    const s=medias.get(e);if(!s?.open)return;
    const k=N.mediaState(e);if(!k)return;
    const old=s.ready,turn=s.turn,over=()=>s.turn!==turn||!s.open;
    [s.time,,s.width,s.height]=k;s.audio=k[7];s.video=k[6];s.pictures=k[10];s.dropped=k[11];
    if(k[8]){if(k[8]===4||!old)mediaFailed(e,4,k[9]);else mediaFailed(e,k[8],k[9]);return}
    const length=k[1],ready=k[3+1];
    if(ready>0&&!old){
        s.duration=length;s.ready=1;tellNow(e,'durationchange');if(over())return;if(s.video)tellNow(e,'resize');if(over())return;tellNow(e,'loadedmetadata');if(over())return;
    }else if(ready>0&&!Object.is(length,s.duration)){s.duration=length;tellNow(e,'durationchange');if(over())return}
    if(s.source)for(const b of s.source._s.buffers)bufferDone(e,b);
    if(over())return;
    s.ready=Math.max(ready,s.ready?1:0);
    if(s.ready>=2&&old<2&&!s.loaded){s.loaded=turn;tellNow(e,'loadeddata');if(over())return}
    if(s.seeking&&!k[12]){s.seeking=false;tellNow(e,'timeupdate');if(over())return;tellNow(e,'seeked');if(over())return;cueTick(e)}
    if(s.ready>=3&&old<3){
        tellNow(e,'canplay');if(over())return;
        if(!s.paused){resolvePlays(s);tellNow(e,'playing');if(over())return}
    }else if(s.ready>=3&&!s.paused&&s.waiting.length){resolvePlays(s);tellNow(e,'playing');if(over())return}
    if(s.ready===4&&old<4){tellNow(e,'canplaythrough');if(over())return}
    if(s.ready>=3&&s.auto&&s.paused&&e.autoplay&&e.isConnected&&(s.muted||s.volume===0||!s.audio||info('activated'))){s.auto=false;startPlaying(e,s);if(over())return}
    if(s.ready<3&&old>=3&&!s.paused&&!k[5]&&!s.seeking){tellNow(e,'timeupdate');if(over())return;tellNow(e,'waiting');if(over())return}
    if(k[5]&&!s.ended){
        if(e.loop){s.time=0;s.seeking=true;N.mediaDo(e,MP.seek,0);tellNow(e,'seeking');return}
        s.ended=true;s.time=k[0];played(s,s.mark??s.time,s.time);s.mark=null;tellNow(e,'timeupdate');if(over())return;
        if(!s.paused){s.paused=true;N.mediaDo(e,MP.play,0);tellNow(e,'pause');if(over())return}
        tellNow(e,'ended');if(over())return;
        if(!e.isConnected&&!s.source)N.timer(()=>{if(s.ended&&s.turn===turn&&!e.isConnected){N.mediaClose(e);s.open=false;s.asleep=true}},3000); // nobody may need it again: no threads for it
    }
    mediaShow(e);ticking(e);
};
internal['-media-picture']=e=>{
    const s=medias.get(e);if(!s?.frames.length)return;
    const list=s.frames.splice(0),now=N.now(),k=N.mediaState(e);requestAnimationFrame(t=>{for(const f of list)try{f.fn(now,{presentationTime:now,expectedDisplayTime:t,width:k[2],height:k[3],mediaTime:k[0],presentedFrames:k[10],processingDuration:0})}catch(x){reportError(x)}});
};
internal['-media-arrived']=e=>{const s=mediaOf(e);if(!s.network&&(e.hasAttribute('src')||e.querySelector(':scope>source')))chooseMedia(e);else if(s.network===3&&s.pending&&!s.pending.next)nextMedia(e);mediaShow(e);if(s.open)internal['-media'](e);mediaTracks(e)};
internal['-media-src']=e=>{if(e.hasAttribute('src'))chooseMedia(e)};
internal['-media-left']=e=>{N.timer(()=>{if(!e.isConnected)e.pause()},0)};
// Four times a second while it plays: where it is.
function ticking(e){
    const s=mediaOf(e);if(s.ticking)return;
    const go=()=>{s.ticking=0;if(!s.open||s.turn!==turn)return;
        const k=N.mediaState(e);if(k&&!s.paused&&!s.seeking&&!k[5]&&s.ready>=3){played(s,s.mark??s.time,k[0]);s.mark=s.time=k[0];tellNow(e,'timeupdate');cueTick(e)}
        if(s.open&&!s.source&&s.network===2){if(N.mediaLoading(e)){tellNow(e,'progress')}else if(s.ready>=2){s.network=1;tellNow(e,'suspend')}}else if(s.open&&!s.source&&s.network===1&&N.mediaLoading(e))s.network=2;
        mediaShow(e);if(s.open&&(!s.paused||s.network===2&&!s.source))s.ticking=N.timer(go,250);else s.ticking=0;
    },turn=s.turn;s.ticking=N.timer(go,250);
}
const played=(s,a,b)=>{if(b<=a||b-a>5)return;const l=s.played,k=l.find(r=>a>=r[0]-.1&&a<=r[1]+.1);if(k)k[1]=Math.max(k[1],b);else{l.push([a,b]);l.sort((x,y)=>x[0]-y[0])}};
function startPlaying(e,s){
    s.paused=false;s.mark=s.time;if(s.ended||s.duration&&s.time>=s.duration){if(s.ended)seekTo(e,s,0);s.ended=false}
    if(s.posterShown){s.posterShown=false;N.mediaDo(e,MP.poster,0)}
    if(s.open)N.mediaDo(e,MP.play,1);
    tell(e,'play');if(s.ready>=3){const t=s.turn;N.timer(()=>{if(s.turn===t&&!s.paused){tellNow(e,'playing');resolvePlays(s)}},0)}else tell(e,'waiting');ticking(e);mediaShow(e);
}
function seekTo(e,s,t){
    t=Math.max(0,Math.min(t,s.duration>=0?s.duration:Infinity));if(s.asleep){s.asleep=false;s.want=t;openMedia(e,s.src)}
    if(!s.open||!s.ready){s.want=t;s.time=t;if(s.open){N.mediaDo(e,MP.seek,t);s.want=null}return}
    if(!s.paused)played(s,s.mark??s.time,s.time);s.mark=s.time=t;s.ended=false;s.seeking=true;s.ready=Math.min(s.ready,1);if(s.posterShown){s.posterShown=false;N.mediaDo(e,MP.poster,0)}N.mediaDo(e,MP.seek,t);tell(e,'seeking');mediaShow(e);
}
class HTMLMediaElement extends HTMLElement{
    get error(){return mediaOf(this).error}get networkState(){return mediaOf(this).network}get readyState(){return mediaOf(this).ready}get currentSrc(){return mediaOf(this).src}
    get buffered(){const s=mediaOf(this);return new TimeRanges($key,s.open?N.mediaRanges(this,-1):[])}get seekable(){const s=mediaOf(this),d=s.duration;return new TimeRanges($key,s.ready<1?[]:d===Infinity?s.source?s.source._s.live?[s.source._s.live]:N.mediaRanges(this,-1).length?[[0,N.mediaRanges(this,-1).at(-1)[1]]]:[]:[]:[[0,d]])}get played(){return new TimeRanges($key,mediaOf(this).played.map(r=>[...r]))}
    get seeking(){return mediaOf(this).seeking}get currentTime(){const s=mediaOf(this);if(s.open&&!s.seeking&&!s.paused&&s.ready>=3){const k=N.mediaState(this);if(k&&!k[12])return k[0]}return s.time}
    set currentTime(v){v=+v;if(v-v!==0)throw new TypeError('The time is not a number');seekTo(this,mediaOf(this),v)}fastSeek(v){this.currentTime=v}
    get duration(){return mediaOf(this).duration}get paused(){return mediaOf(this).paused}get ended(){return mediaOf(this).ended}
    get srcObject(){return mediaOf(this).object}set srcObject(v){if(v!==null&&!(v instanceof MediaSource||v instanceof Blob||typeof v==='object'))throw new TypeError('It is no source of media');mediaOf(this).object=v;chooseMedia(this)}
    get volume(){return mediaOf(this).volume}set volume(v){v=+v;if(!(v>=0&&v<=1))fail('IndexSizeError','The volume is between 0 and 1');const s=mediaOf(this);if(s.volume===v)return;s.volume=v;sound(this,s);tell(this,'volumechange');mediaShow(this)}
    get muted(){return mediaOf(this).muted}set muted(v){const s=mediaOf(this);v=!!v;if(s.muted===v)return;s.muted=v;sound(this,s);tell(this,'volumechange');mediaShow(this)}
    get playbackRate(){return mediaOf(this).rate}set playbackRate(v){v=+v;if(v-v!==0)throw new TypeError('The rate is not a number');if(v<0||v>16||v&&v<.0625)fail('NotSupportedError','The rate is between 0.0625 and 16');const s=mediaOf(this);if(s.rate===v)return;s.rate=v;if(s.open)N.mediaDo(this,MP.rate,v);tell(this,'ratechange')}
    get defaultPlaybackRate(){return mediaOf(this).usual}set defaultPlaybackRate(v){v=+v;if(v-v!==0)throw new TypeError('The rate is not a number');mediaOf(this).usual=v;tell(this,'ratechange')}get preservesPitch(){return mediaOf(this).pitch}set preservesPitch(v){mediaOf(this).pitch=!!v}
    get textTracks(){return trackList(this)}addTextTrack(kind,label='',language=''){kind=str(kind);if(!trackKinds.includes(kind))throw new TypeError('There is no such kind of a track');const t=new TextTrack($key,{kind,label:str(label),language:str(language),mode:'hidden',element:this});trackList(this)._add(t);return t}
    canPlayType(t){return ['','maybe','probably'][N.mediaCan(str(t))]}load(){chooseMedia(this)}
    play(){
        const s=mediaOf(this);if(s.error?.code===4||s.network===3&&s.pending?.next)return Promise.reject(new DOMException(s.error?.message??'There is no source that can be played','NotSupportedError'));
        if(!s.muted&&s.volume&&this.localName!=='canvas'&&!info('activated'))return Promise.reject(new DOMException('play() failed because the user didn\'t interact with the document first','NotAllowedError'));
        if(!s.network&&(this.hasAttribute('src')||this.querySelector(':scope>source')||s.object))chooseMedia(this);
        const p=new Promise((resolve,reject)=>s.waiting.push({resolve,reject}));s.auto=false;if(s.asleep){s.asleep=false;s.want=0;s.paused=false;s.ended=false;openMedia(this,s.src);tell(this,'play')}
        else if(s.paused)startPlaying(this,s);else if(s.ready>=3){const t=s.turn;N.timer(()=>s.turn===t&&resolvePlays(s),0)}
        if(s.lazy){s.want??=null;openMedia(this,s.src)}return p;
    }
    pause(){const s=mediaOf(this);s.auto=false;if(s.paused)return;s.time=this.currentTime;s.paused=true;if(s.open)N.mediaDo(this,MP.play,0);const l=s.waiting.splice(0);N.timer(()=>{for(const p of l)p.reject(new DOMException('The play() request was interrupted by a call to pause()','AbortError'))},0);tell(this,'timeupdate');tell(this,'pause');mediaShow(this)}
    captureStream(){fail('NotSupportedError','Media can\'t be captured')}setSinkId(id){return id?Promise.reject(new DOMException('There is no such device','NotFoundError')):Promise.resolve()}get sinkId(){return ''}setMediaKeys(){return Promise.resolve()}get mediaKeys(){return null}
}
constants(HTMLMediaElement,{NETWORK_EMPTY:0,NETWORK_IDLE:1,NETWORK_LOADING:2,NETWORK_NO_SOURCE:3,HAVE_NOTHING:0,HAVE_METADATA:1,HAVE_CURRENT_DATA:2,HAVE_FUTURE_DATA:3,HAVE_ENOUGH_DATA:4});
reflect(HTMLMediaElement,'src:u crossOrigin:o preload:e(none|metadata|auto)=metadata autoplay:b loop:b controls:b defaultMuted:b@muted');handlers(HTMLMediaElement.prototype,'encrypted waitingforkey');
html('HTMLAudioElement','audio','',null,HTMLMediaElement);html('HTMLVideoElement','video','width:n height:n poster:u playsInline:b disablePictureInPicture:b',{get videoWidth(){const s=mediaOf(this);return s.ready?s.width:0},get videoHeight(){const s=mediaOf(this);return s.ready?s.height:0},getVideoPlaybackQuality(){const s=mediaOf(this);return {creationTime:N.now(),totalVideoFrames:s.pictures+s.dropped,droppedVideoFrames:s.dropped,corruptedVideoFrames:0}},get webkitDecodedFrameCount(){return mediaOf(this).pictures},get webkitDroppedFrameCount(){return mediaOf(this).dropped},
    requestPictureInPicture(){return Promise.reject(new DOMException('There are no such windows','NotSupportedError'))},requestVideoFrameCallback(fn){const s=mediaOf(this);s.frames.push({id:++s.asked,fn});return s.asked},cancelVideoFrameCallback(id){const s=mediaOf(this);s.frames=s.frames.filter(f=>f.id!==id)},webkitEnterFullscreen(){this.requestFullscreen()}},HTMLMediaElement);
// ---- MediaSource ----
const partOps={append:0,busy:1,abort:2,remove:3,window:4,offset:5,drop:6},sourceTypes=/^(video|audio)\/(mp4|webm|mpeg|aac)\b/i;
class SourceBufferList extends EventTarget{constructor(k){if(k!==$key)illegal();super();this._l=[]}get length(){return this._l.length}}indexed(SourceBufferList.prototype,function(i){return this._l[i]});listLike(SourceBufferList.prototype);handlers(SourceBufferList.prototype,'addsourcebuffer removesourcebuffer');
const hidden=(o,k,v)=>defineProperty(o,k,{value:v,writable:true});
class SourceBuffer extends EventTarget{
    constructor(k,s){if(k!==$key)illegal();super();hidden(this,'_s',s)}
    get updating(){return this._s.updating}get mode(){return this._s.mode}set mode(v){const s=this._s;this.#free();if(v!=='segments'&&v!=='sequence')return;s.mode=v;this.#window()}
    get buffered(){const s=this._s;if(!s.owner)fail('InvalidStateError','The buffer was removed');return new TimeRanges($key,s.owner._s.element?N.mediaRanges(s.owner._s.element,s.part):[])}
    get timestampOffset(){const s=this._s;return s.mode==='sequence'&&s.owner?._s.element?N.mediaPart(s.owner._s.element,s.part,partOps.offset):s.offset}set timestampOffset(v){this.#free();v=+v;if(v-v!==0)throw new TypeError('The offset is not a number');this._s.offset=v;this.#open();this.#window()}
    get appendWindowStart(){return this._s.from}set appendWindowStart(v){this.#free();v=+v;if(!(v>=0&&v<this._s.to))throw new TypeError('The window would be empty');this._s.from=v;this.#window()}get appendWindowEnd(){return this._s.to}set appendWindowEnd(v){this.#free();v=+v;if(!(v>this._s.from))throw new TypeError('The window would be empty');this._s.to=v;this.#window()}
    get audioTracks(){return []}get videoTracks(){return []}get textTracks(){return []}
    #free(){const s=this._s;if(!s.owner)fail('InvalidStateError','The buffer was removed');if(s.updating)fail('InvalidStateError','The buffer is being updated')}#window(){const s=this._s;N.mediaPart(s.owner._s.element,s.part,partOps.window,s.from,s.to,s.offset,s.mode==='sequence')}
    #open(){const m=this._s.owner._s;if(m.state==='ended'){m.state='open';N.mediaDo(m.element,MP.finish,0);tell(this._s.owner,'sourceopen')}}
    appendBuffer(d){
        const b=bytesOf(d);if(!b)throw new TypeError('appendBuffer needs bytes');this.#free();this.#open();const s=this._s;
        if(!N.mediaPart(s.owner._s.element,s.part,partOps.append,b.buffer,b.byteOffset,b.byteLength))fail('QuotaExceededError','The buffer is full');
        s.updating=true;s.work='append';tell(this,'updatestart');internal['-media'](s.owner._s.element);
    }
    abort(){const s=this._s;if(!s.owner)fail('InvalidStateError','The buffer was removed');if(s.owner._s.state!=='open')fail('InvalidStateError','The source is not open');if(s.work==='remove')fail('InvalidStateError','A part is being removed');
        if(s.updating){s.updating=false;s.work=null;tell(this,'abort');tell(this,'updateend')}N.mediaPart(s.owner._s.element,s.part,partOps.abort);s.from=0;s.to=Infinity;this.#window()}
    remove(a,b){this.#free();a=+a;b=+b;const s=this._s,d=s.owner._s.length;if(d!==d||!(a>=0)||a>d||!(b>a))throw new TypeError('The range is not valid');this.#open();s.updating=true;s.work='remove';tell(this,'updatestart');const e=s.owner._s.element;N.mediaPart(e,s.part,partOps.remove,a,b);N.timer(()=>{if(s.work!=='remove')return;s.updating=false;s.work=null;dispatch(this,new Event('update'),true);dispatch(this,new Event('updateend'),true)},0)}
    changeType(t){this.#free();t=str(t);if(!MediaSource.isTypeSupported(t))fail('NotSupportedError','This type can\'t be played');if(t.split(/[/;]/)[1]!==this._s.type.split(/[/;]/)[1])fail('NotSupportedError','Another container can\'t follow')}
}
handlers(SourceBuffer.prototype,'updatestart update updateend error abort');
function bufferDone(e,b){ // the bytes that were appended have been read
    const s=b._s;if(s.work!=='append')return;const k=N.mediaPart(e,s.part,partOps.busy);if(k>0)return;
    s.updating=false;s.work=null;
    N.timer(()=>{if(k<0){dispatch(b,new Event('error'),true);dispatch(b,new Event('updateend'),true);if(s.owner?._s.state==='open')s.owner.endOfStream('decode');return}const d=N.mediaState(e)?.[1];if(s.owner&&d===d)s.owner._s.length=d;dispatch(b,new Event('update'),true);dispatch(b,new Event('updateend'),true);const m=mediaOf(e);if(m.open)tellNow(e,'progress')},0);
}
class MediaSource extends EventTarget{
    constructor(){super();hidden(this,'_s',{state:'closed',element:null,buffers:new SourceBufferList($key),length:NaN,live:null})}
    get readyState(){return this._s.state}get sourceBuffers(){return this._s.buffers}get activeSourceBuffers(){return this._s.buffers}
    get duration(){return this._s.state==='closed'?NaN:this._s.length}set duration(v){const s=this._s;v=+v;if(!(v>=0))throw new TypeError('The duration is not valid');if(s.state!=='open'||s.buffers._l.some(b=>b.updating))fail('InvalidStateError','The source is not ready for it');if(v===s.length)return;s.length=v;N.mediaDo(s.element,MP.duration,v);internal['-media'](s.element)}
    addSourceBuffer(t){const s=this._s;t=str(t);if(!t)throw new TypeError('The type is empty');if(!MediaSource.isTypeSupported(t))fail('NotSupportedError','This type can\'t be played');if(s.state!=='open')fail('InvalidStateError','The source is not open');
        const part=N.mediaAdd(s.element,t);if(part<0)fail('QuotaExceededError','There are too many buffers');const b=new SourceBuffer($key,{owner:this,part,type:t,updating:false,work:null,mode:/mpeg|aac/i.test(t)?'sequence':'segments',offset:0,from:0,to:Infinity});if(b.mode==='sequence')b.mode='sequence';s.buffers._l.push(b);tell(s.buffers,'addsourcebuffer');return b}
    removeSourceBuffer(b){const s=this._s,i=s.buffers._l.indexOf(b);if(i<0)fail('NotFoundError','The buffer isn\'t here');if(b._s.updating){b._s.updating=false;b._s.work=null;tell(b,'abort');tell(b,'updateend')}N.mediaPart(s.element,b._s.part,partOps.drop);b._s.owner=null;s.buffers._l.splice(i,1);tell(s.buffers,'removesourcebuffer')}
    endOfStream(why){const s=this._s;if(s.state!=='open'||s.buffers._l.some(b=>b.updating))fail('InvalidStateError','The source is not ready for it');s.state='ended';tell(this,'sourceended');const e=s.element;if(why==='decode'||why==='network'){mediaFailed(e,mediaOf(e).ready?why==='decode'?3:2:4,'The page ended the stream with an error');return}N.mediaDo(e,MP.finish,1);const d=N.mediaState(e)?.[1];if(d===d)s.length=d;internal['-media'](e)}
    setLiveSeekableRange(a,b){this._s.live=[+a,+b]}clearLiveSeekableRange(){this._s.live=null}
    static isTypeSupported(t){t=str(t);return sourceTypes.test(t)&&N.mediaCan(t)>(/codecs/i.test(t)||/mpeg|aac/i.test(t)?0:0)}static get canConstructInDedicatedWorker(){return false}
}
handlers(MediaSource.prototype,'sourceopen sourceended sourceclose');
function openSource(e,m){const s=mediaOf(e);if(m._s.state!=='closed'||!N.mediaOpen(e,null,-1)){mediaFailed(e,4,'The source is in use');return}s.source=m;m._s.element=e;m._s.state='open';opened(e);tell(m,'sourceopen')}
function detachSource(m){m._s.state='closed';m._s.length=NaN;m._s.element=null;for(const b of m._s.buffers._l.splice(0)){b._s.owner=null;b._s.updating=false;b._s.work=null}tell(m,'sourceclose')}
{const make=URL.createObjectURL,drop=URL.revokeObjectURL;defineProperty(URL,'createObjectURL',{value:function createObjectURL(o){if(!(o instanceof MediaSource))return make(o);const u=`blob:${info('origin')}/${crypto.randomUUID()}`;mediaSources.set(u,o);return u},writable:true,configurable:true,enumerable:true});defineProperty(URL,'revokeObjectURL',{value:function revokeObjectURL(u){N.timer(()=>mediaSources.delete(str(u)),1000);drop(u)},writable:true,configurable:true,enumerable:true})}
// ---- text over a film ----
const trackKinds=['subtitles','captions','descriptions','chapters','metadata'],cueTime=t=>{const m=/^(?:(\d+):)?(\d\d):(\d\d)[.,](\d{3})$/.exec(t);return m?(+m[1]||0)*3600+ +m[2]*60+ +m[3]+ +m[4]/1000:NaN};
class TextTrackCue extends EventTarget{constructor(){if(new.target===TextTrackCue)illegal();super();hidden(this,'_s',{track:null,id:'',a:0,b:0,pause:false,on:false})}get track(){return this._s.track}get id(){return this._s.id}set id(v){this._s.id=str(v)}get startTime(){return this._s.a}set startTime(v){this._s.a=+v}get endTime(){return this._s.b}set endTime(v){this._s.b=+v}get pauseOnExit(){return this._s.pause}set pauseOnExit(v){this._s.pause=!!v}}handlers(TextTrackCue.prototype,'enter exit');
class VTTCue extends TextTrackCue{constructor(a,b,t){need(arguments,3,'VTTCue');super();this.startTime=a;this.endTime=b;this.text=str(t);this.region=null;this.vertical='';this.snapToLines=true;this.line='auto';this.lineAlign='start';this.position='auto';this.positionAlign='auto';this.size=100;this.align='center'}
    getCueAsHTML(){const f=D.createDocumentFragment(),stack=[f];for(const m of this.text.matchAll(/<(\/?)([a-z]*)([^>]*)>|([^<]+)/gi)){if(m[4]!==undefined){stack.at(-1).append(m[4].replace(/&(amp|lt|gt|nbsp|lrm|rlm);/g,(x,n)=>({amp:'&',lt:'<',gt:'>',nbsp:'\u00a0',lrm:'\u200e',rlm:'\u200f'})[n]));continue}if(m[1]){if(stack.length>1)stack.pop();continue}const n={b:'b',i:'i',u:'u',ruby:'ruby',rt:'rt'}[m[2]]??'span';if(!m[2])continue;const k=D.createElement(n);if(m[2]==='v')k.title=m[3].trim();stack.at(-1).append(k);stack.push(k)}return f}}
class TextTrackCueList{constructor(k){if(k!==$key)illegal();hidden(this,'_l',[])}get length(){return this._l.length}getCueById(i){return this._l.find(c=>c.id===i)??null}}indexed(TextTrackCueList.prototype,function(i){return this._l[i]});listLike(TextTrackCueList.prototype);
class TextTrack extends EventTarget{
    constructor(k,s){if(k!==$key)illegal();super();hidden(this,'_s',{cues:new TextTrackCueList($key),active:new TextTrackCueList($key),...s})}get kind(){return this._s.kind}get label(){return this._s.label}get language(){return this._s.language}get id(){return this._s.id??''}get inBandMetadataTrackDispatchType(){return ''}
    get mode(){return this._s.mode}set mode(v){const s=this._s;if(!['disabled','hidden','showing'].includes(v)||s.mode===v)return;s.mode=v;s.load?.();const l=trackList(s.element);tell(l,'change');cueTick(s.element)}
    get cues(){return this._s.mode==='disabled'?null:this._s.cues}get activeCues(){return this._s.mode==='disabled'?null:this._s.active}
    addCue(c){const l=this._s.cues._l;c.track?.removeCue(c);c._s.track=this;let i=l.length;while(i&&(l[i-1].startTime>c.startTime||l[i-1].startTime===c.startTime&&l[i-1].endTime<c.endTime))i--;l.splice(i,0,c);if(!this._s.busy)cueTick(this._s.element)}removeCue(c){const l=this._s.cues._l,i=l.indexOf(c);if(i<0)fail('NotFoundError','The cue isn\'t here');l.splice(i,1);c._s.track=null;cueTick(this._s.element)}
}
handlers(TextTrack.prototype,'cuechange');
class TextTrackList extends EventTarget{constructor(k,e){if(k!==$key)illegal();super();hidden(this,'_l',[]);hidden(this,'_e',e)}get length(){return this._l.length}getTrackById(i){return this._l.find(t=>t.id===i)??null}}
hide(TextTrackList.prototype,{_add(t){this._l.push(t);N.timer(()=>{const e=new Event('addtrack');e.track=t;dispatch(this,e,true)},0)}});
indexed(TextTrackList.prototype,function(i){return this._l[i]});listLike(TextTrackList.prototype);handlers(TextTrackList.prototype,'change addtrack removetrack');
const trackList=e=>mediaOf(e).tracks??=new TextTrackList($key,e),trackOf=new WeakMap;
const trackFor=k=>{let t=trackOf.get(k);if(t)return t;const kind=k.getAttribute('kind')?.toLowerCase()??'subtitles';t=new TextTrack($key,{kind:trackKinds.includes(kind)?kind:'metadata',label:k.getAttribute('label')??'',language:k.getAttribute('srclang')??'',id:k.id,mode:'disabled',element:k.parentElement,state:0});trackOf.set(k,t);
    t._s.load=()=>{const s=t._s;if(s.state||s.mode==='disabled')return;const u=k.getAttribute('src');if(!u)return;s.state=1;fetch(N.resolve(null,u),{credentials:'same-origin'}).then(r=>r.ok?r.text():Promise.reject()).then(x=>{s.busy=true;for(const c of readVtt(x))t.addCue(c);s.busy=false;s.state=2;dispatch(k,new Event('load'),true);if(s.element)cueTick(s.element)}).catch(()=>{s.state=3;dispatch(k,new Event('error'),true)})};return t};
function readVtt(text){
    const out=[];text=text.replace(/^\ufeff/,'').replace(/\r\n?/g,'\n');if(!/^WEBVTT(?=[ \t\n]|$)/.test(text))throw new Error('It is no WebVTT');
    for(const block of text.split(/\n{2,}/)){
        const l=block.split('\n').filter((x,i)=>x||i);let i=l.findIndex(x=>x.includes('-->'));if(i<0||i>1)continue;
        const m=/^\s*(\S+)\s+-->\s+(\S+)(.*)$/.exec(l[i]);if(!m)continue;const a=cueTime(m[1]),b=cueTime(m[2]);if(!(b>a))continue;
        const c=new VTTCue(a,b,l.slice(i+1).join('\n'));if(i)c.id=l[0];
        for(const s of m[3].trim().split(/\s+/)){const [k,v]=s.split(':');if(!v)continue;if(k==='line'){const p=v.split(',')[0];c.snapToLines=!p.endsWith('%');c.line=parseFloat(p)}else if(k==='position')c.position=parseFloat(v);else if(k==='size')c.size=parseFloat(v);else if(k==='align')c.align=v;else if(k==='vertical')c.vertical=v}
        out.push(c);
    }
    return out;
}
function mediaTracks(e){const l=trackList(e);for(const k of e.children)if(k.localName==='track'&&!trackOf.has(k)){const t=trackFor(k);l._add(t);if(k.hasAttribute('default')&&!l._l.some(o=>o!==t&&o.mode==='showing'))N.timer(()=>{if(t.mode==='disabled')t.mode='showing'},0)}}
function cueTick(e){
    const s=medias.get(e);if(!s?.tracks)return;const now=e.currentTime,shown=[];
    for(const t of s.tracks._l){
        const q=t._s;if(q.mode==='disabled')continue;
        const on=q.cues._l.filter(c=>c.startTime<=now&&now<c.endTime),old=q.active._l;if(q.mode==='showing'&&/^(sub|cap)/.test(q.kind))shown.push(...on);
        if(on.length===old.length&&on.every((c,i)=>c===old[i]))continue;
        q.active._l=on;for(const c of old)if(!on.includes(c))tell(c,'exit');for(const c of on)if(!old.includes(c))tell(c,'enter');tell(t,'cuechange');
    }
    if(shown.length||s.ui?.cues.firstChild){const u=mediaUi(e);u.cues.replaceChildren(...shown.map(c=>{const p=D.createElement('p'),b=D.createElement('span');b.append(c.getCueAsHTML());p.append(b);if(typeof c.line==='number'&&!c.snapToLines){p.style.position='absolute';p.style.top=c.line+'%'}if(c.align!=='center')p.style.textAlign=c.align;return p}))}
}
html('HTMLTrackElement','track','src:u srclang label default:b',{get kind(){const k=this.getAttribute('kind')?.toLowerCase();return k==null?'subtitles':trackKinds.includes(k)?k:'metadata'},set kind(v){this.setAttribute('kind',v)},get readyState(){return trackFor(this)._s.state??0},get track(){return trackFor(this)}});constants(kinds.HTMLTrackElement,{NONE:0,LOADING:1,LOADED:2,ERROR:3});
// ---- the buttons: a shadow tree of the browser over the picture ----
const icons={play:'M8 5v14l11-7z',pause:'M6 5h4v14H6zM14 5h4v14h-4z',loud:'M3 9v6h4l5 5V4L7 9zm13.5 3A4.5 4.5 0 0 0 14 8v8a4.5 4.5 0 0 0 2.500-4zM14 3.200v2.100a7 7 0 0 1 0 13.400v2.100a9 9 0 0 0 0-17.600z',quiet:'M3 9v6h4l5 5V4L7 9zm13.600 3 2.400-2.400-1.400-1.400-2.400 2.400L12.800 8.200 14 12l-1.200 3.800 2.400-2.400 2.400 2.400 1.400-1.400z',full:'M5 14H3v7h7v-2H5zM3 10h2V5h5V3H3zm16 9h-5v2h7v-7h-2zM14 3v2h5v5h2V3z',again:'M12 5V1L7 6l5 5V7a6 6 0 1 1-6 6H4a8 8 0 1 0 8-8z'};
let uiSheet;const clock=t=>{t=Math.floor(t>=0&&t<Infinity?t:0);const h=Math.floor(t/3600),m=Math.floor(t/60)%60,s=String(t%60).padStart(2,'0');return h?`${h}:${String(m).padStart(2,'0')}:${s}`:`${m}:${s}`};
function mediaUi(e){
    const s=mediaOf(e);if(s.ui)return s.ui;
    if(!uiSheet){uiSheet=new CSSStyleSheet;uiSheet.replaceSync(`:host{cursor:default}.top{all:initial;display:flex!important;position:relative;flex-direction:column;justify-content:flex-end;box-sizing:border-box;width:100%;height:100%;overflow:hidden;font:14px/20px sans-serif;color:#fff;user-select:none}.cues{pointer-events:none;text-align:center;padding:0 5% 8px;font-size:18px;line-height:1.3}.cues p{margin:0;white-space:pre-line}.cues span{background:rgba(0,0,0,.75);padding:1px 6px;box-decoration-break:clone}
.bar{display:flex;align-items:center;gap:4px;padding:18px 8px 6px;background:linear-gradient(transparent,rgba(0,0,0,.7))}.bar.off{opacity:0}.bar.none,.big.none{display:none}.sound .bar{background:#f1f3f4;color:#202124;border-radius:27px;padding:0 10px;height:100%}button{all:unset;display:block;flex:none;width:32px;height:32px;border-radius:16px;cursor:pointer}button:hover{background:rgba(128,128,128,.35)}button:focus-visible{outline:2px solid #6cf}svg{display:block;width:24px;height:24px;margin:4px;fill:currentColor;pointer-events:none}
.line{flex:1;min-width:30px;height:24px;position:relative;cursor:pointer}.line i{position:absolute;left:0;top:10px;height:4px;border-radius:2px;background:rgba(160,160,160,.5);pointer-events:none}.line i.all{width:100%}.line i.at{background:currentColor}.line b{position:absolute;top:6px;width:12px;height:12px;margin-left:-6px;border-radius:6px;background:currentColor;pointer-events:none}.time{white-space:nowrap;padding:0 4px;font-size:13px}.volume{flex:0 0 52px}.big{position:absolute;left:50%;top:50%;margin:-32px 0 0 -32px;width:64px;height:64px;border-radius:32px;background:rgba(0,0,0,.55)}.big svg{width:40px;height:40px;margin:12px}`)}
    const root=N.attachShadow(e);closedShadows.add(root);root.adoptedStyleSheets=[uiSheet];
    const el=(c,t='div',...k)=>{const x=D.createElement(t);x.className=c;x.append(...k);return x},svg=n=>{const g=D.createElementNS('http://www.w3.org/2000/svg','svg'),p=D.createElementNS('http://www.w3.org/2000/svg','path');g.setAttribute('viewBox','0 0 24 24');p.setAttribute('d',icons[n]);g.append(p);return g},button=(n,c,fn)=>{const b=el(c,'button',svg(n));b.type='button';b._icon=n;b.addEventListener('click',x=>{x.stopPropagation();fn()});return b},icon=(b,n)=>{if(b._icon!==n){b._icon=n;b.firstChild.firstChild.setAttribute('d',icons[n])}};
    const toggle=()=>{N.activate();s.paused?e.play().catch(noop):e.pause()};
    const line=(c,set)=>{const at=el('at','i'),knob=el('','b'),got=el('got','i'),l=el('line '+c,'div',el('all','i'),got,at,knob);let held=false;const move=x=>{const r=l.getBoundingClientRect();set(Math.max(0,Math.min(1,(x.clientX-r.left)/r.width)))};
        l.addEventListener('pointerdown',x=>{if(x.button)return;held=true;l.setPointerCapture(x.pointerId);move(x)});l.addEventListener('pointermove',x=>{if(held)move(x)});for(const t of ['pointerup','pointercancel'])l.addEventListener(t,()=>held=false);return {l,show(a,b=0){at.style.width=knob.style.left=a*100+'%';got.style.width=b*100+'%'}}};
    const play=button('play','play',toggle),mute=button('loud','mute',()=>e.muted=!e.muted),full=button('full','full',()=>{D.fullscreenElement===e?D.exitFullscreen():e.requestFullscreen()}),big=button('play','big',toggle),time=el('time'),seek=line('seek',k=>{if(s.duration>0&&s.duration<Infinity)e.currentTime=k*s.duration}),loud=line('volume',k=>{e.muted=false;e.volume=k});
    const bar=el('bar','div',play,time,seek.l,mute,loud.l),cues=el('cues'),sounds=e.localName==='audio',top=el(sounds?'top sound':'top','div',cues,bar);if(!sounds){bar.append(full);top.append(big)}root.append(top);
    bar.addEventListener('click',x=>x.stopPropagation());for(const t of ['pointerdown','mousedown','dblclick','mouseup','pointerup'])bar.addEventListener(t,x=>x.stopPropagation());
    if(!sounds){e.addEventListener('click',x=>{if(e.controls&&!x.defaultPrevented)toggle()});e.addEventListener('dblclick',()=>{if(e.controls)D.fullscreenElement===e?D.exitFullscreen():e.requestFullscreen()})}
    let hides=0;const wake=()=>{bar.classList.remove('off');clearTimeout(hides);hides=setTimeout(()=>{if(!s.paused&&!sounds)bar.classList.add('off')},2500)};e.addEventListener('pointermove',wake);e.addEventListener('pointerleave',()=>{if(!s.paused&&!sounds)bar.classList.add('off')});
    top.addEventListener('keydown',x=>{const k={ArrowLeft:-5,ArrowRight:5}[x.key];if(k){e.currentTime+=k;x.preventDefault()}});
    return s.ui={cues,wake,show(){
        const on=e.controls;bar.classList.toggle('none',!on);big.classList.toggle('none',!on||!s.paused||s.time>0||sounds);if(!on)return;if(s.paused)bar.classList.remove('off');
        icon(play,s.ended?'again':s.paused?'play':'pause');icon(mute,s.muted||!s.volume?'quiet':'loud');const t=s.time,d=s.duration,a=s.open?N.mediaRanges(e,-1):[],r=a.find(r=>t>=r[0]-.1&&t<=r[1]+.1);const text=s.error?'—':`${clock(t)} / ${d===Infinity?'live':clock(d)}`;if(time.textContent!==text)time.textContent=text;seek.show(d>0&&d<Infinity?t/d:0,d>0&&d<Infinity&&r?r[1]/d:0);loud.show(s.muted?0:s.volume);
    }};
}
const mediaShow=e=>{const s=medias.get(e);if(s?.ui||e.controls&&e.isConnected)mediaUi(e).show()};
expose({HTMLMediaElement,TimeRanges,MediaError,MediaSource,SourceBuffer,SourceBufferList,TextTrack,TextTrackList,TextTrackCue,TextTrackCueList,VTTCue,HTMLAudioElement:kinds.HTMLAudioElement,HTMLVideoElement:kinds.HTMLVideoElement,HTMLTrackElement:kinds.HTMLTrackElement});
class MediaMetadata{constructor(o={}){for(const k of ['title','artist','album'])this[k]=str(o[k]??'');this.artwork=Object.freeze([...o.artwork??[]].map(a=>({src:N.resolve(null,str(a.src))??'',sizes:str(a.sizes??''),type:str(a.type??'')})))}}
class MediaSession{constructor(){if(!open_)illegal();open_=false;this.metadata=null;this.playbackState='none'}setActionHandler(a,f){str(a);if(f!==null&&typeof f!=='function')throw new TypeError('The handler is not a function')}setPositionState(){}setMicrophoneActive(){}setCameraActive(){}}
// What plays at all plays smoothly enough on the computers of today; nothing is decoded by the graphics card.
class MediaCapabilities{constructor(){if(!open_)illegal();open_=false}async decodingInfo(o){const a=[o?.video,o?.audio].filter(Boolean);if(!a.length||!/^(file|media-source|webrtc)$/.test(o.type))throw new TypeError('The configuration is not valid');const ok=o.type!=='webrtc'&&a.every(x=>N.mediaCan(str(x.contentType))>0);return {supported:ok,smooth:ok&&!(o.video?.width*o.video?.height>1920*1088),powerEfficient:false,keySystemAccess:null,configuration:o}}async encodingInfo(o){return {supported:false,smooth:false,powerEfficient:false,configuration:o}}}
open_=true;const mediaSession=new MediaSession;open_=true;const mediaCapabilities=new MediaCapabilities;expose({MediaMetadata,MediaSession,MediaCapabilities});
const Audio_=function(src){const e=D.createElement('audio');e.preload='auto';if(src!==undefined)e.src=src;return e};defineProperty(Audio_,'name',{value:'Audio'});Audio_.prototype=kinds.HTMLAudioElement.prototype;defineProperty(G,'Audio',{value:Audio_,writable:true,configurable:true});
