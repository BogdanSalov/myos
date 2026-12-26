#include "media_format.h"

#include <stdlib.h>
#include <string.h>
#include <strings.h>

#define TAG_MAX (32u << 20)     /* of an ID3v2 tag: mostly the cover */
#define TEXT_MAX 4096u

/* --- Text ---------------------------------------------------------------- */

static int utf8_put(char *out, size_t at, uint32_t c) {
    char u[4];
    int n = c < 0x80 ? 1 : c < 0x800 ? 2 : c < 0x10000 ? 3 : 4;
    if(at + n >= MEDIA_TAG_SIZE)
        return 0;
    static const uint8_t lead[] = { 0, 0, 0xC0, 0xE0, 0xF0 };
    for(int i = n - 1; i > 0; i--, c >>= 6)
        u[i] = (char)(0x80 | (c & 0x3F));
    u[0] = (char)(lead[n] | c);
    memcpy(out + at, u, n);
    return n;
}

static int utf8_valid(const uint8_t *s, size_t n) {
    for(size_t i = 0; i < n;) {
        int more = s[i] < 0x80 ? 0 : (s[i] & 0xE0) == 0xC0 && s[i] >= 0xC2 ? 1 :
                   (s[i] & 0xF0) == 0xE0 ? 2 : (s[i] & 0xF8) == 0xF0 && s[i] < 0xF5 ? 3 : -1;
        if(more < 0 || i + more >= n + (more == 0))
            return 0;
        for(int k = 1; k <= more; k++)
            if((s[i + k] & 0xC0) != 0x80)
                return 0;
        i += more + 1;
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

/* Tags have no field for "Windows-1251", so such files claim to be Latin-1. In
 * Cyrillic text the letters above 0x80 stand side by side, in Western alone */
static int looks_cyrillic(const uint8_t *s, size_t n) {
    unsigned pairs = 0, high = 0;
    for(size_t i = 0; i < n; i++) {
        high += s[i] >= 0x80;
        pairs += i > 0 && s[i] >= 0x80 && s[i - 1] >= 0x80;
    }
    return pairs * 2 >= high && pairs > 0;
}

/* Ends the text and drops spaces after it */
static void finish(char *out, size_t at) {
    while(at > 0 && (out[at - 1] == ' ' || out[at - 1] == '\n' || out[at - 1] == '\r'))
        at--;
    out[at] = 0;
}

static uint32_t printable(uint32_t c) {
    return c < 0x20 || c == 0x7F ? ' ' : c;
}

void tags_set_text(char out[MEDIA_TAG_SIZE], const uint8_t *s, size_t n) {
    const uint8_t *end = memchr(s, 0, n);
    if(end)
        n = (size_t)(end - s);
    size_t at = 0;
    if(utf8_valid(s, n)) {
        /* Cut between characters */
        size_t keep = n < MEDIA_TAG_SIZE ? n : MEDIA_TAG_SIZE - 1;
        while(keep < n && keep > 0 && (s[keep] & 0xC0) == 0x80)
            keep--;
        for(; at < keep; at++)
            out[at] = (char)(s[at] < 0x80 ? printable(s[at]) : s[at]);
    } else {
        int cyrillic = looks_cyrillic(s, n);
        for(size_t i = 0; i < n; i++) {
            uint32_t c = s[i];
            if(cyrillic && c >= 0x80)
                c = c >= 0xC0 ? c - 0xC0 + 0x410 : cp1251[c - 0x80];
            int k = utf8_put(out, at, printable(c));
            if(!k)
                break;
            at += k;
        }
    }
    finish(out, at);
}

static void set_utf16(char out[MEDIA_TAG_SIZE], const uint8_t *s, size_t n, int big) {
    size_t at = 0;
    if(n >= 2 && ((s[0] == 0xFF && s[1] == 0xFE) || (s[0] == 0xFE && s[1] == 0xFF))) {
        big = s[0] == 0xFE;
        s += 2;
        n -= 2;
    }
    for(size_t i = 0; i + 1 < n; i += 2) {
        uint32_t c = big ? (uint32_t)s[i] << 8 | s[i + 1] : le16(s + i);
        if(c == 0)
            break;
        if(c >= 0xD800 && c < 0xDC00 && i + 3 < n) {
            uint32_t low = big ? (uint32_t)s[i + 2] << 8 | s[i + 3] : le16(s + i + 2);
            if(low >= 0xDC00 && low < 0xE000) {
                c = 0x10000 + ((c - 0xD800) << 10) + (low - 0xDC00);
                i += 2;
            }
        }
        if(c >= 0xD800 && c < 0xE000)
            c = 0xFFFD;
        int k = utf8_put(out, at, printable(c));
        if(!k)
            break;
        at += k;
    }
    finish(out, at);
}

static void set_once(char out[MEDIA_TAG_SIZE], const uint8_t *s, size_t n) {
    if(!out[0])
        tags_set_text(out, s, n);
}

void tags_set_cover(media_t *m, uint8_t *data, size_t n) {
    if(m->cover || !data) {
        free(data);
        return;
    }
    m->cover = data;
    m->info.cover_size = n;
}

/* --- ID3v2 --------------------------------------------------------------- */

static uint32_t syncsafe(const uint8_t *p) {
    return (uint32_t)(p[0] & 0x7F) << 21 | (uint32_t)(p[1] & 0x7F) << 14 |
           (uint32_t)(p[2] & 0x7F) << 7 | (p[3] & 0x7F);
}

/* Unsynchronisation: a 0 was put after each 0xFF */
static uint32_t resync(uint8_t *data, uint32_t n) {
    uint32_t out = 0;
    for(uint32_t i = 0; i < n; i++) {
        data[out++] = data[i];
        if(data[i] == 0xFF && i + 1 < n && data[i + 1] == 0)
            i++;
    }
    return out;
}

static void frame_text(char out[MEDIA_TAG_SIZE], const uint8_t *data, uint32_t n) {
    if(n < 2 || out[0])
        return;
    if(data[0] == 1 || data[0] == 2)
        set_utf16(out, data + 1, n - 1, data[0] == 2);
    else
        tags_set_text(out, data + 1, n - 1);
}

static unsigned frame_number(const uint8_t *data, uint32_t n) {
    char text[MEDIA_TAG_SIZE] = "";
    frame_text(text, data, n);
    return (unsigned)strtoul(text, NULL, 10);
}

/* APIC: encoding, MIME type, 0, kind, description, 0, picture. PIC (v2.2) has
 * three letters instead of the type */
static void frame_picture(media_t *m, const uint8_t *data, uint32_t n, int old) {
    uint32_t at = 1;
    if(old) {
        at += 3;
    } else {
        while(at < n && data[at])
            at++;
        at++;
    }
    at++;                       /* the kind: front cover, artist... */
    if(at >= n)
        return;
    if(data[0] == 1 || data[0] == 2) {
        while(at + 1 < n && (data[at] || data[at + 1]))
            at += 2;
        at += 2;
    } else {
        while(at < n && data[at])
            at++;
        at++;
    }
    if(at >= n || m->cover)
        return;
    uint8_t *copy = malloc(n - at);
    if(copy)
        memcpy(copy, data + at, n - at);
    tags_set_cover(m, copy, n - at);
}

static void id3v2_frame(media_t *m, const char *id, const uint8_t *data, uint32_t n) {
    media_info_t *info = &m->info;
    if(!strncmp(id, "TIT2", 4) || !strncmp(id, "TT2", 4))
        frame_text(info->title, data, n);
    else if(!strncmp(id, "TPE1", 4) || !strncmp(id, "TP1", 4))
        frame_text(info->artist, data, n);
    else if(!strncmp(id, "TALB", 4) || !strncmp(id, "TAL", 4))
        frame_text(info->album, data, n);
    else if(!strncmp(id, "TRCK", 4) || !strncmp(id, "TRK", 4))
        info->track = frame_number(data, n);
    else if(!strncmp(id, "TYER", 4) || !strncmp(id, "TDRC", 4) || !strncmp(id, "TYE", 4))
        info->year = frame_number(data, n);
    else if((!strncmp(id, "APIC", 4) || !strncmp(id, "PIC", 4)) && !(m->flags & MEDIA_INFO_ONLY))
        frame_picture(m, data, n, id[3] == 0);
}

uint64_t tags_read_id3v2(media_t *m, uint64_t offset) {
    uint8_t h[10];
    if(source_seek(m, offset) != MEDIA_OK || source_read(m, h, 10) != 10 ||
       memcmp(h, "ID3", 3) != 0 || h[3] < 2 || h[3] > 4 || ((h[6] | h[7] | h[8] | h[9]) & 0x80))
        return 0;
    int version = h[3];
    uint32_t size = syncsafe(h + 6);
    uint64_t whole = 10 + (uint64_t)size + (h[5] & 0x10 ? 10 : 0);
    if(offset + 10 + size > m->size || size > TAG_MAX)
        return whole;
    uint32_t head = version == 2 ? 6 : 10;
    int whole_resync = (h[5] & 0x80) && version < 4;
    uint8_t *data = NULL;
    uint32_t room = 0;
    uint64_t at = 0;
    if(whole_resync) {
        /* Sizes count bytes without the zeros: the tag at once */
        data = malloc(size ? size : 1);
        if(!data || source_read(m, data, size) != size) {
            free(data);
            return whole;
        }
        size = resync(data, size);
    }
    if((h[5] & 0x40) && version > 2 && size >= 4) {     /* the extended header */
        uint8_t e[4];
        if(data)
            memcpy(e, data, 4);
        else if(source_read(m, e, 4) != 4)
            return whole;
        at = version == 4 ? syncsafe(e) : be32(e) + 4ULL;
    }
    uint8_t *frame = NULL;
    while(at + head < size) {
        uint8_t f[10];
        if(data)
            memcpy(f, data + at, head);
        else if(source_seek(m, offset + 10 + at) != MEDIA_OK || source_read(m, f, head) != head)
            break;
        if(f[0] < 'A' || f[0] > 'Z')
            break;              /* padding */
        char id[5] = { (char)f[0], (char)f[1], (char)f[2], version == 2 ? 0 : (char)f[3], 0 };
        uint32_t n = version == 2 ? be24(f + 3) : version == 3 ? be32(f + 4) : syncsafe(f + 4);
        at += head;
        if(n > size - at)
            break;
        unsigned flags = version == 2 ? 0 : f[9];
        int packed = version == 4 ? flags & 0x0C : flags & 0xC0;    /* compressed, encrypted */
        int wanted = id[0] == 'T' ? n <= TEXT_MAX : id[0] == 'A' || id[0] == 'P';
        if(n && wanted && !packed && !(id[0] != 'T' && (m->flags & MEDIA_INFO_ONLY))) {
            uint8_t *body = data ? data + at : NULL;
            if(!data) {
                if(n > room) {
                    uint8_t *more = realloc(frame, n);
                    if(!more)
                        break;
                    frame = more;
                    room = n;
                }
                if(source_read(m, frame, n) != n)
                    break;
                body = frame;
            }
            uint32_t length = n, skip = version == 4 && (flags & 1) ? 4 : 0;
            if(version == 4 && (flags & 2))
                length = resync(body, length);
            if(length > skip)
                id3v2_frame(m, id, body + skip, length - skip);
        }
        at += n;
    }
    free(frame);
    free(data);
    return whole;
}

/* --- ID3v1 --------------------------------------------------------------- */

void tags_read_id3v1(media_t *m) {
    uint8_t t[128];
    if(m->size < 128 || source_seek(m, m->size - 128) != MEDIA_OK ||
       source_read(m, t, 128) != 128 || memcmp(t, "TAG", 3) != 0)
        return;
    set_once(m->info.title, t + 3, 30);
    set_once(m->info.artist, t + 33, 30);
    set_once(m->info.album, t + 63, 30);
    if(!m->info.year) {
        char year[5];
        memcpy(year, t + 93, 4);
        year[4] = 0;
        m->info.year = (unsigned)strtoul(year, NULL, 10);
    }
    if(!m->info.track && t[125] == 0)
        m->info.track = t[126];
}

/* --- Vorbis comments ----------------------------------------------------- */

void tags_vorbis_comment(media_t *m, const char *c, size_t n) {
    const char *equal = memchr(c, '=', n);
    if(!equal)
        return;
    size_t name = (size_t)(equal - c), length = n - name - 1;
    const uint8_t *value = (const uint8_t *)equal + 1;
    char number[16] = "";
    memcpy(number, value, length < 15 ? length : 15);
    #define IS(s) (name == sizeof(s) - 1 && strncasecmp(c, s, name) == 0)
    if(IS("TITLE")) set_once(m->info.title, value, length);
    else if(IS("ARTIST")) set_once(m->info.artist, value, length);
    else if(IS("ALBUM")) set_once(m->info.album, value, length);
    else if(IS("TRACKNUMBER")) m->info.track = (unsigned)strtoul(number, NULL, 10);
    else if(IS("DATE") || IS("YEAR")) m->info.year = (unsigned)strtoul(number, NULL, 10);
    #undef IS
}
