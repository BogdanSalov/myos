#include "util.h"
#include <fcntl.h>
#include <sys/ioctl.h>
#include <pcm.h>
#include <unistd.h>

/* WAV files are converted here to what /dev/pcm0 takes: signed 16-bit,
 * mono or stereo, 44.1 or 48 kHz. Other rates are resampled linearly. */

#define WAV_PCM        1U
#define WAV_FLOAT      3U
#define WAV_EXTENSIBLE 0xfffeU
#define MAX_CHANNELS   8U
#define IN_FRAMES      1024U

typedef struct {
    unsigned format, channels, rate, bits, block;
} wav_info_t;

typedef struct {
    unsigned channels, in_rate, out_rate;
    uint64_t step, phase; /* input frames per output frame, 32.32 fixed point */
    int have_prev;
    int prev[2];
} resampler_t;

static unsigned char input_buf[IN_FRAMES * MAX_CHANNELS * 4];
static int16_t output_buf[8192];
static unsigned output_count;

static ssize_t read_up_to(int fd, void *buffer, size_t size) {
    unsigned char *data = buffer;
    size_t total = 0;
    while(total < size) {
        ssize_t n = read(fd, data + total, size - total);
        if(n < 0) {
            if(errno == EINTR)
                continue;
            return -1;
        }
        if(n == 0)
            break;
        total += (size_t)n;
    }
    return (ssize_t)total;
}

static uint32_t le32(const unsigned char *data) {
    return (uint32_t)data[0] | ((uint32_t)data[1] << 8) |
           ((uint32_t)data[2] << 16) | ((uint32_t)data[3] << 24);
}

static unsigned le16(const unsigned char *data) {
    return data[0] | ((unsigned)data[1] << 8);
}

static int parse_format(const unsigned char *fields, uint32_t size, wav_info_t *info) {
    info->format = le16(fields);
    info->channels = le16(fields + 2);
    info->rate = le32(fields + 4);
    info->block = le16(fields + 12);
    info->bits = le16(fields + 14);
    /* WAVE_FORMAT_EXTENSIBLE: the sub-format GUID starts with the real tag. */
    if(info->format == WAV_EXTENSIBLE) {
        if(size < 40)
            return -1;
        info->format = le16(fields + 24);
    }
    unsigned bytes = (info->bits + 7) / 8;
    if(info->channels == 0 || info->channels > MAX_CHANNELS ||
       info->rate < 4000 || info->rate > 192000 || info->block != info->channels * bytes)
        return -1;
    if(info->format == WAV_PCM)
        return (info->bits == 8 || info->bits == 16 || info->bits == 24 || info->bits == 32) ? 0 : -1;
    if(info->format == WAV_FLOAT)
        return (info->bits == 32 || info->bits == 64) ? 0 : -1;
    return -1;
}

/* Finds "fmt " and "data". Sizes written by streaming programs (0 or
 * 0xffffffff) and truncated files play up to the end of the file. */
static int read_wave(int fd, const unsigned char *header, wav_info_t *info, uint64_t *bytes) {
    if(memcmp(header, "RIFF", 4) != 0 || memcmp(header + 8, "WAVE", 4) != 0)
        return -1;
    off_t file_end = lseek(fd, 0, SEEK_END);
    if(file_end < 12)
        return -1;
    uint64_t end = (uint64_t)file_end;

    unsigned char chunk[8], fields[40];
    uint64_t data_offset = 0, data_size = 0;
    int have_format = 0;
    for(uint64_t pos = 12; pos + sizeof(chunk) <= end;) {
        if(lseek(fd, (off_t)pos, SEEK_SET) < 0 ||
           read_up_to(fd, chunk, sizeof(chunk)) != sizeof(chunk))
            return -1;
        uint64_t size = le32(chunk + 4);
        pos += sizeof(chunk);
        if(memcmp(chunk, "fmt ", 4) == 0) {
            size_t want = size < sizeof(fields) ? (size_t)size : sizeof(fields);
            if(have_format || size < 16 || read_up_to(fd, fields, want) != (ssize_t)want ||
               parse_format(fields, (uint32_t)size, info) < 0)
                return -1;
            have_format = 1;
        } else if(memcmp(chunk, "data", 4) == 0 && !data_offset) {
            data_offset = pos;
            data_size = (size == 0 || size == 0xffffffffU || size > end - pos) ? end - pos : size;
            if(have_format)
                break;
        }
        pos += size + (size & 1U);
    }
    if(!have_format || !data_offset || lseek(fd, (off_t)data_offset, SEEK_SET) < 0)
        return -1;
    *bytes = data_size - data_size % info->block;
    return 0;
}

static int write_all(int fd, void *buffer, size_t bytes) {
    unsigned char *data = buffer;
    while(bytes) {
        ssize_t n = write(fd, data, bytes);
        if(n <= 0) {
            if(n == 0)
                errno = EIO;
            if(n < 0 && errno == EINTR)
                continue;
            return -1;
        }
        data += n;
        bytes -= (size_t)n;
    }
    return 0;
}

static int flush_output(int fd) {
    int rc = write_all(fd, output_buf, output_count * sizeof(output_buf[0]));
    output_count = 0;
    return rc;
}

static int emit(int fd, const resampler_t *r, const int *frame) {
    if(output_count + r->channels > sizeof(output_buf) / sizeof(output_buf[0]) &&
       flush_output(fd) < 0)
        return -1;
    for(unsigned c = 0; c < r->channels; c++)
        output_buf[output_count++] = (int16_t)frame[c];
    return 0;
}

static int sample_16(const unsigned char *p, const wav_info_t *info) {
    if(info->format == WAV_FLOAT) {
        double v;
        if(info->bits == 32) {
            float f;
            memcpy(&f, p, sizeof(f));
            v = f;
        } else {
            memcpy(&v, p, sizeof(v));
        }
        if(!(v >= -1.0))
            v = v != v ? 0.0 : -1.0;
        if(v > 1.0)
            v = 1.0;
        return (int)(v * 32767.0);
    }
    switch(info->bits) {
    case 8: return ((int)p[0] - 128) << 8;
    case 16: return (int16_t)le16(p);
    case 24: return (int16_t)(p[1] | ((unsigned)p[2] << 8));
    default: return (int16_t)(p[2] | ((unsigned)p[3] << 8));
    }
}

/* One input frame: keep the first two channels (mono stays mono), then
 * interpolate the output frames that fall before it. */
static int push_frame(int fd, resampler_t *r, const unsigned char *p, const wav_info_t *info) {
    unsigned bytes = info->bits / 8;
    int frame[2];
    for(unsigned c = 0; c < r->channels; c++)
        frame[c] = sample_16(p + c * bytes, info);
    if(r->in_rate == r->out_rate)
        return emit(fd, r, frame);
    if(!r->have_prev) {
        memcpy(r->prev, frame, sizeof(frame));
        r->have_prev = 1;
        return 0;
    }
    while(r->phase < (1ULL << 32)) {
        int out[2];
        for(unsigned c = 0; c < r->channels; c++)
            out[c] = r->prev[c] + (int)(((int64_t)(frame[c] - r->prev[c]) * (int64_t)r->phase) >> 32);
        if(emit(fd, r, out) < 0)
            return -1;
        r->phase += r->step;
    }
    r->phase -= 1ULL << 32;
    memcpy(r->prev, frame, sizeof(frame));
    return 0;
}

static int set_format(int fd, resampler_t *r) {
    pcm_format_t format = { r->out_rate, r->channels };
    if(ioctl(fd, PCM_SET_FORMAT, &format) == 0)
        return 0;
    if(r->out_rate != 44100)
        return -1;
    /* The codec may not take 44.1 kHz: resample to 48 kHz. */
    format.rate = r->out_rate = 48000;
    return ioctl(fd, PCM_SET_FORMAT, &format);
}

int main(int argc, char **argv) {
    if(argc != 2) {
        fprintf(stderr, "Usage: pcmplay FILE.wav | FILE.raw\n");
        return 1;
    }
    int input = open(argv[1], O_RDONLY);
    if(input < 0) {
        fail(argv[0], argv[1]);
        return 1;
    }

    /* .raw = 48 kHz stereo signed 16-bit little-endian. */
    wav_info_t info = { WAV_PCM, 2, 48000, 16, 4 };
    unsigned char header[12];
    ssize_t prefix = read_up_to(input, header, sizeof(header));
    const char *extension = strrchr(argv[1], '.');
    int raw = extension && strcmp(extension, ".raw") == 0;
    int wave = !raw && ((extension && strcmp(extension, ".wav") == 0) ||
                       (prefix >= 4 && memcmp(header, "RIFF", 4) == 0));
    uint64_t remaining = ~(uint64_t)0;
    int output = -1, result = 1;
    if(prefix < 0) {
        fail(argv[0], argv[1]);
        goto done;
    }
    if(wave && (prefix != sizeof(header) || read_wave(input, header, &info, &remaining) < 0)) {
        fprintf(stderr, "pcmplay: unsupported WAV (needs PCM 8/16/24/32-bit or float, 1-8 channels)\n");
        goto done;
    }
    if(!wave && lseek(input, 0, SEEK_SET) < 0) {
        fail(argv[0], argv[1]);
        goto done;
    }

    resampler_t r = { .channels = info.channels > 2 ? 2 : info.channels, .in_rate = info.rate };
    r.out_rate = (info.rate == 48000 || info.rate % 11025 != 0) ? 48000 : 44100;

    output = open(PCM_DEVICE, O_WRONLY);
    if(output < 0) {
        fail(argv[0], PCM_DEVICE);
        goto done;
    }
    if(set_format(output, &r) < 0) {
        fail(argv[0], "PCM format");
        goto done;
    }
    r.step = ((uint64_t)r.in_rate << 32) / r.out_rate;

    for(;;) {
        size_t request = IN_FRAMES * info.block;
        if(request > remaining)
            request = (size_t)remaining;
        if(request == 0)
            break;
        ssize_t n = read_up_to(input, input_buf, request);
        if(n < 0) {
            fail(argv[0], argv[1]);
            goto done;
        }
        size_t frames = (size_t)n / info.block;
        for(size_t i = 0; i < frames; i++)
            if(push_frame(output, &r, input_buf + i * info.block, &info) < 0) {
                fail(argv[0], PCM_DEVICE);
                goto done;
            }
        remaining -= (uint64_t)n;
        if((size_t)n < request)
            break;
    }
    if(flush_output(output) < 0) {
        fail(argv[0], PCM_DEVICE);
        goto done;
    }
    if(ioctl(output, PCM_DRAIN, NULL) < 0) {
        fail(argv[0], "PCM drain");
        goto done;
    }
    result = 0;
done:
    if(output >= 0)
        close(output);
    close(input);
    return result;
}
