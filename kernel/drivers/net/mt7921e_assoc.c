#include <types.h>
#include <shared/string.h>
#include <drivers/net/mt7921e_assoc.h>
#define FC_AUTH 0x00b0U
#define FC_ASSOC_REQ 0x0000U
#define FC_ASSOC_RESP 0x0010U
#define FC_TYPE_SUBTYPE_MASK 0x00fcU
#define FC_DS_PROTECTED 0x4300U
#define HDR_LEN 24U
static uint16_t rd16(const uint8_t *p){return (uint16_t)p[0]|((uint16_t)p[1]<<8);}
static void wr16(uint8_t *p,uint16_t v){p[0]=(uint8_t)v;p[1]=(uint8_t)(v>>8);}
static int addresses_ok(const uint8_t *d,const uint8_t *s,const uint8_t *b){
 return d&&s&&b&&!(s[0]&1U)&&!(b[0]&1U);
}
static void header(uint8_t *p,uint16_t fc,const uint8_t *d,const uint8_t *s,
                   const uint8_t *b,uint16_t seq){
 memset(p,0,HDR_LEN);wr16(p,fc);memcpy(p+4,d,6);memcpy(p+10,s,6);
 memcpy(p+16,b,6);wr16(p+22,(uint16_t)((seq&0x0fffU)<<4));
}
int mt7921e_auth_build_request(void *frame,size_t cap,
 const uint8_t dst[6],const uint8_t src[6],const uint8_t bssid[6],
 uint16_t seq){
 if(!frame||cap<30U||!addresses_ok(dst,src,bssid))return -1;
 uint8_t *p=frame;header(p,FC_AUTH,dst,src,bssid,seq);
 wr16(p+24,0U);wr16(p+26,1U);wr16(p+28,0U);return 30;
}
static const uint8_t rsn[22]={48,20,1,0,0,15,172,4,1,0,0,15,172,4,
                               1,0,0,15,172,2,0,0};
int mt7921e_assoc_build_request(void *frame,size_t cap,
 const uint8_t dst[6],const uint8_t src[6],const uint8_t bssid[6],
 uint16_t seq,const void *ssid,
 size_t ssid_len,const uint8_t *rates,size_t rates_len,uint16_t capability,
 uint16_t listen){
 if(!frame||!ssid||!ssid_len||ssid_len>32U||!rates||!rates_len||
    rates_len>MT7921E_ASSOC_MAX_RATES||!addresses_ok(dst,src,bssid))return -1;
 size_t supported=rates_len>8U?8U:rates_len;
 size_t extended=rates_len-supported;
 size_t total=HDR_LEN+4U+2U+ssid_len+2U+supported+
              (extended?2U+extended:0U)+sizeof(rsn);
 if(total>cap)return -1;
 uint8_t *p=frame;header(p,FC_ASSOC_REQ,dst,src,bssid,seq);
 wr16(p+24,capability);wr16(p+26,listen);size_t o=28;
 p[o++]=0;p[o++]=(uint8_t)ssid_len;memcpy(p+o,ssid,ssid_len);o+=ssid_len;
 p[o++]=1;p[o++]=(uint8_t)supported;memcpy(p+o,rates,supported);o+=supported;
 if(extended){p[o++]=50;p[o++]=(uint8_t)extended;
  memcpy(p+o,rates+supported,extended);o+=extended;}
 memcpy(p+o,rsn,sizeof(rsn));o+=sizeof(rsn);return (int)o;
}
static int response_header(const uint8_t *p,size_t len,uint16_t subtype,
 const uint8_t *local,const uint8_t *bssid){
 if(!p||!local||!bssid||len<HDR_LEN||(local[0]&1U)||(bssid[0]&1U))return -1;
 uint16_t fc=rd16(p);
 if((fc&FC_TYPE_SUBTYPE_MASK)!=subtype||(fc&FC_DS_PROTECTED)||
    memcmp(p+4,local,6)||memcmp(p+10,bssid,6)||
    memcmp(p+16,bssid,6))return -1;
 return 0;
}
int mt7921e_auth_parse_response(const void *frame,size_t len,
 const uint8_t local[6],const uint8_t bssid[6],uint16_t *status){
 if(!frame||!status||len<30U)return -1;
 const uint8_t *p=frame;
 if(response_header(p,len,FC_AUTH,local,bssid)<0||rd16(p+24)!=0U||
    rd16(p+26)!=2U)return -1;
 *status=rd16(p+28);return 0;
}
static int suite_is(const uint8_t *p, uint8_t type) {
    static const uint8_t oui[3] = {0x00,0x0f,0xac};
    return p[0]==oui[0] && p[1]==oui[1] && p[2]==oui[2] &&
           p[3]==type;
}

/* Validate RSN version, CCMP group/pairwise cipher and PSK AKM suites. */
static int rsn_valid(const uint8_t *p, size_t n) {
    if(n < 18U || rd16(p) != 1U || !suite_is(p+2,4U))
        return 0;
    size_t off=6U;
    uint16_t pairwise=rd16(p+off); off+=2U;
    if(pairwise==0U || (size_t)pairwise>(n-off)/4U)
        return 0;
    int ccmp=0;
    for(uint16_t i=0;i<pairwise;i++,off+=4U)
        if(suite_is(p+off,4U)) ccmp=1;
    if(!ccmp || n-off<2U) return 0;
    uint16_t akms=rd16(p+off); off+=2U;
    if(akms==0U || (size_t)akms>(n-off)/4U) return 0;
    int psk=0;
    for(uint16_t i=0;i<akms;i++,off+=4U)
        if(suite_is(p+off,2U)) psk=1;
    if(!psk) return 0;
    /* Optional capabilities, PMKID list and group-management cipher. */
    if(off==n) return 1;
    if(n-off<2U) return 0;
    off+=2U;
    if(off==n) return 1;
    if(n-off<2U) return 0;
    uint16_t pmkids=rd16(p+off); off+=2U;
    if((size_t)pmkids>(n-off)/16U) return 0;
    off+=(size_t)pmkids*16U;
    if(off==n) return 1;
    if(n-off!=4U) return 0;
    return 1;
}

int mt7921e_assoc_parse_response(const void *frame,size_t len,
 const uint8_t local[6],const uint8_t bssid[6],int require_wpa2,
 mt7921e_assoc_response_t *out){
 if(!frame||!out||(require_wpa2!=0&&require_wpa2!=1)||len<30U)return -1;
 const uint8_t *p=frame;if(response_header(p,len,FC_ASSOC_RESP,local,bssid)<0)
 return -1;
 mt7921e_assoc_response_t r;memset(&r,0,sizeof(r));
 r.capability=rd16(p+24);r.status_code=rd16(p+26);
 r.association_id=(uint16_t)(rd16(p+28)&0x3fffU);
 size_t o=30;
 while(o<len){if(len-o<2U)return -1;uint8_t id=p[o++],n=p[o++];
  if((size_t)n>len-o)return -1;
  if(id==48U){if(r.has_rsn||!rsn_valid(p+o,n))return -1;
   r.has_rsn=1;}
  o+=n;
 }
 if(r.status_code==0U&&(!r.association_id||r.association_id>2007U))return -1;
 if(r.status_code==0U&&require_wpa2&&!r.has_rsn)return -1;
 *out=r;return 0;
}
