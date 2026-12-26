/* What Mbed TLS asks the system for (mbedtls_myos_config.h) */
#include <errno.h>
#include <time.h>
#include <sys/random.h>
#include <mbedtls/entropy.h>
#include <mbedtls/platform_time.h>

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
        if(n == 0)
            return MBEDTLS_ERR_ENTROPY_SOURCE_FAILED;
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
