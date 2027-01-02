/* The player of a <video> or <audio> for scripts. What the elements do is in
 * js/media.js. Interface: core.h. */
#include "core.h"
#include <math.h>
#include <stdlib.h>
#include <string.h>

#define FN(name) static WEB_FN(name)
#define PLAYER web_node_t *e=web_node_of(ARG(0));web_extra_t *x=web_extra_of(e);const web_media_api_t *api=NULL;web_media_t *m=x&&x->video?web_video_player(x->video,&api):NULL
#define PUT(v) JS_SetPropertyUint32(c,r,i++,(v))
FN(can){const web_media_api_t *api=web_media_player();const char *t=JS_ToCString(c,ARG(0));if(!t)return JS_EXCEPTION;int k=api?api->can_play(t):0;JS_FreeCString(c,t);return JS_NewInt32(c,k);}
FN(open_){
    WEB_SCRIPT(c);web_node_t *e=web_node_of(ARG(0));if(!e||p->closing)return JS_FALSE;
    char *u=JS_IsNull(ARG(1))?NULL:web_js_dup(c,ARG(1));if(!u&&!JS_IsNull(ARG(1)))return JS_EXCEPTION;
    web_video_t *v=web_video_open(p,e,u,(int)web_num(c,ARG(2),-1));free(u);return JS_NewBool(c,v!=NULL);
}
FN(close_){web_node_t *e=web_node_of(ARG(0));if(e)web_video_close(e);return JS_UNDEFINED;}
FN(state){
    PLAYER;if(!m)return JS_NULL;
    web_media_state_t s;api->state(m,&s);JSValue r=JS_NewArray(c);uint32_t i=0;
    PUT(JS_NewFloat64(c,s.time));PUT(JS_NewFloat64(c,s.duration));PUT(JS_NewInt32(c,s.width));PUT(JS_NewInt32(c,s.height));PUT(JS_NewInt32(c,s.ready));PUT(JS_NewBool(c,s.ended));PUT(JS_NewBool(c,s.has_video));PUT(JS_NewBool(c,s.has_audio));
    PUT(JS_NewInt32(c,s.error));PUT(JS_NewString(c,s.message));PUT(JS_NewInt64(c,s.pictures));PUT(JS_NewInt64(c,s.dropped));PUT(JS_NewBool(c,s.seeking));return r;
}
FN(act){
    PLAYER;int op=(int)web_num(c,ARG(1),-1);double v=web_num(c,ARG(2),0);
    if(op==6){WEB_SCRIPT(c);if(!x&&e)x=web_extra(e);if(x&&x->poster!=(v!=0)){x->poster=v!=0;web_page_dirty(p,WEB_DIRTY_BOXES|WEB_DIRTY_PAINT);}return JS_UNDEFINED;}
    if(!m)return JS_UNDEFINED;
    if(JS_IsNumber(ARG(2)))JS_ToFloat64(c,&v,ARG(2)); /* infinity too */
    switch(op){
    case 0:api->play(m,v!=0);break;
    case 1:api->seek(m,v);break;
    case 2:api->rate(m,v);break;
    case 3:api->volume(m,v);break;
    case 4:api->duration(m,v);break;
    case 5:api->finish(m,v!=0);break;
    default:break;
    }
    return JS_UNDEFINED;
}
FN(ranges){
    PLAYER;JSValue r=JS_NewArray(c);if(!m)return r;
    web_media_range_t v[64];int k=api->buffered(m,(int)web_num(c,ARG(1),-1),v,64);
    for(int i=0;i<k;i++){JSValue q=JS_NewArray(c);JS_SetPropertyUint32(c,q,0,JS_NewFloat64(c,v[i].from));JS_SetPropertyUint32(c,q,1,JS_NewFloat64(c,v[i].to));JS_SetPropertyUint32(c,r,(uint32_t)i,q);}
    return r;
}
FN(loading){web_extra_t *x=web_extra_of(web_node_of(ARG(0)));return JS_NewBool(c,x&&x->video&&web_video_loading(x->video));}
FN(add){PLAYER;if(!m)return JS_NewInt32(c,-1);const char *t=JS_ToCString(c,ARG(1));if(!t)return JS_EXCEPTION;int k=api->add(m,t);JS_FreeCString(c,t);return JS_NewInt32(c,k);}
FN(part){
    PLAYER;int i=(int)web_num(c,ARG(1),-1);if(!m||i<0)return JS_UNDEFINED;
    double v[3]={0,0,0};for(int k=0;k<3&&k+3<n;k++)if(JS_IsNumber(a[k+3]))JS_ToFloat64(c,&v[k],a[k+3]);
    switch((int)web_num(c,ARG(2),-1)){
    case 0:{size_t k;uint8_t *b=web_bytes(c,ARG(3),&k);size_t at=(size_t)v[1],want=(size_t)v[2];if(!b)return JS_TRUE;if(at>k)at=k;if(want>k-at)want=k-at;return JS_NewBool(c,api->append(m,i,b+at,want)==0);}
    case 1:return JS_NewInt32(c,api->busy(m,i));
    case 2:api->abort(m,i);break;
    case 3:api->remove(m,i,v[0],v[1]);break;
    case 4:api->window(m,i,v[0],v[1],v[2],JS_ToBool(c,ARG(6)));break;
    case 5:return JS_NewFloat64(c,api->offset(m,i));
    case 6:api->drop(m,i);break;
    default:break;
    }
    return JS_UNDEFINED;
}
FN(activate){WEB_SCRIPT(c);p->activated=1;return JS_UNDEFINED;}
static const JSCFunctionListEntry list[]={JS_CFUNC_DEF("mediaCan",1,can),JS_CFUNC_DEF("mediaOpen",3,open_),JS_CFUNC_DEF("mediaClose",1,close_),JS_CFUNC_DEF("mediaState",1,state),JS_CFUNC_DEF("mediaDo",3,act),JS_CFUNC_DEF("mediaRanges",2,ranges),JS_CFUNC_DEF("mediaLoading",1,loading),JS_CFUNC_DEF("mediaAdd",2,add),JS_CFUNC_DEF("mediaPart",7,part),JS_CFUNC_DEF("activate",0,activate)};
void web_add_media(JSContext *c,JSValue o){WEB_LIST(c,o,list);}
