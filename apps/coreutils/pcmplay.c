#include "util.h"
#include <fcntl.h>
#include <pcm.h>
#include <unistd.h>

static unsigned char samples[16384];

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

static int read_wave(int fd, const unsigned char *header, pcm_format_t *format, uint64_t *bytes) {
    if(memcmp(header, "RIFF", 4) != 0 || memcmp(header + 8, "WAVE", 4) != 0)
        return -1;
    uint64_t end = (uint64_t)le32(header + 4) + 8;
    off_t file_end = lseek(fd, 0, SEEK_END);
    if(end < 12 || file_end < 0 || end > (uint64_t)file_end)
        return -1;

    unsigned char chunk[8], fields[16];
    uint64_t data_offset = 0;
    uint32_t data_size = 0;
    int have_format = 0;
    for(uint64_t pos = 12; pos < end;) {
        if(end - pos < sizeof(chunk) || lseek(fd, (off_t)pos, SEEK_SET) < 0 ||
           read_up_to(fd, chunk, sizeof(chunk)) != sizeof(chunk))
            return -1;
        uint32_t size = le32(chunk + 4);
        pos += sizeof(chunk);
        uint64_t padded = (uint64_t)size + (size & 1U);
        if(padded > end - pos)
            return -1;
        if(memcmp(chunk, "fmt ", 4) == 0) {
            if(have_format || size < sizeof(fields) ||
               read_up_to(fd, fields, sizeof(fields)) != sizeof(fields))
                return -1;
            format->channels = le16(fields + 2);
            format->rate = le32(fields + 4);
            if(le16(fields) != 1 || le16(fields + 14) != 16 ||
               (format->channels != 1 && format->channels != 2) ||
               (format->rate != 44100 && format->rate != 48000) ||
               le16(fields + 12) != format->channels * 2 ||
               le32(fields + 8) != format->rate * format->channels * 2)
                return -1;
            have_format = 1;
        } else if(memcmp(chunk, "data", 4) == 0) {
            if(data_offset || size == 0)
                return -1;
            data_offset = pos;
            data_size = size;
        }
        pos += padded;
    }
    if(!have_format || !data_offset || data_size % (format->channels * 2) ||
       lseek(fd, (off_t)data_offset, SEEK_SET) < 0)
        return -1;
    *bytes = data_size;
    return 0;
}

static int write_all(int fd, unsigned char *data, size_t bytes) {
    while(bytes) {
        ssize_t n = write(fd, data, bytes);
        if(n <= 0) {
            if(n == 0)
                errno = EIO;
            return -1;
        }
        data += n;
        bytes -= (size_t)n;
    }
    return 0;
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

    pcm_format_t format = {48000, 2};
    unsigned char header[12];
    ssize_t prefix = read_up_to(input, header, sizeof(header));
    const char *extension = strrchr(argv[1], '.');
    int raw = extension && strcmp(extension, ".raw") == 0;
    int wave = !raw && ((extension && strcmp(extension, ".wav") == 0) ||
                       (prefix >= 4 && memcmp(header, "RIFF", 4) == 0));
    uint64_t remaining = 0;
    int output = -1, result = 1;
    if(prefix < 0) {
        fail(argv[0], argv[1]);
        goto done;
    }
    if(wave && (prefix != sizeof(header) || read_wave(input, header, &format, &remaining) < 0)) {
        fprintf(stderr, "pcmplay: invalid WAV (requires 16-bit PCM, 44.1/48 kHz, mono/stereo)\n");
        goto done;
    }

    output = open(PCM_DEVICE, O_WRONLY);
    if(output < 0) {
        fail(argv[0], PCM_DEVICE);
        goto done;
    }
    if(wave && ioctl(output, PCM_SET_FORMAT, &format) < 0) {
        fail(argv[0], "PCM format");
        goto done;
    }

    size_t buffered = wave ? 0 : (size_t)prefix;
    if(buffered)
        memcpy(samples, header, buffered);
    for(;;) {
        size_t request = sizeof(samples) - buffered;
        if(wave && request > remaining)
            request = (size_t)remaining;
        ssize_t n = read_up_to(input, samples + buffered, request);
        if(n < 0) {
            fail(argv[0], argv[1]);
            goto done;
        }
        if(wave && (size_t)n != request) {
            fprintf(stderr, "pcmplay: truncated WAV samples\n");
            goto done;
        }
        if(wave)
            remaining -= (uint64_t)n;
        buffered += (size_t)n;
        if(buffered % (format.channels * 2)) {
            fprintf(stderr, "pcmplay: incomplete PCM frame\n");
            goto done;
        }
        if(write_all(output, samples, buffered) < 0) {
            fail(argv[0], PCM_DEVICE);
            goto done;
        }
        buffered = 0;
        if((wave && remaining == 0) || (!wave && (size_t)n < request))
            break;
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
