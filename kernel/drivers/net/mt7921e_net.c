#include <drivers/net/mt7921e_net.h>
#include <shared/string.h>

#define FC_TYPE_MASK       0x000cU
#define FC_SUBTYPE_MASK    0x00f0U
#define FC_TO_DS           0x0100U
#define FC_FROM_DS         0x0200U
#define FC_MORE_FRAG       0x0400U
#define FC_PROTECTED       0x4000U
#define FC_ORDER           0x8000U
#define FC_DATA            0x0008U
#define FC_QOS_DATA        0x0088U

static uint16_t get_le16(const uint8_t *p) {
    return (uint16_t)p[0] | ((uint16_t)p[1] << 8);
}

static void put_le16(uint8_t *p, uint16_t v) {
    p[0]=(uint8_t)v;
    p[1]=(uint8_t)(v>>8);
}

int mt7921e_net_ethernet_to_mpdu_mode(
    const void *ethernet, size_t ethernet_length,
    const uint8_t bssid[6], const uint8_t station[6],
    uint8_t qos, uint16_t sequence, int protected_frame,
    void *mpdu, size_t mpdu_capacity, size_t *mpdu_length) {
    static const uint8_t snap_prefix[6]={0xaa,0xaa,0x03,0x00,0x00,0x00};
    if(mpdu_length) *mpdu_length=0;
    if(!ethernet || !bssid || !station || !mpdu || !mpdu_length ||
       (qos>1U) || (protected_frame!=0 && protected_frame!=1) || sequence>0x0fffU ||
       ethernet_length<MT7921E_NET_ETH_HEADER_SIZE ||
       ethernet_length>MT7921E_NET_ETH_HEADER_SIZE+1500U)
        return -1;

    const uint8_t *eth=(const uint8_t*)ethernet;
    if(memcmp(eth+6U,station,6U)!=0)
        return -1;

    size_t hdr_len=qos?26U:24U;
    size_t payload_len=ethernet_length-MT7921E_NET_ETH_HEADER_SIZE;
    size_t total=hdr_len+MT7921E_NET_SNAP_SIZE+payload_len;
    if(total>mpdu_capacity)
        return -1;

    uint8_t *out=(uint8_t*)mpdu;
    memset(out,0,hdr_len);
    put_le16(out,(qos?FC_QOS_DATA:FC_DATA)|FC_TO_DS|
                 (protected_frame?FC_PROTECTED:0U));
    memcpy(out+4U,bssid,6U);
    memcpy(out+10U,station,6U);
    memcpy(out+16U,eth,6U);
    put_le16(out+22U,(uint16_t)(sequence<<4));
    if(qos)
        put_le16(out+24U,0U);

    memcpy(out+hdr_len,snap_prefix,sizeof(snap_prefix));
    memcpy(out+hdr_len+6U,eth+12U,2U);
    if(payload_len)
        memcpy(out+hdr_len+MT7921E_NET_SNAP_SIZE,
               eth+MT7921E_NET_ETH_HEADER_SIZE,payload_len);
    *mpdu_length=total;
    return 0;
}

int mt7921e_net_ethernet_to_mpdu(
    const void *ethernet, size_t ethernet_length,
    const uint8_t bssid[6], const uint8_t station[6],
    uint8_t qos, uint16_t sequence, void *mpdu, size_t mpdu_capacity, size_t *mpdu_length) {
    return mt7921e_net_ethernet_to_mpdu_mode(ethernet,ethernet_length,bssid,station,
        qos,sequence,1,mpdu,mpdu_capacity,mpdu_length);
}

int mt7921e_net_mpdu_to_ethernet(
    const void *mpdu, size_t mpdu_length,
    const uint8_t bssid[6], const uint8_t station[6],
    void *ethernet, size_t ethernet_capacity, size_t *ethernet_length) {
    static const uint8_t snap_prefix[6]={0xaa,0xaa,0x03,0x00,0x00,0x00};
    if(ethernet_length) *ethernet_length=0;
    if(!mpdu || !bssid || !station || !ethernet || !ethernet_length ||
       mpdu_length<24U)
        return -1;

    const uint8_t *frame=(const uint8_t*)mpdu;
    uint16_t fc=get_le16(frame);
    uint8_t subtype=(uint8_t)((fc&FC_SUBTYPE_MASK)>>4);
    if((fc&FC_TYPE_MASK)!=FC_DATA ||
       (fc&(FC_TO_DS|FC_FROM_DS))!=FC_FROM_DS ||
       (fc&FC_PROTECTED)!=0U || (fc&FC_MORE_FRAG)!=0U ||
       (subtype!=0U && subtype!=8U))
        return -1;

    size_t hdr_len=24U;
    if(subtype==8U) {
        hdr_len+=2U;
        if(mpdu_length<hdr_len || (frame[24U]&0x80U)!=0U)
            return -1; /* A-MSDU Present (QoS Control bit 7): not implemented. */
        if(fc&FC_ORDER)
            hdr_len+=4U; /* HT Control */
    }
    if(mpdu_length<hdr_len+MT7921E_NET_SNAP_SIZE ||
       get_le16(frame+22U)&0x000fU ||
       memcmp(frame+10U,bssid,6U)!=0)
        return -1;

    int group=(frame[4U]&1U)!=0U;
    if(!group && memcmp(frame+4U,station,6U)!=0)
        return -1;

    const uint8_t *llc=frame+hdr_len;
    if(memcmp(llc,snap_prefix,sizeof(snap_prefix))!=0)
        return -1;

    size_t payload_len=mpdu_length-hdr_len-MT7921E_NET_SNAP_SIZE;
    size_t total=MT7921E_NET_ETH_HEADER_SIZE+payload_len;
    if(total>ethernet_capacity || total>MT7921E_NET_ETH_HEADER_SIZE+1500U)
        return -1;

    uint8_t *eth=(uint8_t*)ethernet;
    memcpy(eth,frame+4U,6U);
    memcpy(eth+6U,frame+16U,6U);
    memcpy(eth+12U,llc+6U,2U);
    if(payload_len)
        memcpy(eth+MT7921E_NET_ETH_HEADER_SIZE,
               llc+MT7921E_NET_SNAP_SIZE,payload_len);
    *ethernet_length=total;
    return 0;
}

/* Only intact A-MSDU bodies are accepted here. Split DMA indications are
 * rejected before replay checking; they require a different reassembly path.
 * Enforce infrastructure destination and reject the RFC1042 injection pattern. */
int mt7921e_net_amsdu_next(const void *mpdu,size_t length,size_t *offset,
                           const uint8_t station[6],void *ethernet,size_t capacity,
                           size_t *ethernet_length) {
    static const uint8_t snap[]={0xaa,0xaa,0x03,0,0,0};
    if(!mpdu||!offset||!station||!ethernet_length||*offset>length)return -1;
    *ethernet_length=0;
    if(*offset==length)return 0;
    const uint8_t *p=(const uint8_t*)mpdu+*offset;
    size_t remaining=length-*offset;
    if(remaining<22U || !memcmp(p,snap,6U) ||
       (!(p[0]&1U)&&memcmp(p,station,6U)) || (p[6]&1U))return -1;
    size_t msdu=((size_t)p[12]<<8)|p[13];
    if(msdu<8U||msdu>1508U||msdu>remaining-14U||
       memcmp(p+14U,snap,6U))return -1;
    unsigned proto=((unsigned)p[20]<<8)|p[21];
    /* No EAPOL inside an aggregate; the controlled-port path is separate. */
    if(proto<0x0600U||proto==0x888eU)return -1;
    size_t total=14U+msdu,eth_len=total-8U;
    size_t advance=total;
    if(total!=remaining){
        advance=(total+3U)&~(size_t)3U;
        if(advance>=remaining||remaining-advance<22U)return -1;
    }
    if(ethernet){
        if(capacity<eth_len)return -1;
        uint8_t *out=ethernet;
        memcpy(out,p,12U);memcpy(out+12U,p+20U,msdu-6U);
    }
    *ethernet_length=eth_len;*offset+=advance;return 1;
}
int mt7921e_net_amsdu_begin(const void *mpdu,size_t length,const uint8_t bssid[6],
                            const uint8_t station[6],size_t *offset) {
    if(!mpdu||!bssid||!station||!offset||length<26U)return -1;
    const uint8_t *p=mpdu;
    uint16_t fc=get_le16(p);
    if((fc&(FC_TYPE_MASK|FC_SUBTYPE_MASK|FC_TO_DS|FC_FROM_DS|FC_PROTECTED|FC_MORE_FRAG))!=
       (FC_QOS_DATA|FC_FROM_DS) || !(p[24]&0x80U) ||
       (get_le16(p+22U)&15U) || memcmp(p+4U,station,6U) ||
       memcmp(p+10U,bssid,6U))return -1;
    size_t start=(fc&FC_ORDER)?30U:26U;
    if(length<=start||length-start>3839U)return -1;
    size_t pos=start,eth_len=0;
    int count=0,rc;
    while((rc=mt7921e_net_amsdu_next(mpdu,length,&pos,station,NULL,0,&eth_len))>0)
        count++;
    if(rc<0||!count)return -1;
    *offset=start;return count;
}
