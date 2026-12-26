#ifndef LIBTLS_TLS_H
#define LIBTLS_TLS_H

/*
 * TLS client over a connected socket (lib/libtls, on Mbed TLS 3.6 in
 * third_party/sources.cfg): TLS 1.2 and 1.3, the server certificate checked
 * against the CA bundle (Mozilla's, /config/ssl/ca-certificates.pem) and the
 * host name (SNI too). Link $(TLSLIB) into the program (see lib/libtls/build.mk)
 */

#include <types.h>

#ifdef __cplusplus
extern "C" {
#endif

#define TLS_CA_BUNDLE   "/config/ssl/ca-certificates.pem"

typedef struct tls tls_t;

typedef struct tls_options {
    const char *ca_file;    // PEM bundle (NULL: TLS_CA_BUNDLE)
    int insecure;           // 1: no certificate check (testing only)
    const char *alpn;       // protocol to offer ("http/1.1"), NULL: none
} tls_options_t;

/*
 * Handshake on the connected socket fd with the server host (a name, or an
 * IPv4 address checked against the certificate's IP addresses). NULL on
 * failure, with the reason in err. The socket stays the caller's
 */
tls_t *tls_connect(int fd, const char *host, const tls_options_t *opt, char *err, size_t errlen);
// Bytes read (0: the server closed the connection), or -1 (tls_error)
long tls_read(tls_t *t, void *buf, size_t len);
// All of len written, or -1
long tls_write(tls_t *t, const void *buf, size_t len);
// close_notify and free (the socket is not closed)
void tls_close(tls_t *t);
// The last error as text
const char *tls_error(tls_t *t);
// "TLSv1.3", "TLS1-3-AES-128-GCM-SHA256"... of the connection
const char *tls_version(tls_t *t);
const char *tls_cipher(tls_t *t);

#ifdef __cplusplus
}
#endif

#endif
