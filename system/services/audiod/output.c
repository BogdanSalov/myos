#include "audiod.h"

#include <errno.h>
#include <fcntl.h>
#include <sys/ioctl.h>
#include <unistd.h>

/* About 85 ms at 48 kHz: a pause is heard soon, a busy CPU is not. */
#define QUEUE_FRAMES (4 * MIX_FRAMES)

static int fd = -1;
static mx_handle_t handle = MX_HANDLE_INVALID;
static unsigned device_rate;

void output_stop(void) {
    if(fd < 0)
        return;
    mx_handle_close(handle);
    close(fd);
    fd = -1;
    handle = MX_HANDLE_INVALID;
    device_rate = 0;
}

/* The device plays 44.1 and 48 kHz: the one that keeps the stream's samples,
 * or is a simple fraction of its rate. */
static unsigned best_rate(unsigned rate) {
    return rate % 11025 == 0 ? 44100 : 48000;
}

mx_status_t output_start(unsigned rate, int sole) {
    unsigned want = best_rate(rate);
    if(fd >= 0 && (!sole || device_rate == want))
        return MX_OK;
    output_stop();
    fd = open(PCM_DEVICE, O_WRONLY | O_NONBLOCK | O_CLOEXEC);
    if(fd < 0)
        return -errno;
    pcm_format_t format = { want, MIX_CHANNELS };
    int rc = ioctl(fd, PCM_SET_FORMAT, &format);
    if(rc < 0 && errno == ENOTSUP) {
        format.rate = want == 44100 ? 48000 : 44100;
        rc = ioctl(fd, PCM_SET_FORMAT, &format);
    }
    uint32_t frames = QUEUE_FRAMES;
    mx_status_t st = rc < 0 || ioctl(fd, PCM_SET_BUFFER, &frames) < 0 ? -errno : MX_OK;
    if(st == MX_OK)
        st = mx_handle_from_fd(fd, MX_RIGHT_WAIT, &handle);
    if(st != MX_OK) {
        close(fd);
        fd = -1;
        return st;
    }
    device_rate = format.rate;
    return MX_OK;
}

unsigned output_rate(void) {
    return device_rate;
}

mx_handle_t output_handle(void) {
    return handle;
}

mx_status_t output_write(const float *block) {
    int16_t samples[MIX_FRAMES * MIX_CHANNELS];
    for(unsigned i = 0; i < MIX_FRAMES * MIX_CHANNELS; i++) {
        float v = block[i] * 32767.0f;
        v = v > 32767.0f ? 32767.0f : v < -32767.0f ? -32767.0f : v;
        samples[i] = (int16_t)(v < 0 ? v - 0.5f : v + 0.5f);
    }
    ssize_t n = write(fd, samples, sizeof(samples));
    return n == (ssize_t)sizeof(samples) ? MX_OK : n < 0 ? -errno : -EIO;
}

unsigned output_queued(void) {
    pcm_status_t status;
    return fd >= 0 && ioctl(fd, PCM_GET_STATUS, &status) == 0 ? status.queued : 0;
}

/* The driver keeps the volume, so a restarted audiod finds it as it was. */
mx_status_t output_volume(unsigned long request, pcm_volume_t *volume) {
    int device = open(PCM_DEVICE, O_RDONLY | O_CLOEXEC);
    if(device < 0)
        return -errno;
    mx_status_t st = ioctl(device, request, volume) < 0 ? -errno : MX_OK;
    close(device);
    return st;
}
