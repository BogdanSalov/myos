#ifndef WEB_SVG_INTERNAL_H
#define WEB_SVG_INTERNAL_H
#include <gd_rgba.h>
int web_svg_decode(const void *,size_t,size_t,gd_rgba_t *);
int web_svg_decode_styled(const void *,size_t,size_t,gd_rgba_t *,uint32_t,const char *,const char *);
#endif
