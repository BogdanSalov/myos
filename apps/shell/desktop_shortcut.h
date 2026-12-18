#ifndef SHELL_DESKTOP_SHORTCUT_H
#define SHELL_DESKTOP_SHORTCUT_H

#include <libsys.h>

int desktop_is_shortcut(const char *name);
mx_status_t desktop_open_shortcut(const char *path, mx_status_t (*open_path)(const char *));

#endif
