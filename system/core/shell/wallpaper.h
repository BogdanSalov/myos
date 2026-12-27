#ifndef SHELL_WALLPAPER_H
#define SHELL_WALLPAPER_H

#include <image.h>
#include <stddef.h>

/* The settings of the desktop (/config/shell/shell.cfg) and its picture, for the
 * shell and the login screen (core/greeter). */

/* The value of key: 1, or 0 if there is none (or it doesn't fit). */
int shell_setting(const char *key, char *out, size_t size);
/* The picture that is configured; none (rgba NULL) if it can't be read. */
void wallpaper_load(image_t *out);

#endif
