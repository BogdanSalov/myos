# Initial search forms

Use `/system/tests/webtest/webtest` for deterministic form encoding, hidden
and disabled inputs, required fields, checkbox values, layout and rejection
of POST and cross-origin actions. Serve the existing browser fixture directory
with `python3 -m http.server 8080 --directory test/browser-fixture` and open
forms.html over HTTP. Enter a query, use the Search button or Enter, and
inspect the address bar. Test resize, scrolling, clipboard and switching tabs.

Native libgui text fields handle text/search/email/url/tel inputs and textarea
as a single line (including search-page textarea). Native buttons and checkboxes
are document children, clipped to the scroll viewport. Control state belongs
to the retained DOM document, not to the GUI widget. GET form submissions
use UTF-8 form URL encoding, include hidden values and checked boxes,
and replace the action query. No JavaScript required.

Limitations: same-origin HTTP(S) GET only, no POST, passwords, files, radio,
select, full multiline textarea, external form association, full validation,
JS value/event bindings, or complete CSP form-action enforcement. Unsupported
named controls block submission. Do not use for sensitive forms. 128 controls
per page, values and URLs bounded to 4095 bytes. Google compatibility is not
guaranteed: its actual markup and scripts may require additional APIs.
Target build and GUI validation are still required.
