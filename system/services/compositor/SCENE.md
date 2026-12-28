# Scene extension (GUI protocol v3)
The message size and old requests remain unchanged. GUI_WELCOME.mods advertises
GUI_FEATURE_SCENE. Old clients keep opaque XRGB buffers and existing frame
callbacks. New clients may use GUI_FLAG_ARGB (straight, not premultiplied alpha)
and GUI_ROLE_SUBSURFACE with a parent owned by the same connection. A child is
visual-only, clipped to all ancestors, and destroyed recursively on the server.
It inherits visibility and stacking but not the parent's buffer rotation.
Positions are in the parent's destination coordinates. The client must destroy
its local child handles before the parent. Ordinary window input is unchanged.
GUI_SCENE_APPLY validates all entries before applying opacity, child position,
destination size and quarter-turn rotation in one server operation. It does not
atomically commit buffer contents, or guarantee vblank presentation. The reply
is acceptance, not a frame callback. Maximum four entries per transaction.
Renderer dispatch keeps the software implementation; no GPU backend yet.
Frame pacing uses a bounded moving estimate of software render cost (16–33 ms)
and separate callback pacing; it is not hardware vsync.
For child damage and visual-state transactions the compositor conservatively
invalidates the root or full screen. Legacy opaque windows retain clipped
damage, scene spans and the fullscreen copy shortcut when no child exists.
