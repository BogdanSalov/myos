# Browser foundation validation

Build the image using the normal MyOS build: `make image`. In MyOS run
`/system/tests/webtest/webtest` for deterministic URL, DOM, inline CSS, layout,
and bitmap decoding checks. Run `curl --version` to check HTTP/2, brotli and zstd
features. Start `/apps/browser/browser` from the GUI or application launcher,
then load https://example.com, follow a link, use back/forward, resize, zoom,
and open a local HTML file. Open PNG/JPEG/WebP/GIF/BMP files in Image Viewer.

The first implementation is a bounded reader browser: no JavaScript, full CSS
cascade, external stylesheets, inline image layout, persistent history, or
renderer sandbox. Do not use it for sensitive or untrusted browsing before
security review. HarfBuzz is enabled when the existing C++ SDK is available.
Target build and runtime validation are required.
