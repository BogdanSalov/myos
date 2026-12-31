# Browser rendering tests

Build and boot MyOS, then run `/system/tests/webtest/webtest`.

The deterministic fixture tests HTML parsing, CSS selectors (type, class, ID
and child combinators), specificity, !important, inline CSS, inline image
decoding, same-origin resource filtering, pixel layout, wrapping, and normal-flow
geometry. It does not contact external servers.

For the manual GUI test, run `python3 test/browser-fixture/make-image.py`, then serve `test/browser-fixture/` over HTTP from a host
reachable by MyOS (e.g. Python's `python3 -m http.server 8080 --directory test/browser-fixture`).
Open its URL in Browser, confirm styled text and inline BMP, resize, scroll,
and click the link. Test HTTP and HTTPS separately.

Scope: a normal-flow reader renderer, not a standards-complete CSS box tree.
Type/class/id/attribute selectors, descendant/child combinators, limited named
and hex colors, background-color, display and approximate px font sizes.
No media queries, CSS imports, JS, cross-origin automatic requests, CSS
redirects, image animation, or complete CSS box sizing/margins/padding.
Resources are loaded on the existing document worker, max 16 requests
(4 CSS), 2 MiB per response and 2 million decoded image pixels per document.
Each automatic request times out after 2.5 seconds. Local files never
automatically request resources. Unsupported or failed images keep alt text.

## Browser chrome and progressive navigation

Run Browser from the launcher or `/apps/browser/browser --javascript`. The compact `...` menu contains the previous File/Navigate/View commands; Ctrl+L selects the address, Enter navigates, Ctrl+R reloads, Ctrl+T/Ctrl+W manage tabs. Drag the vertical scrollbar thumb (including outside the document during capture) or click above/below it to page-scroll. Up to three tab jobs may load concurrently. Remote document parsing completes before passive image prefetch; cached resources are published atomically and refreshed without network I/O on the GUI thread. The status bar shows document-ready and background-image transfer durations in milliseconds (not compositor presentation time). Navigate away during image loading and verify cancellation and tab closure. Test with a long page containing a delayed image, then resize and switch tabs while the image loads. No full network cache across documents or standards-complete load-event scheduling is provided.
