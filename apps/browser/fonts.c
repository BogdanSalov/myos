/* The installed fonts for libweb: fontd gives each file as a read-only VMO,
 * the same memory in every program. Interface: browser.h. */
#include "browser.h"
#include <font.h>
#include <stdlib.h>
#include <string.h>

/* The first font is what libweb uses when a page names none: an ordinary upright one */
static int plain(const char *name) {
    static const char *const special[] = {"Bold", "Italic", "Oblique", "Mono", "Serif", "Light", "Condensed", "Emoji", "Symbol"};
    for(size_t i = 0; i < sizeof(special) / sizeof(special[0]); i++)
        if(strstr(name, special[i]))
            return 0;
    return 1;
}

size_t browser_fonts(web_font_file_t **out) {
    font_client_t client;
    mx_handle_t registry = MX_HANDLE_INVALID;
    web_font_file_t *fonts = NULL;
    size_t count = 0;
    int first = 0;
    *out = NULL;
    if(mx_svc_root(&registry) != MX_OK)
        return 0;
    if(font_connect(registry, &client) != MX_OK)    /* the registry stays open: it is the program's only one */
        return 0;
    for(uint32_t start = 0; start != UINT32_MAX;) {
        font_info_t page[FONT_PAGE_SIZE];
        uint32_t n = 0, total = 0, next = UINT32_MAX;
        if(font_list(&client, start, page, FONT_PAGE_SIZE, &n, &total, &next) != MX_OK || !n)
            break;
        web_font_file_t *more = realloc(fonts, (count + n) * sizeof(*fonts));
        if(!more)
            break;
        fonts = more;
        for(uint32_t i = 0; i < n; i++) {
            mx_handle_t vmo;
            uint64_t size = 0;
            void *data = NULL;
            if(font_open(&client, page[i].id, &vmo, NULL) != MX_OK)
                continue;
            if(mx_vmo_get_size(vmo, &size) == MX_OK && size &&
               mx_vmo_map(vmo, 0, 0, size, MX_VM_PERM_READ, &data) == MX_OK) {
                fonts[count] = (web_font_file_t){.data = data, .size = (size_t)size};
                if(!first && plain(page[i].name)) {
                    web_font_file_t f = fonts[count];
                    fonts[count] = fonts[0];
                    fonts[0] = f;
                    first = 1;
                }
                count++;
            }
            mx_handle_close(vmo);
        }
        start = next;
    }
    font_disconnect(&client);
    *out = fonts;
    return count;
}
