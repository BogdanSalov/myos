#include "subtitles.h"

#include <libavutil/avstring.h>
#include <libavutil/mem.h>
#include <stdlib.h>
#include <string.h>

#define FOREVER INT64_MAX

static void free_item(subtitle_t *s) {
    free(s->text);
    free(s->rgba);
    *s = (subtitle_t){0};
}

void subtitles_clear(subtitles_t *s) {
    for(int i = 0; i < s->count; i++)
        free_item(&s->item[i]);
    free(s->item);
    *s = (subtitles_t){0};
}

/* Takes what item points to */
static void add(subtitles_t *s, subtitle_t item) {
    if(s->count == s->capacity) {
        int capacity = s->capacity ? s->capacity * 2 : 64;
        subtitle_t *more = realloc(s->item, (size_t)capacity * sizeof(*more));
        if(!more) {
            free_item(&item);
            return;
        }
        s->item = more;
        s->capacity = capacity;
    }
    int at = s->count++;
    while(at > 0 && s->item[at - 1].start > item.start) {
        s->item[at] = s->item[at - 1];
        at--;
    }
    s->item[at] = item;
}

/* --- Text ----------------------------------------------------------------- */

/* The text of an ASS event without its styles: "{\i1}Hello{\i0}\NYou" */
static char *plain_text(const char *ass) {
    /* ReadOrder, Layer, Style, Name, three margins and Effect stand before it */
    for(int commas = 0; commas < 8; commas++) {
        ass = strchr(ass, ',');
        if(!ass)
            return NULL;
        ass++;
    }
    char *text = malloc(strlen(ass) + 1), *out = text;
    int drawing = 0;            /* {\p1}: lines of a picture, not text */
    while(text && *ass) {
        const char *close;
        if(*ass == '{' && (close = strchr(ass, '}'))) {
            for(const char *p = ass; p < close; p++)
                if(p[0] == '\\' && p[1] == 'p' && av_isdigit(p[2]))
                    drawing = p[2] != '0';
            ass = close + 1;
        } else if(ass[0] == '\\' && (ass[1] == 'N' || ass[1] == 'n' || ass[1] == 'h')) {
            *out++ = ass[1] == 'h' ? ' ' : '\n';
            ass += 2;
        } else {
            if(!drawing && *ass != '\r')
                *out++ = *ass;
            ass++;
        }
    }
    if(!text)
        return NULL;
    while(out > text && (out[-1] == '\n' || out[-1] == ' '))
        out--;
    *out = 0;
    if(out == text) {
        free(text);
        return NULL;
    }
    return text;
}

static int is_utf8(const uint8_t *s, size_t n) {
    for(size_t i = 0; i < n;) {
        int more = s[i] < 0x80 ? 0 : (s[i] & 0xE0) == 0xC0 ? 1 : (s[i] & 0xF0) == 0xE0 ? 2 :
                   (s[i] & 0xF8) == 0xF0 ? 3 : -1;
        if(more < 0 || i + (size_t)more >= n + (more == 0))
            return 0;
        for(int k = 1; k <= more; k++)
            if((s[i + (size_t)k] & 0xC0) != 0x80)
                return 0;
        i += (size_t)more + 1;
    }
    return 1;
}

/* 0x80..0xBF of Windows-1251; from 0xC0 on it is the alphabet at U+0410 */
static const uint16_t cp1251[64] = {
    0x402, 0x403, 0x201A, 0x453, 0x201E, 0x2026, 0x2020, 0x2021,
    0x20AC, 0x2030, 0x409, 0x2039, 0x40A, 0x40C, 0x40B, 0x40F,
    0x452, 0x2018, 0x2019, 0x201C, 0x201D, 0x2022, 0x2013, 0x2014,
    0xFFFD, 0x2122, 0x459, 0x203A, 0x45A, 0x45C, 0x45B, 0x45F,
    0xA0, 0x40E, 0x45E, 0x408, 0xA4, 0x490, 0xA6, 0xA7,
    0x401, 0xA9, 0x404, 0xAB, 0xAC, 0xAD, 0xAE, 0x407,
    0xB0, 0xB1, 0x406, 0x456, 0x491, 0xB5, 0xB6, 0xB7,
    0x451, 0x2116, 0x454, 0xBB, 0x458, 0x405, 0x455, 0x457,
};

/* Old subtitle files are in the character set of somebody's Windows, and none says
 * which. The decoders take only UTF-8. NULL: it is that already */
static AVPacket *to_utf8(const AVPacket *in) {
    if(is_utf8(in->data, (size_t)in->size))
        return NULL;
    AVPacket *out = av_packet_alloc();
    if(!out || av_new_packet(out, in->size * 3) < 0 || av_packet_copy_props(out, in) < 0) {
        av_packet_free(&out);
        return NULL;
    }
    uint8_t *p = out->data;
    for(int i = 0; i < in->size; i++) {
        uint32_t c = in->data[i];
        if(c >= 0x80)
            c = c >= 0xC0 ? c - 0xC0 + 0x410 : cp1251[c - 0x80];
        if(c < 0x80) {
            *p++ = (uint8_t)c;
        } else if(c < 0x800) {
            *p++ = (uint8_t)(0xC0 | c >> 6);
            *p++ = (uint8_t)(0x80 | (c & 63));
        } else {
            *p++ = (uint8_t)(0xE0 | c >> 12);
            *p++ = (uint8_t)(0x80 | (c >> 6 & 63));
            *p++ = (uint8_t)(0x80 | (c & 63));
        }
    }
    av_shrink_packet(out, (int)(p - out->data));
    return out;
}

/* --- Pictures (Blu-ray, DVD, TV) ------------------------------------------- */

static uint8_t *to_rgba(const AVSubtitleRect *r) {
    uint8_t *rgba = malloc((size_t)r->w * (size_t)r->h * 4), *out = rgba;
    const uint32_t *palette = (const uint32_t *)r->data[1];
    for(int y = 0; rgba && y < r->h; y++) {
        const uint8_t *in = r->data[0] + (ptrdiff_t)y * r->linesize[0];
        for(int x = 0; x < r->w; x++, out += 4) {
            uint32_t c = palette[in[x]];        /* ARGB */
            out[0] = (uint8_t)(c >> 16);
            out[1] = (uint8_t)(c >> 8);
            out[2] = (uint8_t)c;
            out[3] = (uint8_t)(c >> 24);
        }
    }
    return rgba;
}

/* --- Decoding ------------------------------------------------------------- */

AVCodecContext *subtitles_open(const AVStream *stream) {
    const AVCodec *codec = avcodec_find_decoder(stream->codecpar->codec_id);
    AVCodecContext *c = codec ? avcodec_alloc_context3(codec) : NULL;
    if(c && (avcodec_parameters_to_context(c, stream->codecpar) < 0 ||
             (c->pkt_timebase = stream->time_base, avcodec_open2(c, codec, NULL)) < 0))
        avcodec_free_context(&c);
    return c;
}

void subtitles_decode(subtitles_t *s, AVCodecContext *c, AVPacket *packet, AVRational time_base, int64_t offset) {
    const AVCodecDescriptor *d = avcodec_descriptor_get(c->codec_id);
    int is_text = d && (d->props & AV_CODEC_PROP_TEXT_SUB), got = 0;
    AVPacket *converted = is_text ? to_utf8(packet) : NULL;
    AVSubtitle sub;
    int rc = avcodec_decode_subtitle2(c, &sub, &got, converted ? converted : packet);
    av_packet_free(&converted);
    if(rc < 0 || !got)
        return;
    int64_t time = packet->pts != AV_NOPTS_VALUE ? packet->pts : packet->dts;
    if(time == AV_NOPTS_VALUE) {
        avsubtitle_free(&sub);
        return;
    }
    time = av_rescale_q(time, time_base, AV_TIME_BASE_Q) - offset;
    int64_t start = time + (int64_t)sub.start_display_time * 1000, end = FOREVER;
    if(sub.end_display_time && sub.end_display_time != UINT32_MAX)
        end = time + (int64_t)sub.end_display_time * 1000;
    else if(packet->duration > 0)
        end = time + av_rescale_q(packet->duration, time_base, AV_TIME_BASE_Q);
    /* Pictures stay until the next ones come, or an empty set of them */
    for(int i = s->count - 1; !is_text && i >= 0; i--)
        if(s->item[i].end > start && s->item[i].start < start)
            s->item[i].end = start;
    for(unsigned i = 0; i < sub.num_rects; i++) {
        const AVSubtitleRect *r = sub.rects[i];
        subtitle_t item = { .start = start, .end = end };
        if(r->type == SUBTITLE_BITMAP) {
            if(r->w <= 0 || r->h <= 0 || !r->data[0] || !r->data[1])
                continue;
            item.rgba = to_rgba(r);
            item.x = r->x;
            item.y = r->y;
            item.width = r->w;
            item.height = r->h;
            item.of_width = c->width > 0 ? c->width : 720;
            item.of_height = c->height > 0 ? c->height : 576;
        } else if(r->ass) {
            item.text = plain_text(r->ass);
        }
        if(item.text || item.rgba)
            add(s, item);
    }
    avsubtitle_free(&sub);
}

int subtitles_load(subtitles_t *s, const char *path) {
    AVFormatContext *f = NULL;
    AVCodecContext *c = NULL;
    int rc = avformat_open_input(&f, path, NULL, NULL);
    if(rc < 0)
        return rc;
    int stream = av_find_best_stream(f, AVMEDIA_TYPE_SUBTITLE, -1, -1, NULL, 0);
    AVPacket *packet = av_packet_alloc();
    if(stream < 0 || !packet || !(c = subtitles_open(f->streams[stream]))) {
        rc = AVERROR_INVALIDDATA;
    } else {
        while(av_read_frame(f, packet) >= 0) {
            if(packet->stream_index == stream)
                subtitles_decode(s, c, packet, f->streams[stream]->time_base, 0);
            av_packet_unref(packet);
        }
        rc = s->count ? 0 : AVERROR_INVALIDDATA;
    }
    av_packet_free(&packet);
    avcodec_free_context(&c);
    avformat_close_input(&f);
    return rc;
}

/* --- What is shown -------------------------------------------------------- */

void subtitle_view_free(subtitle_view_t *v) {
    for(int i = 0; i < v->images; i++)
        free_item(&v->image[i]);
    v->images = 0;
    v->text[0] = 0;
}

void subtitles_at(const subtitles_t *s, int64_t time, subtitle_view_t *v) {
    char text[SUBTITLE_TEXT] = "";
    const subtitle_t *image[SUBTITLE_IMAGES];
    int images = 0;
    for(int i = 0; i < s->count && s->item[i].start <= time; i++) {
        const subtitle_t *item = &s->item[i];
        if(item->end <= time)
            continue;
        if(item->text) {
            if(text[0])
                av_strlcat(text, "\n", sizeof(text));
            av_strlcat(text, item->text, sizeof(text));
        } else if(images < SUBTITLE_IMAGES) {
            image[images++] = item;
        }
    }
    int same = !strcmp(text, v->text) && images == v->images;
    for(int i = 0; same && i < images; i++)
        same = image[i]->start == v->image[i].start && image[i]->x == v->image[i].x &&
               image[i]->y == v->image[i].y && image[i]->width == v->image[i].width;
    if(same)
        return;
    subtitle_view_free(v);
    v->serial++;
    memcpy(v->text, text, sizeof(text));
    for(int i = 0; i < images; i++) {
        subtitle_t copy = *image[i];
        size_t size = (size_t)copy.width * (size_t)copy.height * 4;
        copy.rgba = malloc(size);
        if(!copy.rgba)
            break;
        memcpy(copy.rgba, image[i]->rgba, size);
        v->image[v->images++] = copy;
    }
}
