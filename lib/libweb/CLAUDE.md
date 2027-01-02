# libweb

The engine of the Web Browser. `include/web.h` is all a program sees: `web_engine_t` (network, cookies, cache, fonts, storage) and a `web_view_t` per tab with a thread of its own. Everything below runs on that thread unless its header says otherwise. Test: `make test T=webtest` (`system/tests/webtest`: pages that compare themselves with the results of other browsers).

From an address to pixels:

| Part | What |
|---|---|
| `network/` | `loader` (curl multi, one thread for all tabs, cache, cookies), `url` |
| `page/` | `view.c` the thread, its queue, history, requests to the program; `page.c` a document; `update.c` what has to be done again after a change (`WEB_DIRTY_*`): a few styles, boxes, or only a part of the picture; `load.c` files of the page; `parse.c` HTML with Lexbor, piece by piece; `input.c` mouse, keys, selection; `forms.c`, `dates.c` date fields; `shadow.c` shadow trees, dialogs and popovers; `media.c` films of a page; `moves.c` moving pictures; `snap.c` scroll snapping; `print.c` PDF |
| `style/` | `syntax` tokens, `calc()`, `var()`; `values` and `color`; `props.c` the table of properties: parse, apply, serialize; `selector`; `sheet` rules, `@media`, `@layer`, `@container`; `styler` the cascade; `reuse` styles that stay, and which ones a change of the DOM or a state marks (a new selector or pseudo-class has to be told to `watch_compound()`); `animate` and `mix` transitions and animations; `ua.c` the browser's own sheets (one more without a doctype); `kept.c` properties that scripts see but nothing draws |
| `layout/` | `build` boxes from the document; `flow`, `inline`, `flex`, `grid`, `table`; `geometry` what scripts ask |
| `text/` | `font.c`: which font draws a character, widths, glyphs (FreeType, HarfBuzz when built) |
| `paint/` | `paint` display list from boxes, in order of `z-index`; `box`, `text`, `svg`, `filter` draw; `path`, `raster` the rasterizer |
| `script/` | `core` QuickJS, events, jobs; `dom`, `cssom`, `canvas`, `net`, `keys` (WebCrypto), `storage`, `db` (IndexedDB, caches: files in the folder of the site), `ports` (messages, workers), `media`, `wasm`, `webgl` functions in C; `js/*.js` the web API itself |
| `media/` | sound and pictures of films; built as `libwebmedia.so` after `make ffmpeg`. `media` what `page/media.c` calls, `demux` and `decode` FFmpeg, `tracks` packets in memory (also those of Media Source) |
| `gl/` | WebGL on the processor: `state`, `draw`, `texture`; shaders: `lex`, `compile`, `run` (`GL_LANES` points at once) |
| `wasm/` | `compile` checks a module and makes its own code, `run` executes it |
| `security/` | `csp`: Content-Security-Policy and `integrity` |

- A `web_page_t` is one document; frames are pages with `up`. Lexbor nodes are never freed before their document; `node->user` is the `web_extra_t` of the page.
- **A new CSS property:** out of the table of `kept.c`; a field in `css_style_t` (`css.h`), a line in the tables of `props.c`; then layout or paint reads it.
- **A new web API:** JavaScript in `script/js/`. `N` are the functions of C (`FN(name)` in `script/*.c` and the list at the end of that file), `H` the hooks C calls. The files are compiled together when libweb is built into a page (`.incbin`), so every name is shared: `base.js` first.
- Styles live in the arena of a tree and go with it. What is remembered between trees compares `arena.serial`, not its address.
- Patches of Lexbor and QuickJS: their `port.sh`.
- Feature detection of sites must get the truth: what is not there isn't defined, and `navigator` names MyOS.
