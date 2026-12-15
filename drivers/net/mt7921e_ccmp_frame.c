#include <types.h>
#include <lib/string.h>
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
    if(!frame || !nonce || !aad || !aad_length || !tid || length<24U ||\n       pn==0U || pn>MT7921E_CCMP_PN_MAX)
        return -1;
    const uint8_t *f=(const uint8_t*)frame;
    uint16_t fc=ccmp_get_le16(f);
    uint8_t type=(uint8_t)((fc>>2)&3U), subtype=(uint8_t)((fc>>4)&15U);
    if(type!=2U) return -1; /* Data frames only. */
    int to_ds=(fc&0x0100U)!=0U, from_ds=(fc&0x0200U)!=0U;
    int qos=(subtype&8U)!=0U;
    size_t header_length=24U+(to_ds&&from_ds?6U:0U)+(qos?2U:0U);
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
