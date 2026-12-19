/*
 * TLS client (include/tls.h) on Mbed TLS: one CTR-DRBG + CA chain per process,
 * one SSL context per connection, I/O straight on the socket
 */

#include <tls.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <errno.h>
#include <time.h>
#include <fcntl.h>
#include <sys/random.h>
#include <sys/socket.h>

#include <mbedtls/ssl.h>
#include <mbedtls/entropy.h>
#include <mbedtls/ctr_drbg.h>
#include <mbedtls/x509_crt.h>
#include <mbedtls/error.h>
#include <mbedtls/net_sockets.h>
#include <mbedtls/platform_time.h>
#include <psa/crypto.h>

struct tls {
    int fd;
    mbedtls_ssl_context ssl;
    mbedtls_ssl_config conf;
    const char *alpn[2];
    char err[160];
};

static int inited;
static mbedtls_entropy_context entropy;
static mbedtls_ctr_drbg_context drbg;
static mbedtls_x509_crt ca_chain;
static char ca_loaded[256];

// Mbed TLS' entropy source: the kernel CRNG (MBEDTLS_ENTROPY_HARDWARE_ALT)
int mbedtls_hardware_poll(void *data, unsigned char *out, size_t len, size_t *olen) {
    (void) data;
    size_t done = 0;
    while(done < len) {
        long n = getrandom(out + done, len - done, 0);
        if(n < 0) {
            if(errno == EINTR)
                continue;
            return MBEDTLS_ERR_ENTROPY_SOURCE_FAILED;
        }
        done += (size_t) n;
    }
    *olen = done;
    return 0;
}

// MBEDTLS_PLATFORM_MS_TIME_ALT
mbedtls_ms_time_t mbedtls_ms_time(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (mbedtls_ms_time_t) ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}

static void set_err(char *err, size_t len, const char *what, int ret) {
    if(err == NULL || len == 0)
        return;
    char m[100];
    mbedtls_strerror(ret, m, sizeof(m));
    snprintf(err, len, "%s: %s (-0x%04x)", what, m, (unsigned) -ret);
}

static int init_once(char *err, size_t errlen) {
    if(inited)
        return 0;
    psa_status_t ps = psa_crypto_init();
    if(ps != PSA_SUCCESS) {
        snprintf(err, errlen, "psa_crypto_init: %d", (int) ps);
        return -1;
    }
    mbedtls_entropy_init(&entropy);
    mbedtls_ctr_drbg_init(&drbg);
    mbedtls_x509_crt_init(&ca_chain);
    static const unsigned char pers[] = "MyOS libtls";
    int r = mbedtls_ctr_drbg_seed(&drbg, mbedtls_entropy_func, &entropy, pers, sizeof(pers) - 1);
    if(r) {
        set_err(err, errlen, "random generator", r);
        return -1;
    }
    inited = 1;
    return 0;
}

// The CA bundle (PEM): read once, kept for the next connections
static int load_ca(const char *path, char *err, size_t errlen) {
    if(ca_loaded[0] && strcmp(ca_loaded, path) == 0)
        return 0;
    int fd = open(path, O_RDONLY);
    if(fd < 0) {
        snprintf(err, errlen, "cannot open CA bundle %s", path);
        return -1;
    }
    size_t cap = 256 * 1024, len = 0;
    unsigned char *buf = malloc(cap + 1);
    while(buf) {
        if(len == cap) {
            unsigned char *nb = realloc(buf, cap * 2 + 1);
            if(nb == NULL) {
                free(buf);
                buf = NULL;
                break;
            }
            buf = nb;
            cap *= 2;
        }
        long n = read(fd, buf + len, cap - len);
        if(n < 0 && errno == EINTR)
            continue;
        if(n <= 0)
            break;
        len += (size_t) n;
    }
    close(fd);
    if(buf == NULL) {
        snprintf(err, errlen, "CA bundle %s: out of memory", path);
        return -1;
    }
    buf[len] = 0;
    mbedtls_x509_crt_free(&ca_chain);
    mbedtls_x509_crt_init(&ca_chain);
    // > 0: some certificates could not be parsed (unsupported ones): the rest stay
    int r = mbedtls_x509_crt_parse(&ca_chain, buf, len + 1);
    free(buf);
    if(r < 0 || ca_chain.version == 0) {
        set_err(err, errlen, "CA bundle", r < 0 ? r : MBEDTLS_ERR_X509_INVALID_FORMAT);
        return -1;
    }
    snprintf(ca_loaded, sizeof(ca_loaded), "%s", path);
    return 0;
}

static int bio_send(void *ctx, const unsigned char *buf, size_t len) {
    tls_t *t = ctx;
    while(1) {
        long n = send(t->fd, buf, len, MSG_NOSIGNAL);
        if(n >= 0)
            return (int) n;
        if(errno == EINTR)
            continue;
        if(errno == EAGAIN)
            return MBEDTLS_ERR_SSL_WANT_WRITE;
        return (errno == EPIPE || errno == ECONNRESET) ? MBEDTLS_ERR_NET_CONN_RESET : MBEDTLS_ERR_NET_SEND_FAILED;
    }
}

static int bio_recv(void *ctx, unsigned char *buf, size_t len) {
    tls_t *t = ctx;
    while(1) {
        long n = recv(t->fd, buf, len, 0);
        if(n >= 0)
            return (int) n;
        if(errno == EINTR)
            continue;
        if(errno == EAGAIN)
            return MBEDTLS_ERR_SSL_WANT_READ;
        return errno == ECONNRESET ? MBEDTLS_ERR_NET_CONN_RESET : MBEDTLS_ERR_NET_RECV_FAILED;
    }
}

tls_t *tls_connect(int fd, const char *host, const tls_options_t *opt, char *err, size_t errlen) {
    static const tls_options_t none;
    char dummy[8];
    if(err == NULL || errlen == 0) {
        err = dummy;
        errlen = sizeof(dummy);
    }
    err[0] = 0;
    if(opt == NULL)
        opt = &none;
    if(init_once(err, errlen) < 0)
        return NULL;
    if(!opt->insecure && load_ca(opt->ca_file ? opt->ca_file : TLS_CA_BUNDLE, err, errlen) < 0)
        return NULL;
    tls_t *t = calloc(1, sizeof(*t));
    if(t == NULL) {
        snprintf(err, errlen, "out of memory");
        return NULL;
    }
    t->fd = fd;
    mbedtls_ssl_init(&t->ssl);
    mbedtls_ssl_config_init(&t->conf);
    int r = mbedtls_ssl_config_defaults(&t->conf, MBEDTLS_SSL_IS_CLIENT, MBEDTLS_SSL_TRANSPORT_STREAM,
                                        MBEDTLS_SSL_PRESET_DEFAULT);
    if(r) {
        set_err(err, errlen, "config", r);
        goto fail;
    }
    mbedtls_ssl_conf_rng(&t->conf, mbedtls_ctr_drbg_random, &drbg);
    if(opt->insecure) {
        mbedtls_ssl_conf_authmode(&t->conf, MBEDTLS_SSL_VERIFY_NONE);
    } else {
        mbedtls_ssl_conf_authmode(&t->conf, MBEDTLS_SSL_VERIFY_REQUIRED);
        mbedtls_ssl_conf_ca_chain(&t->conf, &ca_chain, NULL);
    }
    if(opt->alpn) {
        t->alpn[0] = opt->alpn;
        t->alpn[1] = NULL;
        mbedtls_ssl_conf_alpn_protocols(&t->conf, t->alpn);
    }
    if((r = mbedtls_ssl_setup(&t->ssl, &t->conf)) != 0) {
        set_err(err, errlen, "setup", r);
        goto fail;
    }
    // SNI and the name the certificate must carry (an IP address: its IP SANs)
    if((r = mbedtls_ssl_set_hostname(&t->ssl, host)) != 0) {
        set_err(err, errlen, "host name", r);
        goto fail;
    }
    mbedtls_ssl_set_bio(&t->ssl, t, bio_send, bio_recv, NULL);
    while((r = mbedtls_ssl_handshake(&t->ssl)) != 0) {
        if(r == MBEDTLS_ERR_SSL_WANT_READ || r == MBEDTLS_ERR_SSL_WANT_WRITE)
            continue;
        uint32_t flags = mbedtls_ssl_get_verify_result(&t->ssl);
        if(r == MBEDTLS_ERR_X509_CERT_VERIFY_FAILED && flags) {
            char info[256];
            mbedtls_x509_crt_verify_info(info, sizeof(info), "", flags);
            // One line: the first reason
            char *nl = strchr(info, '\n');
            if(nl)
                *nl = 0;
            snprintf(err, errlen, "certificate of %s not trusted: %s", host, info);
        } else {
            set_err(err, errlen, "handshake", r);
        }
        goto fail;
    }
    return t;
fail:
    mbedtls_ssl_free(&t->ssl);
    mbedtls_ssl_config_free(&t->conf);
    free(t);
    return NULL;
}

long tls_read(tls_t *t, void *buf, size_t len) {
    while(1) {
        int r = mbedtls_ssl_read(&t->ssl, buf, len);
        if(r >= 0)
            return r;
        if(r == MBEDTLS_ERR_SSL_WANT_READ || r == MBEDTLS_ERR_SSL_WANT_WRITE)
            continue;
#ifdef MBEDTLS_ERR_SSL_RECEIVED_NEW_SESSION_TICKET
        if(r == MBEDTLS_ERR_SSL_RECEIVED_NEW_SESSION_TICKET)
            continue;
#endif
        // close_notify, or a server that just closes the socket after the body
        if(r == MBEDTLS_ERR_SSL_PEER_CLOSE_NOTIFY)
            return 0;
        set_err(t->err, sizeof(t->err), "read", r);
        return -1;
    }
}

long tls_write(tls_t *t, const void *buf, size_t len) {
    const unsigned char *p = buf;
    size_t done = 0;
    while(done < len) {
        int r = mbedtls_ssl_write(&t->ssl, p + done, len - done);
        if(r == MBEDTLS_ERR_SSL_WANT_READ || r == MBEDTLS_ERR_SSL_WANT_WRITE)
            continue;
        if(r < 0) {
            set_err(t->err, sizeof(t->err), "write", r);
            return -1;
        }
        done += (size_t) r;
    }
    return (long) done;
}

void tls_close(tls_t *t) {
    if(t == NULL)
        return;
    mbedtls_ssl_close_notify(&t->ssl);
    mbedtls_ssl_free(&t->ssl);
    mbedtls_ssl_config_free(&t->conf);
    explicit_bzero(t, sizeof(*t));
    free(t);
}

const char *tls_error(tls_t *t) {
    return t->err;
}

const char *tls_version(tls_t *t) {
    return mbedtls_ssl_get_version(&t->ssl);
}

const char *tls_cipher(tls_t *t) {
    return mbedtls_ssl_get_ciphersuite(&t->ssl);
}
