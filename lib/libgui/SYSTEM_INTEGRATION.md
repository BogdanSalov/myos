# System integration

The GUI protocol remains version 3. The widget library is a client of the
compositor, not a hardware driver or a privileged graphics service.

| Mechanism | Integration |
| --- | --- |
| Service registry and channels | Native mx_svc_connect and mx_channel_read/write. The registry handle is borrowed; a separate startup channel may be supplied by the compositor. |
| Graphics memory | VMO-backed typed Surface objects; the client retains its writable mapping, while the compositor receives read/map rights for composition. Only capture requires WRITE. |
| Frame scheduling | GUI_DAMAGE / GUI_FRAME, double buffers, damage regions and renderer command lists. No independent refresh loop. |
| Input | Compositor-owned keyboard, pointer, focus and drag routing, with libinput codes and local widget dispatch. No direct input device access. |
| Drag and drop | VMO transfer with READ/DUPLICATE rights for the compositor's snapshot; destination receives read/map rights. The protocol retains ownership until finish. |
| Fonts | fontd via libfontclient, read-only mapped VMO font data and local FreeType rasterization/cache. No application-specific font directory scanner. |
| Clipboard | clipd via libclipboard; editing widgets share the same service. |
| File places | Native mount query and event subscription; file dialogs subscribe to MX_SIGNAL_CHANGED on an open directory handle before enumerating it. Filesystems without notifications retain explicit F5 refresh. The listing itself uses VFS/POSIX. |
| Timers and other native objects | gui_wait_sources multiplexes the channel, library mount/directory notification and borrowed application wait items. gui_timing schedules one-shot native timers from animation/tooltip deadlines. |
| Theme and style | Client-side palette/overrides; no global theme service exists in this baseline. |

## Event loop example

    mx_handle_t timer;
    if(mx_timer_create(0, &timer) != MX_OK) return -1;
    mx_wait_item_t source = {.handle = timer, .waitfor = MX_SIGNAL_SIGNALED};
    // On each iteration, after handling events and updating the UI:
    uint64_t now = gui_monotonic_ms();
    uint64_t deadline = gui_animation_deadline(&animation, now, 16);
    uint64_t tooltip = gui_tooltip_deadline(&tip);
    if(tooltip < deadline) deadline = tooltip;
    if(gui_timer_schedule(timer, deadline) != MX_OK) /* handle error */;
    int ready;
    if(gui_wait_sources(&source, 1, -1, &ready) < 0) /* handle error */;
    if(source.pending & MX_SIGNAL_SIGNALED) mx_timer_ack(timer, NULL);
    if(ready) {
        gui_event_t event;
        // Handle each event normally, including GUI_FRAME and GUI_NONE.
        while(gui_event(&event, 0) == 1) /* dispatch event */;
    }
    // Re-sample using the current monotonic clock, redraw only changed regions.
    // Close the timer when the loop ends.

Applications with their own ports can bind the native timer directly. To
receive library-owned file-dialog notifications without polling, use
gui_wait_sources rather than waiting on gui_handle alone.

## Deliberate boundaries

Do not introduce a second input driver, clipboard, font catalog, device
manager or filesystem implementation inside libgui. POSIX filesystem and
memory unmapping calls are implemented by MyOS; using them is not bypassing
the kernel. A port-based application remains appropriate for large dynamic
sets of objects. The existing fixed-size GUI protocol is asynchronous and
does not use mx_channel_call for window requests because unrelated events
share the channel.

Compositor-wide theme configuration, GPU-backed rendering, alpha surfaces,
presentation feedback with timestamps and explicit compositor transactions
need separate service/protocol support. Do not emulate their guarantees
inside the widget library. The current timing helpers are opt-in and do not
migrate existing application event loops automatically.

The native-duration variant `gui_wait_sources_for` preserves sub-millisecond video deadlines while including internal file chooser notifications. Music Player and Video Player now use it for their worker/service waits. File Manager uses the millisecond wrapper while retaining folder-change coalescing.
