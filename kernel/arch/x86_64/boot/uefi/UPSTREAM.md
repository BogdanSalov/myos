UEFI loader and UBS encoder from BogdanSalov/VeldanOS, revision
397b340c59c00804a5a5f8c2193a7f9ba4a11e2e. MyOS uses its own ELF path and
passes boot arguments in an optional MyOS UBS record (0x80004d59, schema 1.0).
The payload contains 0 to 255 printable ASCII bytes without a terminator.
