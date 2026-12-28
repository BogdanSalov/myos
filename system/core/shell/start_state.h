#ifndef SHELL_START_STATE_H
#define SHELL_START_STATE_H
#include <app.h>

#define START_HISTORY_MAX 16
typedef struct {
    char favorites[START_HISTORY_MAX][APP_ID_MAX];
    char recent[START_HISTORY_MAX][APP_ID_MAX];
    unsigned favorite_count, recent_count;
} start_state_t;

int start_state_favorite(const start_state_t *, const char *id);
/* Returns -1 if full or invalid, 0 if removed, 1 if added. */
int start_state_toggle(start_state_t *, const char *id);
void start_state_launched(start_state_t *, const char *id);
/* Favorites survive sessions for a normal user's absolute HOME.
 * Recent launches are session-local. Missing file is not an error. */
int start_state_load(start_state_t *, const char *home);
int start_state_save(const start_state_t *, const char *home);
/* Match whitespace-separated ASCII-case-insensitive terms in name, ID or categories. */
int start_search_matches(const app_entry_t *, const char *query);
#endif
