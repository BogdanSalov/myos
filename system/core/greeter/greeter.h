#ifndef GREETER_H
#define GREETER_H

#include <auth.h>

/*
 * The login screen (screen.c), over the channel gui to a compositor that has this
 * program as its shell. Asks until somebody logs in: 0 with the user and the
 * subject (the caller's handle), -1 when the compositor or authd is gone.
 * first: the uid of the account that is chosen at the start
 */
int screen_login(mx_handle_t gui, uint32_t first, auth_user_t *user, mx_handle_t *subject);

#endif
