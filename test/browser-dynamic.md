# Experimental dynamic browser

Build MyOS normally. Run `/system/tests/jstest/jstest` and
`/system/tests/webtest/webtest` inside MyOS. The latter checks mutation of the
retained Lexbor DOM, wrapper identity, selector lookup, microtasks and rendering
after an explicit evaluation.

Open Browser normally for static browsing. For trusted test pages only, use
`/apps/browser/browser --javascript /path/to/test.html` or enable experimental
JS from View and reload. JavaScript is disabled by default: the renderer is not
process-isolated and the implementation is not a security boundary.

Resources: four parallel transfers, at most 32 cached resource responses per
navigation, 2 MiB each, 8 MiB document. Cookie jar is in memory per tab and
exact origin; redirects use a credential-free request. Passive HTTPS images
may be requested cross-origin without credentials or redirects if no CSP is
advertised. No general CORS, complete CSP, persistent HTTP cache or cookie
storage. CSP-bearing documents do not execute scripts. Cross-origin automatic
HTTP resources from HTTPS documents are rejected; full CSP enforcement is not implemented.

Scripting: pinned QuickJS core (no std/os or native module loading), 32 MiB
runtime allocation limit, 64 KiB JS stack, 200 ms execution deadline per eval,
bounded microtask checkpoint, mutation and wrapper budgets. A live DOM is
retained until tab navigation/destruction. Classic scripts run once after parse
and before first paint; async/defer/module and dynamic script preparation are
not supported. Same-origin external scripts only. Explicit web_page_eval()
rebuilds rendered content; caller must recompute layout. No timers, events,
Fetch/XHR, Web Components, full CSSOM or browser sandbox. Not YouTube-ready.
