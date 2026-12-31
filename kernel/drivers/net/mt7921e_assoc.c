#include <types.h>
#include <shared/string.h>
#include <drivers/net/mt7921e_assoc.h>
#define FC_AUTH 0x00b0U
#define FC_ASSOC_REQ 0x0000U
#define FC_ASSOC_RESP 0x0010U
#define FC_PROBE_REQ 0x0040U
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
/*
 * Station RSNE: CCMP group + pairwise, PSK AKM. Message 2 must carry exactly
 * this element; the AP compares it with the association request.
 */
const uint8_t mt7921e_assoc_rsn_ie[MT7921E_ASSOC_RSN_IE_SIZE]={
    48,20,1,0,0,15,172,4,1,0,0,15,172,4,1,0,0,15,172,2,0,0};
#define rsn mt7921e_assoc_rsn_ie

int mt7921e_ht_parse_ie(mt7921e_ht_info_t *ht,uint8_t id,const uint8_t *p,size_t n) {
 if(!ht||!p)return -1;
 if(id==45U){
  if(n!=26U)return -1;
  ht->capability=rd16(p);ht->ampdu=p[2]&31U;
  memcpy(ht->mcs,p+3,10U);ht->present=1U;
 }else if(id==61U){
  if(n!=22U)return -1;
  ht->primary_channel=p[0];ht->operation=p[1];
 }else return 0;
 return 1;
}
int mt7921e_ht_local_cap(uint8_t out[26],uint8_t streams,int rx_ldpc,int wide){
 if(!out||!streams||streams>2U)return -1;
 memset(out,0,26U);
 /* SMPS disabled, short GI, 3839-byte A-MSDU, no optional TX STBC. */
 uint16_t cap=0x000cU|MT7921E_HT_CAP_SGI20;
 if(rx_ldpc)cap|=MT7921E_HT_CAP_LDPC;
 if(wide)cap|=MT7921E_HT_CAP_40MHZ|MT7921E_HT_CAP_SGI40;
 wr16(out,cap);
 /* 8 KiB A-MPDU limit and 8 us minimum spacing; no BA session by default. */
 out[2]=6U<<2;
 for(uint8_t i=0;i<streams;i++)out[3U+i]=0xffU;
 out[15]=1U; /* TX MCS set defined, identical to RX. */
 return 0;
}
int mt7921e_ht_negotiate(mt7921e_ht_info_t *out,const mt7921e_ht_info_t *peer,
                         uint8_t streams,int tx_ldpc,int wide){
 if(!out||!peer||!peer->present||!streams||streams>2U)return -1;
 mt7921e_ht_info_t result=*peer;
 if((peer->capability&0x000cU)==0U)streams=1U; /* static SMPS */
 for(unsigned i=streams;i<10U;i++)result.mcs[i]=0U;
 if(!result.mcs[0])return -1;
 result.capability&=0x000cU|MT7921E_HT_CAP_SGI20|MT7921E_HT_CAP_SGI40|
                    MT7921E_HT_CAP_40MHZ|MT7921E_HT_CAP_LDPC;
 if(!tx_ldpc)result.capability&=(uint16_t)~MT7921E_HT_CAP_LDPC;
 if(!wide)result.capability&=(uint16_t)~(MT7921E_HT_CAP_40MHZ|MT7921E_HT_CAP_SGI40);
 *out=result;return 0;
}
int mt7921e_assoc_build_request_ht(void *frame,size_t cap,
 const uint8_t dst[6],const uint8_t src[6],const uint8_t bssid[6],
 uint16_t seq,const void *ssid,
 size_t ssid_len,const uint8_t *rates,size_t rates_len,uint16_t capability,
 uint16_t listen,uint8_t qos,const uint8_t *ht_cap){
 if(qos>1U||(ht_cap&&!qos)||!frame||!ssid||!ssid_len||ssid_len>32U||!rates||!rates_len||
    rates_len>MT7921E_ASSOC_MAX_RATES||!addresses_ok(dst,src,bssid))return -1;
 size_t supported=rates_len>8U?8U:rates_len;
 size_t extended=rates_len-supported;
 size_t total=HDR_LEN+4U+2U+ssid_len+2U+supported+
              (extended?2U+extended:0U)+((capability&0x0010U)?sizeof(rsn):0U)+(qos?9U:0U)+(ht_cap?28U:0U);
 if(total>cap)return -1;
 uint8_t *p=frame;header(p,FC_ASSOC_REQ,dst,src,bssid,seq);
 wr16(p+24,capability);wr16(p+26,listen);size_t o=28;
 p[o++]=0;p[o++]=(uint8_t)ssid_len;memcpy(p+o,ssid,ssid_len);o+=ssid_len;
 p[o++]=1;p[o++]=(uint8_t)supported;memcpy(p+o,rates,supported);o+=supported;
 if(extended){p[o++]=50;p[o++]=(uint8_t)extended;
  memcpy(p+o,rates+supported,extended);o+=extended;}
 if(capability&0x0010U){memcpy(p+o,rsn,sizeof(rsn));o+=sizeof(rsn);}
 /* WMM Information IE: station supports QoS; no U-APSD requested. */
 if(qos){static const uint8_t wmm[]={221,7,0x00,0x50,0xf2,2,0,1,0};
  memcpy(p+o,wmm,sizeof(wmm));o+=sizeof(wmm);}
 if(ht_cap){p[o++]=45U;p[o++]=26U;memcpy(p+o,ht_cap,26U);o+=26U;}
 return (int)o;
}
int mt7921e_assoc_build_request_qos(void *frame,size_t cap,
 const uint8_t dst[6],const uint8_t src[6],const uint8_t bssid[6],
 uint16_t seq,const void *ssid,size_t ssid_len,const uint8_t *rates,
 size_t rates_len,uint16_t capability,uint16_t listen,uint8_t qos){
 return mt7921e_assoc_build_request_ht(frame,cap,dst,src,bssid,seq,ssid,
    ssid_len,rates,rates_len,capability,listen,qos,NULL);
}
int mt7921e_assoc_build_request(void *frame,size_t cap,
 const uint8_t dst[6],const uint8_t src[6],const uint8_t bssid[6],
 uint16_t seq,const void *ssid,size_t ssid_len,const uint8_t *rates,
 size_t rates_len,uint16_t capability,uint16_t listen){
 return mt7921e_assoc_build_request_qos(frame,cap,dst,src,bssid,seq,ssid,
    ssid_len,rates,rates_len,capability,listen,0U);
}
/* Directed at the one access point: it answers with a unicast probe response. */
int mt7921e_probe_build_request(void *frame, size_t cap,
                                const uint8_t src[6], const uint8_t bssid[6],
                                uint16_t seq, const void *ssid, size_t ssid_len,
                                const uint8_t *rates, size_t rates_len) {
    if(!frame || !ssid || !ssid_len || ssid_len > 32U || !rates || !rates_len ||
       rates_len > MT7921E_ASSOC_MAX_RATES || !addresses_ok(bssid, src, bssid))
        return -1;
    size_t supported = rates_len > 8U ? 8U : rates_len;
    size_t extended = rates_len - supported;
    if(HDR_LEN + 2U + ssid_len + 2U + supported + (extended ? 2U + extended : 0U) > cap)
        return -1;
    uint8_t *p = frame;
    header(p, FC_PROBE_REQ, bssid, src, bssid, seq);
    size_t o = HDR_LEN;
    p[o++] = 0;
    p[o++] = (uint8_t)ssid_len;
    memcpy(p + o, ssid, ssid_len);
    o += ssid_len;
    p[o++] = 1;
    p[o++] = (uint8_t)supported;
    memcpy(p + o, rates, supported);
    o += supported;
    if(extended) {
        p[o++] = 50;
        p[o++] = (uint8_t)extended;
        memcpy(p + o, rates + supported, extended);
        o += extended;
    }
    return (int)o;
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
int mt7921e_rsn_supports_psk_ccmp(const uint8_t *p, size_t n) {
    if(!p || n < 18U || rd16(p) != 1U || !suite_is(p+2,4U))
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
    /* The station RSNE does not negotiate protected management frames.
     * Do not select APs that require PMF (MFPR, RSN capabilities bit 6). */
    if(off==n) return 1;
    if(n-off<2U || (rd16(p+off) & (1U << 6))) return 0;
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

int mt7921e_wmm_parse(const uint8_t *ie,size_t length,mt7921e_edca_ac_t out[4]) {
    static const uint8_t prefix[]={0,0x50,0xf2,2,1,1};
    if(!ie||!out||length!=24U||memcmp(ie,prefix,6U))return -1;
    mt7921e_edca_ac_t ac[4]={0};unsigned seen=0;
    for(unsigned i=0;i<4;i++) {
        const uint8_t *p=ie+8U+i*4U;
        unsigned idx=(p[0]>>5)&3U,min=p[1]&15U,max=p[1]>>4;
        if((seen&(1U<<idx))||min>max||(p[0]&15U)<2U)return -1;
        seen|=1U<<idx;
        ac[idx].aifsn=p[0]&15U;ac[idx].acm=!!(p[0]&16U);
        ac[idx].cw_min=(uint16_t)((1U<<min)-1U);
        ac[idx].cw_max=(uint16_t)((1U<<max)-1U);
        ac[idx].txop=rd16(p+2U);
    }
    memcpy(out,ac,sizeof(ac));return 0;
}

int mt7921e_assoc_parse_response(const void *frame, size_t len,
                                 const uint8_t local[6], const uint8_t bssid[6],
                                 mt7921e_assoc_response_t *out) {
    const uint8_t *p = frame;
    if(!out || len < 30U ||
       response_header(p, len, FC_ASSOC_RESP, local, bssid) < 0)
        return MT7921E_ASSOC_BAD_HEADER;

    mt7921e_assoc_response_t r = {0};
    r.capability = rd16(p + 24);
    r.status_code = rd16(p + 26);
    r.association_id = rd16(p + 28) & 0x3fffU;
    if(!r.status_code && (!r.association_id || r.association_id > 2007U))
        return MT7921E_ASSOC_BAD_AID;

    /* A WPA2 AP need not repeat its advertised RSN IE in the response.
     * Validate it when present. The join path checks the scanned BSS first. */
    size_t offset = 30U;
    while(offset < len) {
        if(len - offset < 2U)
            return MT7921E_ASSOC_TRUNCATED_IE;
        uint8_t id = p[offset++];
        uint8_t size = p[offset++];
        if(size > len - offset)
            return MT7921E_ASSOC_TRUNCATED_IE;
        if(id == 48U) {
            if(r.has_rsn || !mt7921e_rsn_supports_psk_ccmp(p + offset, size))
                return MT7921E_ASSOC_BAD_RSN;
            r.has_rsn = 1;
        }
        if(id==221U && mt7921e_wmm_parse(p+offset,size,r.edca)==0)
            r.qos = 1U; /* AP accepted WMM and returned all four ACs. */
        if(id==45U||id==61U)
            (void)mt7921e_ht_parse_ie(&r.ht,id,p+offset,size);
        offset += size;
    }
    *out = r;
    return 0;
}
