#include "util.h"
#include <audio_stream.h>
#include <media.h>
#include <unistd.h>

/* Plays music files (lib/libmedia) through audiod, one after another. A file named
 * .raw is 48 kHz stereo signed 16-bit little-endian. */

#define BLOCK_FRAMES 1024

static int failed(const char *path, const char *why) {
    fprintf(stderr, "pcmplay: %s: %s\n", path, why);
    return 1;
}

static mx_status_t finish(audio_stream_t *s, mx_status_t st) {
    if(st == MX_OK)
        st = audio_stream_drain(s);
    audio_stream_close(s);
    return st;
}

static mx_status_t start(uint32_t rate, uint32_t sample, audio_stream_t **s) {
    audio_format_t format = { rate, 2, sample, 0 };
    mx_status_t st = audio_stream_open(&format, "pcmplay", s);
    if(st == MX_OK && (st = audio_stream_start(*s)) != MX_OK)
        audio_stream_close(*s);
    return st;
}

static int play_raw(const char *path) {
    int fd = open(path, O_RDONLY);
    if(fd < 0)
        return failed(path, strerror(errno));
    int16_t block[BLOCK_FRAMES * 2];
    audio_stream_t *s;
    mx_status_t st = start(48000, AUDIO_SAMPLE_S16, &s);
    if(st == MX_OK) {
        ssize_t n;
        while(st == MX_OK && (n = read(fd, block, sizeof(block))) >= (ssize_t)sizeof(int16_t[2]))
            st = audio_stream_write_all(s, block, (uint32_t)(n / sizeof(int16_t[2])));
        st = finish(s, st);
    }
    close(fd);
    return st == MX_OK ? 0 : failed("audio", strerror(-st));
}

static int play(const char *path) {
    const char *extension = strrchr(path, '.');
    if(extension && strcmp(extension, ".raw") == 0)
        return play_raw(path);
    media_t *m;
    int rc = media_open(path, 0, &m);
    if(rc != MEDIA_OK)
        return failed(path, media_strerror(rc));
    float block[BLOCK_FRAMES * 2];
    audio_stream_t *s;
    mx_status_t st = start(media_info(m)->rate, AUDIO_SAMPLE_F32, &s);
    if(st == MX_OK) {
        while(st == MX_OK && (rc = media_read(m, block, BLOCK_FRAMES)) > 0)
            st = audio_stream_write_all(s, block, (uint32_t)rc);
        st = finish(s, st);
    }
    media_close(m);
    if(st != MX_OK)
        return failed("audio", strerror(-st));
    return rc < 0 ? failed(path, media_strerror(rc)) : 0;
}

int main(int argc, char **argv) {
    if(argc < 2) {
        fprintf(stderr, "Usage: pcmplay FILE...\nPlays:");
        for(int i = 0; media_format_name(i); i++)
            fprintf(stderr, " %s;", media_format_patterns(i));
        fprintf(stderr, " *.raw\n");
        return 1;
    }
    int result = 0;
    for(int i = 1; i < argc; i++)
        result |= play(argv[i]);
    return result;
}
