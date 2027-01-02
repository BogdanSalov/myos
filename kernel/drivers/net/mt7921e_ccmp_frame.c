#include <types.h>
#include <shared/string.h>
#include <drivers/net/mt7921e_ccmp.h>

static uint16_t ccmp_get_le16(const uint8_t *p) {
    return (uint16_t)p[0] | ((uint16_t)p[1] << 8);
}
static void ccmp_put_le16(uint8_t *p, uint16_t v) {
    p[0]=(uint8_t)v; p[1]=(uint8_t)(v>>8);
}

void mt7921e_ccmp_pn_init(mt7921e_ccmp_pn_state_t *state) {
    if(state) memset(state,0,sizeof(*state));
}
void mt7921e_ccmp_pn_start(mt7921e_ccmp_pn_state_t *state,uint64_t pn) {
    for(unsigned i=0;i<MT7921E_CCMP_TID_COUNT;i++) state->rx_pn[i]=pn;
}
int mt7921e_ccmp_pn_next(mt7921e_ccmp_pn_state_t *state,uint64_t *pn) {
    if(!state || !pn || state->tx_pn>=MT7921E_CCMP_PN_MAX) return -1;
    state->tx_pn++;
    *pn=state->tx_pn;
    return 0;
}
int mt7921e_ccmp_pn_accept(mt7921e_ccmp_pn_state_t *state,
                           uint8_t tid,uint64_t pn) {
    if(!state || tid>=MT7921E_CCMP_TID_COUNT || pn==0U ||
       pn>MT7921E_CCMP_PN_MAX || pn<=state->rx_pn[tid]) return -1;
    state->rx_pn[tid]=pn;
    return 0;
}
int mt7921e_ccmp_header_build(uint8_t h[8],uint64_t pn,uint8_t key_id) {
    if(!h || pn==0U || pn>MT7921E_CCMP_PN_MAX || key_id>3U) return -1;
    h[0]=(uint8_t)pn; h[1]=(uint8_t)(pn>>8); h[2]=0U;
    h[3]=(uint8_t)(0x20U | (key_id<<6));
    h[4]=(uint8_t)(pn>>16); h[5]=(uint8_t)(pn>>24);
    h[6]=(uint8_t)(pn>>32); h[7]=(uint8_t)(pn>>40);
    return 0;
}
int mt7921e_ccmp_header_parse(const uint8_t h[8],uint64_t *pn,uint8_t *key_id) {
    if(!h || !pn || !key_id || h[2]!=0U || (h[3]&0x20U)==0U ||
       (h[3]&0x1fU)!=0U) return -1;
    *pn=(uint64_t)h[0] | ((uint64_t)h[1]<<8) |
        ((uint64_t)h[4]<<16) | ((uint64_t)h[5]<<24) |
        ((uint64_t)h[6]<<32) | ((uint64_t)h[7]<<40);
    *key_id=(uint8_t)(h[3]>>6);
    return *pn==0U?-1:0;
}

int mt7921e_ccmp_frame_parameters(
    const void *frame,size_t length,uint64_t pn,uint8_t nonce[13],
    uint8_t aad[32],size_t *aad_length,uint8_t *tid) {
    if(!frame || !nonce || !aad || !aad_length || !tid || length<24U ||
       pn==0U || pn>MT7921E_CCMP_PN_MAX)
        return -1;
    const uint8_t *f=(const uint8_t*)frame;
    uint16_t fc=ccmp_get_le16(f);
    uint8_t type=(uint8_t)((fc>>2)&3U), subtype=(uint8_t)((fc>>4)&15U);
    if(type!=2U) return -1; /* Data frames only. */
    int to_ds=(fc&0x0100U)!=0U, from_ds=(fc&0x0200U)!=0U;
    int qos=(subtype&8U)!=0U;
    size_t header_length=24U+(to_ds&&from_ds?6U:0U)+(qos?2U:0U);
    if(qos && (fc&0x8000U)) header_length+=4U;
    if(length<header_length) return -1;
    uint8_t priority=0U;
    if(qos) {
        size_t qos_offset=24U+(to_ds&&from_ds?6U:0U);
        priority=(uint8_t)(ccmp_get_le16(f+qos_offset)&0x0fU);
    }
    *tid=qos?priority:MT7921E_CCMP_NON_QOS_TID;
    nonce[0]=priority;
    memcpy(nonce+1,f+10U,6U); /* Transmitter address (A2). */
    nonce[7]=(uint8_t)(pn>>40); nonce[8]=(uint8_t)(pn>>32);
    nonce[9]=(uint8_t)(pn>>24); nonce[10]=(uint8_t)(pn>>16);
    nonce[11]=(uint8_t)(pn>>8); nonce[12]=(uint8_t)pn;

    /* CCMP AAD masks mutable FC and sequence/QoS fields per 802.11. */
    size_t n=0;
    aad[n++]=(uint8_t)(f[0]&0x8fU);
    aad[n++]=(uint8_t)(f[1]&0xc7U);
    memcpy(aad+n,f+4U,18U); n+=18U; /* A1, A2, A3 */
    uint16_t seq=ccmp_get_le16(f+22U)&0x000fU;
    ccmp_put_le16(aad+n,seq); n+=2U;
    if(to_ds&&from_ds) { memcpy(aad+n,f+24U,6U); n+=6U; }
    if(qos) {
        ccmp_put_le16(aad+n,(uint16_t)(priority&0x0fU)); n+=2U;
    }
    if(n>32U) return -1;
    *aad_length=n;
    return 0;
}


static int ccmp_mac_header_length(const uint8_t *frame, size_t length,
                                  size_t *header_length) {
    if(!frame || !header_length || length<24U) return -1;
    uint16_t fc=ccmp_get_le16(frame);
    if(((fc>>2)&3U)!=2U) return -1;
    int to_ds=(fc&0x0100U)!=0U, from_ds=(fc&0x0200U)!=0U;
    uint8_t subtype=(uint8_t)((fc>>4)&15U);
    int qos=(subtype&8U)!=0U;
    size_t n=24U+(to_ds&&from_ds?6U:0U)+(qos?2U:0U);
    if(qos && (fc&0x8000U)) n+=4U; /* HT Control follows QoS Control. */
    if(length<n) return -1;
    *header_length=n;
    return 0;
}

int mt7921e_ccmp_protect_frame(
    const uint8_t key[MT7921E_CCMP128_KEY_SIZE], uint8_t key_id,
    mt7921e_ccmp_pn_state_t *pn_state,
    const void *frame, size_t frame_length,
    void *protected_frame, size_t protected_capacity,
    size_t *protected_length) {
    if(!key || !pn_state || !frame || !protected_frame ||
       !protected_length || key_id>3U) return -1;
    *protected_length=0U;
    size_t header_length=0U;
    if(ccmp_mac_header_length((const uint8_t*)frame,frame_length,
                              &header_length)<0 ||
       frame_length>protected_capacity ||
       protected_capacity-frame_length<MT7921E_CCMP_HEADER_SIZE+
                                             MT7921E_CCMP128_MIC_SIZE)
        return -1;
    uint64_t pn=0U;
    if(mt7921e_ccmp_pn_next(pn_state,&pn)<0) return -1;
    const uint8_t *src=(const uint8_t*)frame;
    uint8_t *dst=(uint8_t*)protected_frame;
    memcpy(dst,src,header_length);
    uint16_t fc=ccmp_get_le16(dst);
    ccmp_put_le16(dst,(uint16_t)(fc|0x4000U));
    if(mt7921e_ccmp_header_build(dst+header_length,pn,key_id)<0) {
        mt7921e_crypto_wipe(dst,header_length);
        return -1;
    }
    uint8_t nonce[13],aad[32],tid=0U;
    size_t aad_length=0U;
    int result=-1;
    if(mt7921e_ccmp_frame_parameters(dst,header_length,pn,nonce,aad,
                                      &aad_length,&tid)<0)
        goto out;
    (void)tid;
    int encrypted=mt7921e_ccmp128_encrypt(
        key,nonce,aad,aad_length,src+header_length,
        frame_length-header_length,
        dst+header_length+MT7921E_CCMP_HEADER_SIZE,
        protected_capacity-header_length-MT7921E_CCMP_HEADER_SIZE);
    if(encrypted<0) goto out;
    *protected_length=header_length+MT7921E_CCMP_HEADER_SIZE+
                      (size_t)encrypted;
    result=0;
out:
    if(result<0) mt7921e_crypto_wipe(dst,header_length+
                                      MT7921E_CCMP_HEADER_SIZE);
    mt7921e_crypto_wipe(nonce,sizeof(nonce));
    mt7921e_crypto_wipe(aad,sizeof(aad));
    return result;
}

int mt7921e_ccmp_unprotect_frame(
    const uint8_t key[MT7921E_CCMP128_KEY_SIZE], uint8_t expected_key_id,
    mt7921e_ccmp_pn_state_t *pn_state,
    const void *protected_frame, size_t protected_length,
    void *frame, size_t frame_capacity, size_t *frame_length) {
    if(!key || !pn_state || !protected_frame || !frame || !frame_length ||
       expected_key_id>3U) return -1;
    *frame_length=0U;
    const uint8_t *src=(const uint8_t*)protected_frame;
    size_t header_length=0U;
    if(ccmp_mac_header_length(src,protected_length,&header_length)<0 ||
       (ccmp_get_le16(src)&0x4000U)==0U ||
       protected_length<header_length+MT7921E_CCMP_HEADER_SIZE+
                           MT7921E_CCMP128_MIC_SIZE ||
       header_length>frame_capacity ||
       protected_length-header_length-MT7921E_CCMP_HEADER_SIZE-
           MT7921E_CCMP128_MIC_SIZE>frame_capacity-header_length)
        return -1;
    uint64_t pn=0U;
    uint8_t key_id=0U;
    if(mt7921e_ccmp_header_parse(src+header_length,&pn,&key_id)<0 ||
       key_id!=expected_key_id)
        return -1;
    uint8_t nonce[13],aad[32],tid=0U;
    size_t aad_length=0U;
    if(mt7921e_ccmp_frame_parameters(src,header_length,pn,nonce,aad,
                                      &aad_length,&tid)<0)
        return -1;
    (void)tid;
    size_t encrypted_length=protected_length-header_length-
                            MT7921E_CCMP_HEADER_SIZE;
    memcpy(frame,src,header_length);
    int decrypted=mt7921e_ccmp128_decrypt(
        key,nonce,aad,aad_length,
        src+header_length+MT7921E_CCMP_HEADER_SIZE,encrypted_length,
        (uint8_t*)frame+header_length,frame_capacity-header_length);
    if(decrypted<0) {
        mt7921e_crypto_wipe(frame,header_length);
        goto fail;
    }
    if(mt7921e_ccmp_pn_accept(pn_state,tid,pn)<0) {
        mt7921e_crypto_wipe((uint8_t*)frame+header_length,(size_t)decrypted);
        mt7921e_crypto_wipe(frame,header_length);
        goto fail;
    }
    ccmp_put_le16((uint8_t*)frame,
                  (uint16_t)(ccmp_get_le16((const uint8_t*)frame)&~0x4000U));
    *frame_length=header_length+(size_t)decrypted;
    mt7921e_crypto_wipe(nonce,sizeof(nonce));
    mt7921e_crypto_wipe(aad,sizeof(aad));
    return 0;
fail:
    mt7921e_crypto_wipe(nonce,sizeof(nonce));
    mt7921e_crypto_wipe(aad,sizeof(aad));
    return -1;
}
