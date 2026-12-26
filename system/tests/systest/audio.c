/*
 * systest: sound: streams of audiod (lib/libaudio, system/services/audiod) and what it
 * needs from /dev/pcm0 (kernel/drivers/audio/intel_hda.c). QEMU needs -device
 * intel-hda -device hda-output (test/run-test.sh has it); without a device
 * nothing is checked. "systest audio" runs only this.
 */

#include <stdio.h>
#include <string.h>
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <unistd.h>
#include <sys/ioctl.h>
#include <pcm.h>
#include <audio_stream.h>

static int64_t ms_since(mx_time_t start) {
    return (mx_clock_get_monotonic() - start) / 1000000;
}

static audio_stream_t *stream(uint32_t rate, uint32_t channels, uint32_t sample) {
    audio_format_t f = { rate, channels, sample, rate };
    audio_stream_t *s = NULL;
    return audio_stream_open(&f, "systest", &s) == MX_OK ? s : NULL;
}

static void test_streams(void (*check)(char *what, int ok)) {
    static float tone[48000 / 2 * 2];
    static int16_t low[22050 / 2];
    for(int i = 0; i < 24000; i++)
        tone[2 * i] = tone[2 * i + 1] = i % 96 < 48 ? 0.05f : -0.05f;

    audio_stream_t *a = stream(48000, 2, AUDIO_SAMPLE_F32), *b = stream(22050, 1, AUDIO_SAMPLE_S16);
    check("audio: two streams open", a && b);
    if(!a || !b)
        return;
    mx_time_t t = mx_clock_get_monotonic();
    check("audio: both take half a second at once",
          audio_stream_write(a, tone, 24000) == 24000 && audio_stream_write(b, low, 11025) == 11025);
    check("audio: start", audio_stream_start(a) == MX_OK && audio_stream_start(b) == MX_OK);
    int drained = audio_stream_drain(a) == MX_OK && audio_stream_drain(b) == MX_OK;
    int64_t took = ms_since(t);
    check("audio: streams of two rates play together, in real time",
          drained && took >= 450 && took < 3000 && audio_stream_played(a) == 24000 &&
          audio_stream_played(b) == 11025);

    audio_stream_write(a, tone, 24000);
    while(audio_stream_played(a) < 24000 + 2000 && audio_stream_wait(a, MX_SEC(2)) == MX_OK)
        ;
    check("audio: pause", audio_stream_pause(a) == MX_OK);
    usleep(300 * 1000);         /* what the device still had */
    uint64_t at = audio_stream_played(a);
    usleep(200 * 1000);
    check("audio: a paused stream keeps its place", at > 24000 && at < 48000 && audio_stream_played(a) == at);
    check("audio: flush empties the ring", audio_stream_flush(a) == MX_OK &&
          audio_stream_room(a) == 48000 && audio_stream_played(a) == 48000);
    audio_stream_close(a);
    audio_stream_close(b);
}

static void test_device(void (*check)(char *what, int ok)) {
    static int16_t silence[1024 * 2];
    int fd;
    /* audiod closes it a second after the last sound */
    for(int i = 0; (fd = open(PCM_DEVICE, O_WRONLY | O_NONBLOCK)) < 0 && errno == EBUSY && i < 50; i++)
        usleep(100 * 1000);
    check("pcm: audiod gives the device back", fd >= 0);
    if(fd < 0)
        return;
    uint32_t frames = 4096;
    pcm_status_t status = {0};
    struct pollfd p = { fd, POLLOUT, 0 };
    int blocks = 0, room = ioctl(fd, PCM_SET_BUFFER, &frames) == 0 && poll(&p, 1, 0) == 1;
    while(blocks < 20 && write(fd, silence, sizeof(silence)) == (ssize_t)sizeof(silence))
        blocks++;
    int full = errno == EAGAIN;
    ioctl(fd, PCM_GET_STATUS, &status);
    check("pcm: PCM_SET_BUFFER bounds what is queued", room && full && blocks >= 4 && blocks < 8 &&
          status.queued > 0 && status.queued <= 4096);
    check("pcm: POLLOUT when a block was played", poll(&p, 1, 1000) == 1 && (p.revents & POLLOUT) &&
          write(fd, silence, sizeof(silence)) == (ssize_t)sizeof(silence));
    close(fd);
}

void test_audio(void (*check)(char *what, int ok)) {
    if(access(PCM_DEVICE, F_OK) != 0) {
        printf("no %s: sound is not tested\n", PCM_DEVICE);
        return;
    }
    test_streams(check);
    test_device(check);
}
