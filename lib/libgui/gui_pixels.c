#include <gui_pixels.h>
#include <string.h>

int gui_fb_is_xrgb(const fb_info_t *fb) {
    return fb->bytes_per_pixel == 4 && fb->red_pos == 16 &&
           fb->green_pos == 8 && fb->blue_pos == 0 &&
           fb->red_size == 8 && fb->green_size == 8 && fb->blue_size == 8;
}

uint32_t gui_fb_pack(const fb_info_t *fb, uint32_t rgb) {
    return ((((rgb >> 16) & 255) >> (8 - fb->red_size)) << fb->red_pos) |
           ((((rgb >> 8) & 255) >> (8 - fb->green_size)) << fb->green_pos) |
           (((rgb & 255) >> (8 - fb->blue_size)) << fb->blue_pos);
}

uint32_t gui_fb_read(const fb_info_t *fb, const uint8_t *pixel) {
    uint32_t value = 0;
    memcpy(&value, pixel, fb->bytes_per_pixel);
    uint32_t r = (value >> fb->red_pos) & ((1u << fb->red_size) - 1);
    uint32_t g = (value >> fb->green_pos) & ((1u << fb->green_size) - 1);
    uint32_t b = (value >> fb->blue_pos) & ((1u << fb->blue_size) - 1);
    return (r << (16 + 8 - fb->red_size)) |
           (g << (8 + 8 - fb->green_size)) | (b << (8 - fb->blue_size));
}

void gui_fb_fill(const fb_info_t *fb, uint8_t *dst, size_t count, uint32_t packed) {
    if(fb->bytes_per_pixel == 4 && (uintptr_t)dst % 4 == 0) {
        uint32_t *row = (uint32_t *)dst;
        for(size_t i = 0; i < count; i++) row[i] = packed;
    } else {
        for(size_t i = 0; i < count; i++, dst += fb->bytes_per_pixel)
            memcpy(dst, &packed, fb->bytes_per_pixel);
    }
}

void gui_fb_copy(const fb_info_t *fb, int xrgb, uint8_t *dst,
                 const uint32_t *src, size_t count) {
    if(xrgb) {
        memcpy(dst, src, count * sizeof(*src));
        return;
    }
    for(size_t i = 0; i < count; i++, dst += fb->bytes_per_pixel) {
        uint32_t packed = gui_fb_pack(fb, src[i]);
        memcpy(dst, &packed, fb->bytes_per_pixel);
    }
}

void gui_rgba_scale(gui_canvas_t *canvas, const fb_info_t *fb, uint8_t *target,
                    gui_rect_t dst, const uint8_t *rgba, uint32_t stride,
                    gui_rect_t src) {
    if(!rgba || dst.w <= 0 || dst.h <= 0 || src.w <= 0 || src.h <= 0 ||
       src.x < 0 || src.y < 0 || (uint64_t)src.x + src.w > stride)
        return;
    if(fb ? !target : (!canvas || !canvas->pixels || canvas->clip_depth < 1))
        return;
    gui_rect_t clip = fb ? (gui_rect_t){0, 0, fb->width, fb->height} :
                          canvas->clip_stack[canvas->clip_depth - 1];
    int x0 = dst.x > clip.x ? dst.x : clip.x;
    int y0 = dst.y > clip.y ? dst.y : clip.y;
    int64_t x1 = (int64_t)dst.x + dst.w, y1 = (int64_t)dst.y + dst.h;
    if(x1 > (int64_t)clip.x + clip.w) x1 = (int64_t)clip.x + clip.w;
    if(y1 > (int64_t)clip.y + clip.h) y1 = (int64_t)clip.y + clip.h;
    if(x0 >= x1 || y0 >= y1) return;

    int xrgb = !fb || gui_fb_is_xrgb(fb);
    size_t pitch = fb ? fb->pitch : (size_t)canvas->stride * 4;
    unsigned bpp = fb ? fb->bytes_per_pixel : 4;
    if(!fb) target = (uint8_t *)canvas->pixels;
    uint64_t offset = ((int64_t)x0 - dst.x) * src.w;
    uint64_t first = offset / dst.w, remainder = offset % dst.w;
    unsigned step = src.w / dst.w, fraction = src.w % dst.w;
    for(int y = y0; y < y1; y++) {
        size_t sy = src.y + ((int64_t)y - dst.y) * src.h / dst.h;
        const uint8_t *row = rgba + (sy * stride + src.x) * 4;
        uint8_t *out = target + y * pitch + (size_t)x0 * bpp;
        uint64_t sx = first, error = remainder;
        for(int x = x0; x < x1; x++, out += bpp) {
            const uint8_t *p = row + sx * 4;
            if(p[3]) {
                uint32_t rgb = (uint32_t)p[0] << 16 | (uint32_t)p[1] << 8 | p[2];
                if(p[3] != 255) {
                    uint32_t under;
                    if(xrgb) memcpy(&under, out, 4);
                    else under = gui_fb_read(fb, out);
                    unsigned a = p[3], inv = 255 - a;
                    unsigned r = (p[0] * a + ((under >> 16) & 255) * inv) / 255;
                    unsigned g = (p[1] * a + ((under >> 8) & 255) * inv) / 255;
                    unsigned b = (p[2] * a + (under & 255) * inv) / 255;
                    rgb = r << 16 | g << 8 | b;
                }
                if(!xrgb) rgb = gui_fb_pack(fb, rgb);
                memcpy(out, &rgb, bpp);
            }
            sx += step;
            error += fraction;
            if(error >= (unsigned)dst.w) { error -= dst.w; sx++; }
        }
    }
}
