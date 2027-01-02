/*
 * MyOS MT7921E CCMP-128 software primitive.
 *
 * Implements the IEEE 802.11 CCMP-128 AES-CCM transform (13-byte nonce,
 * 8-byte authentication tag, L=2). Frame-header/AAD construction and packet
 * number management belong to the 802.11 data path, not this primitive.
 */
#include <types.h>
#include <shared/string.h>
#include <crypto/aes.h>
#include <drivers/net/mt7921e_crypto.h>

static void ccmp_mac_block(const uint8_t rk[176], uint8_t mac[16],
                           const uint8_t block[16]) {
    uint8_t x[16];
    for(unsigned i=0;i<16;i++) x[i]=mac[i]^block[i];
    aes128_encrypt_block(rk,x,mac); mt7921e_crypto_wipe(x,sizeof(x));
}
static void ccmp_mac_data(const uint8_t rk[176], uint8_t mac[16],
                          const uint8_t *data, size_t length) {
    while(length) {
        uint8_t block[16]={0}; size_t take=length<16?length:16;
        memcpy(block,data,take); ccmp_mac_block(rk,mac,block);
        data+=take; length-=take; mt7921e_crypto_wipe(block,sizeof(block));
    }
}
static void ccmp_counter(const uint8_t rk[176], const uint8_t nonce[13],
                         uint16_t counter, uint8_t stream[16]) {
    uint8_t a[16]={1}; memcpy(a+1,nonce,13);
    a[14]=(uint8_t)(counter>>8); a[15]=(uint8_t)counter;
    aes128_encrypt_block(rk,a,stream); mt7921e_crypto_wipe(a,sizeof(a));
}
static int ccmp_valid(const uint8_t key[16], const uint8_t nonce[13],
                      const void *aad, size_t aad_len, const void *input,
                      size_t length, void *output) {
    return key && nonce && (!aad_len || aad) && (!length || (input && output)) &&
           aad_len <= 0xfeffU && length <= 0xffffU;
}

/* Encrypt plaintext and append the 8-byte CCMP authentication tag. */
int mt7921e_ccmp128_encrypt(const uint8_t key[16], const uint8_t nonce[13],
                            const void *aad, size_t aad_len,
                            const void *plaintext, size_t plaintext_len,
                            void *ciphertext, size_t capacity) {
    if(!ccmp_valid(key,nonce,aad,aad_len,plaintext,plaintext_len,ciphertext) ||
       capacity < plaintext_len+8U) return -1;
    uint8_t rk[176], mac[16]={0}, b0[16]={0}, stream[16], tag[8];
    aes128_expand_key(key,rk);
    b0[0]=(uint8_t)((aad_len?0x40U:0U)|0x18U|0x01U);
    memcpy(b0+1,nonce,13); b0[14]=(uint8_t)(plaintext_len>>8); b0[15]=(uint8_t)plaintext_len;
    ccmp_mac_block(rk,mac,b0);
    if(aad_len) {
        uint8_t first[16]={0}; first[0]=(uint8_t)(aad_len>>8); first[1]=(uint8_t)aad_len;
        size_t take=aad_len<14U?aad_len:14U; memcpy(first+2,aad,take);
        ccmp_mac_block(rk,mac,first); mt7921e_crypto_wipe(first,sizeof(first));
        if(aad_len>14U) ccmp_mac_data(rk,mac,(const uint8_t*)aad+14U,aad_len-14U);
    }
    if(plaintext_len) ccmp_mac_data(rk,mac,plaintext,plaintext_len);
    ccmp_counter(rk,nonce,0U,stream);
    for(unsigned i=0;i<8;i++) tag[i]=mac[i]^stream[i];
    const uint8_t *src=(const uint8_t*)plaintext; uint8_t *dst=(uint8_t*)ciphertext;
    size_t off=0; uint16_t ctr=1;
    while(off<plaintext_len) {
        ccmp_counter(rk,nonce,ctr++,stream);
        size_t take=plaintext_len-off<16U?plaintext_len-off:16U;
        for(size_t i=0;i<take;i++) dst[off+i]=src[off+i]^stream[i];
        off+=take;
    }
    memcpy(dst+plaintext_len,tag,8);
    mt7921e_crypto_wipe(rk,sizeof(rk)); mt7921e_crypto_wipe(mac,sizeof(mac));
    mt7921e_crypto_wipe(b0,sizeof(b0)); mt7921e_crypto_wipe(stream,sizeof(stream));
    mt7921e_crypto_wipe(tag,sizeof(tag)); return (int)(plaintext_len+8U);
}

/* Authenticate before releasing plaintext; failed tags wipe the full output. */
int mt7921e_ccmp128_decrypt(const uint8_t key[16], const uint8_t nonce[13],
                            const void *aad, size_t aad_len,
                            const void *ciphertext, size_t ciphertext_len,
                            void *plaintext, size_t capacity) {
    if(ciphertext_len<8U || !ccmp_valid(key,nonce,aad,aad_len,ciphertext,
                                       ciphertext_len-8U,plaintext) ||
       capacity<ciphertext_len-8U) return -1;
    size_t length=ciphertext_len-8U;
    uint8_t rk[176], mac[16]={0}, b0[16]={0}, stream[16], tag[8];
    aes128_expand_key(key,rk);
    b0[0]=(uint8_t)((aad_len?0x40U:0U)|0x18U|0x01U);
    memcpy(b0+1,nonce,13); b0[14]=(uint8_t)(length>>8); b0[15]=(uint8_t)length;
    ccmp_mac_block(rk,mac,b0);
    if(aad_len) {
        uint8_t first[16]={0}; first[0]=(uint8_t)(aad_len>>8); first[1]=(uint8_t)aad_len;
        size_t take=aad_len<14U?aad_len:14U; memcpy(first+2,aad,take);
        ccmp_mac_block(rk,mac,first); mt7921e_crypto_wipe(first,sizeof(first));
        if(aad_len>14U) ccmp_mac_data(rk,mac,(const uint8_t*)aad+14U,aad_len-14U);
    }
    uint8_t *dst=(uint8_t*)plaintext; const uint8_t *src=(const uint8_t*)ciphertext;
    size_t off=0; uint16_t ctr=1;
    while(off<length) {
        ccmp_counter(rk,nonce,ctr++,stream);
        size_t take=length-off<16U?length-off:16U;
        for(size_t i=0;i<take;i++) dst[off+i]=src[off+i]^stream[i];
        off+=take;
    }
    if(length) ccmp_mac_data(rk,mac,dst,length);
    ccmp_counter(rk,nonce,0U,stream);
    uint8_t diff=0;
    for(unsigned i=0;i<8;i++) { tag[i]=mac[i]^stream[i]; diff|=tag[i]^src[length+i]; }
    if(diff) mt7921e_crypto_wipe(dst,length);
    mt7921e_crypto_wipe(rk,sizeof(rk)); mt7921e_crypto_wipe(mac,sizeof(mac));
    mt7921e_crypto_wipe(b0,sizeof(b0)); mt7921e_crypto_wipe(stream,sizeof(stream));
    mt7921e_crypto_wipe(tag,sizeof(tag)); return diff?-1:(int)length;
}
