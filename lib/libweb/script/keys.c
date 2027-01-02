/* RSA and elliptic curves for crypto.subtle: keys travel as DER. The
 * interface and everything around it is js/net.js. */
#include "core.h"
#include <mbedtls/ecdh.h>
#include <mbedtls/ecdsa.h>
#include <mbedtls/ecp.h>
#include <mbedtls/asn1.h>
#include <mbedtls/asn1write.h>
#include <mbedtls/oid.h>
#include <mbedtls/pk.h>
#include <mbedtls/rsa.h>
#include <mbedtls/version.h>
#include <stdlib.h>
#include <string.h>
#include <sys/random.h>

#define FN(name) static WEB_FN(name)
#define PUSH(v) JS_SetPropertyUint32(c,r,u++,(v))
static int dice(void *x,unsigned char *o,size_t n){(void)x;while(n){ssize_t k=getrandom(o,n>256?256:n,0);if(k<=0)return -1;o+=k;n-=(size_t)k;}return 0;}
static int is(const char *t,const char *w){return t&&!strcmp(t,w);}
static mbedtls_ecp_group_id curve_of(const char *t){return is(t,"P-256")?MBEDTLS_ECP_DP_SECP256R1:is(t,"P-384")?MBEDTLS_ECP_DP_SECP384R1:is(t,"P-521")?MBEDTLS_ECP_DP_SECP521R1:MBEDTLS_ECP_DP_NONE;}
static mbedtls_md_type_t hash_of(const char *t){return is(t,"SHA-1")?MBEDTLS_MD_SHA1:is(t,"SHA-256")?MBEDTLS_MD_SHA256:is(t,"SHA-384")?MBEDTLS_MD_SHA384:is(t,"SHA-512")?MBEDTLS_MD_SHA512:MBEDTLS_MD_NONE;}
/* DER of any kind: a private key, else a public one. */
static int key_read(mbedtls_pk_context *k,const uint8_t *b,size_t n,int *is_private){
    mbedtls_pk_init(k);if(!mbedtls_pk_parse_key(k,b,n,NULL,0,dice,NULL)){*is_private=1;return 0;}
    mbedtls_pk_free(k);mbedtls_pk_init(k);*is_private=0;if(!mbedtls_pk_parse_public_key(k,b,n))return 0;
    mbedtls_pk_free(k);return -1;
}
static JSValue der(JSContext *c,mbedtls_pk_context *k,int is_private){
    size_t cap=8192;uint8_t *b=malloc(cap);if(!b)return JS_NULL;
    int n=is_private?mbedtls_pk_write_key_der(k,b,cap):mbedtls_pk_write_pubkey_der(k,b,cap);JSValue r=n>0?web_buffer(c,b+cap-n,(size_t)n):JS_NULL;free(b);return r;
}
static JSValue pkcs8(JSContext *c,mbedtls_pk_context *k){ /* the inner key wrapped with its algorithm */
    size_t cap=8192,len=0;uint8_t *b=malloc(cap),*q=b+cap;if(!b)return JS_NULL;
    int n=mbedtls_pk_write_key_der(k,b,cap),ret=0;JSValue r=JS_NULL;if(n<=0)goto out;
    q-=n;len=(size_t)n;const char *oid;size_t z;
#define PUT(x) do{ret=(x);if(ret<0)goto out;len+=(size_t)ret;}while(0)
    PUT(mbedtls_asn1_write_len(&q,b,len));PUT(mbedtls_asn1_write_tag(&q,b,MBEDTLS_ASN1_OCTET_STRING));
    size_t part=0;
    if(mbedtls_pk_get_type(k)==MBEDTLS_PK_RSA){ret=mbedtls_asn1_write_algorithm_identifier(&q,b,MBEDTLS_OID_PKCS1_RSA,MBEDTLS_OID_SIZE(MBEDTLS_OID_PKCS1_RSA),0);if(ret<0)goto out;len+=(size_t)ret;}
    else{
        if(mbedtls_oid_get_oid_by_ec_grp(mbedtls_ecp_keypair_get_group_id(mbedtls_pk_ec(*k)),&oid,&z))goto out;
        ret=mbedtls_asn1_write_oid(&q,b,oid,z);if(ret<0)goto out;part=(size_t)ret;ret=mbedtls_asn1_write_algorithm_identifier(&q,b,MBEDTLS_OID_EC_ALG_UNRESTRICTED,MBEDTLS_OID_SIZE(MBEDTLS_OID_EC_ALG_UNRESTRICTED),part);if(ret<0)goto out;len+=(size_t)ret;
    }
    PUT(mbedtls_asn1_write_int(&q,b,0));PUT(mbedtls_asn1_write_len(&q,b,len));PUT(mbedtls_asn1_write_tag(&q,b,MBEDTLS_ASN1_CONSTRUCTED|MBEDTLS_ASN1_SEQUENCE));
    r=web_buffer(c,q,len);
out:
    free(b);return r;
}
static JSValue both(JSContext *c,mbedtls_pk_context *k){JSValue r=JS_NewArray(c);uint32_t u=0;PUSH(der(c,k,0));PUSH(der(c,k,1));return r;}
static JSValue number(JSContext *c,const mbedtls_mpi *x,size_t n){if(!n)n=mbedtls_mpi_size(x);uint8_t b[1024];if(n>sizeof(b)||mbedtls_mpi_write_binary(x,b,n))return JS_NULL;return web_buffer(c,b,n);}
static int item(JSContext *c,JSValueConst list,uint32_t i,mbedtls_mpi *x){JSValue v=JS_GetPropertyUint32(c,list,i);size_t n;uint8_t *b=web_bytes(c,v,&n);int bad=!b||mbedtls_mpi_read_binary(x,b,n);JS_FreeValue(c,v);return bad?-1:0;}
static int has(JSContext *c,JSValueConst list,uint32_t i){JSValue v=JS_GetPropertyUint32(c,list,i);int ok=JS_IsObject(v);JS_FreeValue(c,v);return ok;}
static int digest_of(mbedtls_md_type_t h,const uint8_t *b,size_t n,uint8_t *o,size_t *k){const mbedtls_md_info_t *m=mbedtls_md_info_from_type(h);if(!m)return -1;*k=mbedtls_md_get_size(m);return mbedtls_md(m,b,n,o);}
/* ("make", curve) -> [public, private]; ("read", format, bytes or [x, y, d], curve) -> [DER, private, bits]; ("write", format, DER, private) -> bytes or [x, y, d];
 * ("sign", DER, data, curve, hash); ("verify", DER, data, curve, hash, signature); ("derive", private DER, public DER) */
FN(ec){
    (void)self;const char *op=JS_ToCString(c,ARG(0)),*t1=NULL,*t3=NULL,*t4=NULL;JSValue r=JS_NULL;mbedtls_pk_context k;mbedtls_pk_init(&k);size_t n1=0,n2=0;uint8_t *b1=NULL,*b2=NULL;int secret=0;
    if(!op)return JS_EXCEPTION;
    if(is(op,"make")){
        t1=JS_ToCString(c,ARG(1));if(!mbedtls_pk_setup(&k,mbedtls_pk_info_from_type(MBEDTLS_PK_ECKEY))&&!mbedtls_ecp_gen_key(curve_of(t1),mbedtls_pk_ec(k),dice,NULL))r=both(c,&k);
    }else if(is(op,"read")){
        t1=JS_ToCString(c,ARG(1));t3=JS_ToCString(c,ARG(3));mbedtls_ecp_group_id id=curve_of(t3);int ok=0;
        if(is(t1,"spki")||is(t1,"pkcs8")){b2=web_bytes(c,ARG(2),&n2);ok=b2&&!key_read(&k,b2,n2,&secret)&&mbedtls_pk_get_type(&k)==MBEDTLS_PK_ECKEY&&secret==is(t1,"pkcs8");}
        else if(!mbedtls_pk_setup(&k,mbedtls_pk_info_from_type(MBEDTLS_PK_ECKEY))){
            mbedtls_ecp_group g;mbedtls_ecp_point q;mbedtls_mpi d,x,y;mbedtls_ecp_group_init(&g);mbedtls_ecp_point_init(&q);mbedtls_mpi_init(&d);mbedtls_mpi_init(&x);mbedtls_mpi_init(&y);
            if(!mbedtls_ecp_group_load(&g,id)){
                if(is(t1,"raw")){b2=web_bytes(c,ARG(2),&n2);ok=b2&&!mbedtls_ecp_point_read_binary(&g,&q,b2,n2);}
                else if(!item(c,ARG(2),0,&x)&&!item(c,ARG(2),1,&y)){uint8_t b[140]={4};size_t w=(g.pbits+7)/8;ok=!mbedtls_mpi_write_binary(&x,b+1,w)&&!mbedtls_mpi_write_binary(&y,b+1+w,w)&&!mbedtls_ecp_point_read_binary(&g,&q,b,2*w+1);if(ok&&has(c,ARG(2),2)){secret=1;ok=!item(c,ARG(2),2,&d);}}
                if(ok&&!mbedtls_ecp_check_pubkey(&g,&q))ok=!mbedtls_ecp_set_public_key(id,mbedtls_pk_ec(k),&q)&&(!secret||(!mbedtls_mpi_write_binary(&d,(uint8_t[66]){0},(g.nbits+7)/8)));else ok=0;
                if(ok&&secret){uint8_t b[66];size_t w=(g.nbits+7)/8;ok=!mbedtls_mpi_write_binary(&d,b,w)&&!mbedtls_ecp_read_key(id,mbedtls_pk_ec(k),b,w)&&!mbedtls_ecp_set_public_key(id,mbedtls_pk_ec(k),&q);}
            }
            mbedtls_ecp_group_free(&g);mbedtls_ecp_point_free(&q);mbedtls_mpi_free(&d);mbedtls_mpi_free(&x);mbedtls_mpi_free(&y);
        }
        if(ok&&mbedtls_ecp_keypair_get_group_id(mbedtls_pk_ec(k))==id){r=JS_NewArray(c);uint32_t u=0;PUSH(der(c,&k,secret));PUSH(JS_NewBool(c,secret));PUSH(JS_NewInt32(c,(int)mbedtls_pk_get_bitlen(&k)));}
    }else if(is(op,"write")){
        t1=JS_ToCString(c,ARG(1));b2=web_bytes(c,ARG(2),&n2);if(!b2||key_read(&k,b2,n2,&secret))goto out;
        if(is(t1,"spki"))r=der(c,&k,0);else if(is(t1,"pkcs8"))r=secret?pkcs8(c,&k):JS_NULL;
        else{
            uint8_t b[140];size_t z=0,w=(mbedtls_pk_get_bitlen(&k)+7)/8;if(mbedtls_ecp_write_public_key(mbedtls_pk_ec(k),MBEDTLS_ECP_PF_UNCOMPRESSED,&z,b,sizeof(b)))goto out;
            if(is(t1,"raw"))r=web_buffer(c,b,z);
            else{uint32_t u=0;r=JS_NewArray(c);PUSH(web_buffer(c,b+1,w));PUSH(web_buffer(c,b+1+w,w));if(secret){uint8_t d[66];size_t y=0;if(!mbedtls_ecp_write_key_ext(mbedtls_pk_ec(k),&y,d,sizeof(d)))PUSH(web_buffer(c,d,y));}}
        }
    }else if(is(op,"derive")){
        mbedtls_pk_context o;int other;b1=web_bytes(c,ARG(1),&n1);b2=web_bytes(c,ARG(2),&n2);if(!b1||!b2||key_read(&k,b1,n1,&secret)||!secret)goto out;
        if(key_read(&o,b2,n2,&other))goto out;
        mbedtls_ecdh_context h;mbedtls_ecdh_init(&h);uint8_t b[80];size_t z=0;
        if(mbedtls_pk_get_type(&o)==MBEDTLS_PK_ECKEY&&!mbedtls_ecdh_get_params(&h,mbedtls_pk_ec(k),MBEDTLS_ECDH_OURS)&&!mbedtls_ecdh_get_params(&h,mbedtls_pk_ec(o),MBEDTLS_ECDH_THEIRS)&&!mbedtls_ecdh_calc_secret(&h,&z,b,sizeof(b),dice,NULL))r=web_buffer(c,b,z);
        mbedtls_ecdh_free(&h);mbedtls_pk_free(&o);
    }else{ /* sign, verify: r and s side by side, not as DER */
        uint8_t d[64];size_t z=0;b1=web_bytes(c,ARG(1),&n1);b2=web_bytes(c,ARG(2),&n2);t4=JS_ToCString(c,ARG(4));if(!b1||!b2||key_read(&k,b1,n1,&secret)||mbedtls_pk_get_type(&k)!=MBEDTLS_PK_ECKEY||digest_of(hash_of(t4),b2,n2,d,&z))goto out;
        mbedtls_ecp_group g;mbedtls_ecp_point q;mbedtls_mpi x,y,s;mbedtls_ecp_group_init(&g);mbedtls_ecp_point_init(&q);mbedtls_mpi_init(&x);mbedtls_mpi_init(&y);mbedtls_mpi_init(&s);
        if(!mbedtls_ecp_export(mbedtls_pk_ec(k),&g,&s,&q)){
            size_t w=(g.nbits+7)/8;
            if(is(op,"sign")){uint8_t b[140];if(secret&&!mbedtls_ecdsa_sign(&g,&x,&y,&s,d,z,dice,NULL)&&!mbedtls_mpi_write_binary(&x,b,w)&&!mbedtls_mpi_write_binary(&y,b+w,w))r=web_buffer(c,b,2*w);}
            else{size_t m;uint8_t *b=web_bytes(c,ARG(5),&m);r=JS_NewBool(c,b&&m==2*w&&!mbedtls_mpi_read_binary(&x,b,w)&&!mbedtls_mpi_read_binary(&y,b+w,w)&&!mbedtls_ecdsa_verify(&g,d,z,&q,&x,&y));}
        }
        mbedtls_ecp_group_free(&g);mbedtls_ecp_point_free(&q);mbedtls_mpi_free(&x);mbedtls_mpi_free(&y);mbedtls_mpi_free(&s);
    }
out:
    mbedtls_pk_free(&k);JS_FreeCString(c,op);JS_FreeCString(c,t1);JS_FreeCString(c,t3);JS_FreeCString(c,t4);return r;
}
/* The same for RSA. Numbers: [n, e, d, p, q, dp, dq, qi]. ("make", bits), ("sign" or "sign-pss", DER, hash, data, null, salt), ("verify" or "verify-pss", DER, hash, data, signature, salt), ("encrypt" or "decrypt", DER, hash, data, label) */
FN(rsa){
    (void)self;const char *op=JS_ToCString(c,ARG(0)),*t1=NULL,*t2=NULL;JSValue r=JS_NULL;mbedtls_pk_context k;mbedtls_pk_init(&k);size_t n1=0,n2=0,n3=0,n4=0;uint8_t *b1,*b2,*b3,*b4;int secret=0;
    if(!op)return JS_EXCEPTION;
    if(is(op,"make")){
        int32_t bits=0;JS_ToInt32(c,&bits,ARG(1));if(bits>=1024&&bits<=4096&&!mbedtls_pk_setup(&k,mbedtls_pk_info_from_type(MBEDTLS_PK_RSA))&&!mbedtls_rsa_gen_key(mbedtls_pk_rsa(k),dice,NULL,(unsigned)bits,65537))r=both(c,&k);
    }else if(is(op,"read")){
        t1=JS_ToCString(c,ARG(1));int ok=0;
        if(is(t1,"spki")||is(t1,"pkcs8")){b2=web_bytes(c,ARG(2),&n2);ok=b2&&!key_read(&k,b2,n2,&secret)&&mbedtls_pk_get_type(&k)==MBEDTLS_PK_RSA&&secret==is(t1,"pkcs8");}
        else if(is(t1,"jwk")&&!mbedtls_pk_setup(&k,mbedtls_pk_info_from_type(MBEDTLS_PK_RSA))){
            mbedtls_mpi v[5];for(int i=0;i<5;i++)mbedtls_mpi_init(&v[i]);
            secret=has(c,ARG(2),2);int factors=secret&&has(c,ARG(2),3)&&has(c,ARG(2),4);ok=1;for(int i=0;i<(factors?5:secret?3:2);i++)if(item(c,ARG(2),(uint32_t)i,&v[i]))ok=0;
            ok=ok&&!mbedtls_rsa_import(mbedtls_pk_rsa(k),&v[0],factors?&v[3]:NULL,factors?&v[4]:NULL,secret?&v[2]:NULL,&v[1])&&!mbedtls_rsa_complete(mbedtls_pk_rsa(k))&&!(secret?mbedtls_rsa_check_privkey(mbedtls_pk_rsa(k)):mbedtls_rsa_check_pubkey(mbedtls_pk_rsa(k)));
            for(int i=0;i<5;i++)mbedtls_mpi_free(&v[i]);
        }
        if(ok){r=JS_NewArray(c);uint32_t u=0;PUSH(der(c,&k,secret));PUSH(JS_NewBool(c,secret));PUSH(JS_NewInt32(c,(int)mbedtls_pk_get_bitlen(&k)));}
    }else if(is(op,"write")){
        t1=JS_ToCString(c,ARG(1));b2=web_bytes(c,ARG(2),&n2);if(!b2||key_read(&k,b2,n2,&secret))goto out;
        if(is(t1,"spki"))r=der(c,&k,0);else if(is(t1,"pkcs8"))r=secret?pkcs8(c,&k):JS_NULL;
        else if(is(t1,"jwk")){
            mbedtls_mpi v[8];for(int i=0;i<8;i++)mbedtls_mpi_init(&v[i]);
            if(!mbedtls_rsa_export(mbedtls_pk_rsa(k),&v[0],secret?&v[3]:NULL,secret?&v[4]:NULL,secret?&v[2]:NULL,&v[1])&&(!secret||!mbedtls_rsa_export_crt(mbedtls_pk_rsa(k),&v[5],&v[6],&v[7]))){r=JS_NewArray(c);uint32_t u=0;for(int i=0;i<(secret?8:2);i++)PUSH(number(c,&v[i],0));}
            for(int i=0;i<8;i++)mbedtls_mpi_free(&v[i]);
        }
    }else{
        b1=web_bytes(c,ARG(1),&n1);t2=JS_ToCString(c,ARG(2));b3=web_bytes(c,ARG(3),&n3);b4=JS_IsObject(ARG(4))?web_bytes(c,a[4],&n4):NULL;mbedtls_md_type_t h=hash_of(t2);uint8_t d[64],o[1024];size_t z=0;
        if(!b1||!b3||key_read(&k,b1,n1,&secret)||mbedtls_pk_get_type(&k)!=MBEDTLS_PK_RSA||h==MBEDTLS_MD_NONE)goto out;
        mbedtls_rsa_context *x=mbedtls_pk_rsa(k);size_t w=mbedtls_rsa_get_len(x);int32_t salt=-1;if(n>5)JS_ToInt32(c,&salt,a[5]);
        int pss=is(op,"sign-pss")||is(op,"verify-pss"),oaep=is(op,"encrypt")||is(op,"decrypt");if(w>sizeof(o))goto out;
        mbedtls_rsa_set_padding(x,pss||oaep?MBEDTLS_RSA_PKCS_V21:MBEDTLS_RSA_PKCS_V15,pss||oaep?h:MBEDTLS_MD_NONE);
        if(!oaep&&digest_of(h,b3,n3,d,&z))goto out;
        if(is(op,"sign")){if(!mbedtls_rsa_pkcs1_sign(x,dice,NULL,h,(unsigned)z,d,o))r=web_buffer(c,o,w);}
        else if(is(op,"sign-pss")){if(!mbedtls_rsa_rsassa_pss_sign_ext(x,dice,NULL,h,(unsigned)z,d,salt,o))r=web_buffer(c,o,w);}
        else if(is(op,"verify"))r=JS_NewBool(c,b4&&n4==w&&!mbedtls_rsa_pkcs1_verify(x,h,(unsigned)z,d,b4));
        else if(is(op,"verify-pss"))r=JS_NewBool(c,b4&&n4==w&&!mbedtls_rsa_rsassa_pss_verify_ext(x,h,(unsigned)z,d,h,salt,b4));
        else if(is(op,"encrypt")){if(!mbedtls_rsa_rsaes_oaep_encrypt(x,dice,NULL,b4,n4,n3,b3,o))r=web_buffer(c,o,w);}
        else if(is(op,"decrypt")&&n3==w){if(!mbedtls_rsa_rsaes_oaep_decrypt(x,dice,NULL,b4,n4,&z,b3,o,sizeof(o)))r=web_buffer(c,o,z);}
    }
out:
    mbedtls_pk_free(&k);JS_FreeCString(c,op);JS_FreeCString(c,t1);JS_FreeCString(c,t2);return r;
}
static const JSCFunctionListEntry own[]={JS_CFUNC_DEF("ec",6,ec),JS_CFUNC_DEF("rsa",6,rsa)};
void web_add_keys(JSContext *c,JSValue to){WEB_LIST(c,to,own);}
