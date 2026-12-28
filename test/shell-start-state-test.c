/* Host test of the Start menu state; no compositor or appd required. */
#include "start_state.h"
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

int main(void) {
    start_state_t s = {0};
    assert(start_state_toggle(&s, "music") == 1);
    assert(start_state_toggle(&s, "files") == 1);
    assert(start_state_favorite(&s, "music"));
    assert(start_state_toggle(&s, "music") == 0);
    assert(!start_state_favorite(&s, "music"));
    assert(start_state_toggle(&s, "invalid id") == -1);
    for(unsigned i = 0; i < START_HISTORY_MAX + 3; i++) {
        char id[32];
        snprintf(id, sizeof(id), "app%u", i);
        start_state_launched(&s, id);
    }
    assert(s.recent_count == START_HISTORY_MAX);
    assert(!strcmp(s.recent[0], "app18"));
    start_state_launched(&s, "app10");
    assert(!strcmp(s.recent[0], "app10") && !strcmp(s.recent[1], "app18"));
    app_entry_t app = {.id = "music", .name = "Music Player", .categories = "Audio;Video"};
    assert(start_search_matches(&app, "  PLAYER audio "));
    assert(start_search_matches(&app, "music VIDEO"));
    assert(!start_search_matches(&app, "music office"));
    assert(start_search_matches(&app, ""));
    char home[] = "/tmp/myos-start-XXXXXX";
    assert(mkdtemp(home));
    assert(start_state_save(&s, home) == 0);
    start_state_t loaded = {0};
    assert(start_state_load(&loaded, home) == 0);
    assert(loaded.favorite_count == 1 && start_state_favorite(&loaded, "files"));
    assert(loaded.recent_count == 0);
    char file[APP_TARGET_MAX];
    snprintf(file, sizeof(file), "%s/.shell-favorites", home);
    FILE *f = fopen(file, "w");
    assert(f);
    fputs("files\nfiles\ninvalid id\n", f);
    assert(fclose(f) == 0);
    assert(start_state_load(&loaded, home) == 0 && loaded.favorite_count == 1);
    assert(unlink(file) == 0 && rmdir(home) == 0);
    puts("shell-start-state: PASS");
    return 0;
}
