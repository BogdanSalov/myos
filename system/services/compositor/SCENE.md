# Scene extension (GUI protocol v3)
The 136-byte message and old requests remain unchanged. GUI_WELCOME.mods
advertises GUI_FEATURE_SCENE. Old clients keep opaque XRGB buffers and existing
frame callbacks. New clients can check gui_features(); libgui refuses new
features on old servers. GUI_FLAG_ARGB interprets the four bytes of the
existing shared XRGB storage as straight (not premultiplied) AARRGGBB.
Use explicit alpha when drawing; old RGB drawing functions do not set alpha.
GUI_ROLE_SUBSURFACE is a visual-only child of a surface owned by the same
connection. It is clipped to all ancestors and removed recursively on the
server. It inherits visibility and stacking but not the parent's buffer
rotation. Positions use parent destination coordinates. Destroy local child
handles before the parent. Ordinary window input is unchanged.
GUI_SCENE_APPLY validates all entries before applying visual state and/or
buffer commits in a single server dispatch. GUI_SCENE_VISUAL supports opacity
and, for children, position, destination size and quarter-turn rotation.
GUI_SCENE_BUFFER switches an attached non-front slot, with a serial for
GUI_FRAME. The library uses checked buffer attachment (GUI_BUFFER_CHECKED/READY) and
updates bookkeeping only after acceptance. A transaction is limited to four owned surfaces, no duplicates.
No physical vblank guarantee: the reply is acceptance, not presentation.
New buffer commits require no pending frame on the affected surfaces.
Renderer dispatch exposes a pre-init backend selector; the software renderer
is the only implemented backend. Frame pacing uses a bounded moving estimate
of software render cost (16–33 ms) and separate callback pacing, not VSync.
Child buffer damage is mapped through the nearest-neighbor transform and
clipped to the collected destination node. Child-only transactions invalidate
old and new subtree bounds; transactions including roots still repaint fully. Legacy opaque windows retain clipped damage, scene
spans and the fullscreen copy shortcut when no child exists.
Regression tests: bash test/compositor-scene-test.sh (host ASan/UBSan),
also included in test/gui-incremental-test.sh. Baseline renderer preserves
fixed 16 ms pacing for comparison; optimized renderer adapts to render cost.

## Window placement extension
`GUI_FEATURE_WINDOW_TILE` is an optional capability in the v3 handshake. New `GUI_MANAGE` commands tile a resizable ordinary window into a half or quarter, maximize it or restore it. Ownership checks are unchanged; modal windows and fullscreen roots cannot be tiled. `GUI_STATE_TILED` is independent of maximized/minimized flags. Tile and maximize share the original normal geometry; panels changing the work area update the tile. Meta+Left/Right tile halves; Meta+Up maximizes; Meta+Down restores or minimizes; Meta+Shift+arrows select a quadrant (horizontal/vertical component). Drag the title to an edge or corner for an outline preview, then release. Dragging a tiled/maximized title away restores its size. Preview is compositor-only and does not alter capture or the surface buffers. As with maximize, clients respond to GUI_RESIZE; this is not a synchronous resize or physical vblank guarantee. While a managed size is pending, a late buffer is displayed at the requested location without replacing the requested dimensions. Until the requested buffer arrives it may not fill the tile. The protocol has no configure serial, so it cannot distinguish arbitrarily reordered resize acknowledgments.

## Display backend boundary
The primary output now owns the mode and software frame clock. The framebuffer
backend owns the physical mapping and presents damaged rows; the software
renderer owns the back buffer. Its fullscreen CPU-copy shortcut asks the
backend for an optional writable target; otherwise it falls back to composition.
This preserves the old GUI protocol and timing policy. It does not implement
multi-output desktop policy, GPU submissions, page flips or physical VBlank.

The headless backend uses a 640x480 in-memory output and deliberately has no
writable direct target. Host regression checks cover backend selection, mode
initialization, bounded partial presentation, independent clock state, and
renderer open/close. It is an internal backend for now, not a seatless CLI.

## Surface storage
The desk starts with 32 slots and grows on demand to 128 (four reserved for
the shell, 16 per ordinary connection). Slot indices remain stable; only
creation may relocate the array, before taking window pointers. IDs skip zero
and live IDs on wraparound. The paint-order and scene scratch arrays keep a
bounded hard ceiling. The connection count and wire format are unchanged.

## Scene topology
Scene collection now builds ordered child lists and root layer lists once per
snapshot rather than scanning the entire window order for every child. The
snapshot is separate from the occlusion cache. Geometry and input semantics
are unchanged; this is not yet a general-purpose persistent node graph.
Occlusion spans have a 65,536-entry budget; on exhaustion rendering uses the
existing unculled fallback instead of allocating unbounded scratch memory.

## Window buffer admission control
CREATE and BUFFER/BUFFER_CHECKED check page-rounded mapped surface bytes before
mapping. Ordinary and trusted clients have a 256 MiB per-connection limit;
aggregate limit is 768 MiB, with 128 MiB reserved from ordinary connections for
the shell. Replacing a non-front slot deducts its previous charge. Actual
mapping must still succeed; a rejected replacement leaves the old slot intact.
This is a persistent window mapping budget, not a kernel physical-memory quota,
and does not count transient screenshot/drag mappings or VMO allocations made
before the request. No wire changes; rejected requests use existing ENOMEM.

## Surface regions (optional GUI_FEATURE_REGIONS)
GUI_INPUT_REGION accepts up to five buffer-local rectangles for root contents;
empty means click-through, reset restores the default full input area. Server
frames and current grabs are unaffected; children remain visual-only.
GUI_OPAQUE_REGION is an alpha=255 promise (including for transformed children),
not a modification of pixels or an opaque blit flag. Hints are ignored under
reduced surface opacity. The client must clear a hint before publishing pixels
that no longer satisfy it; new hints must also be true of the currently
committed buffer. Both lists persist across resize, clipped to the
current contents. Updates are immediate and acknowledged, not part of scene
transactions. Scene coverage uses the same transform as damage and has a
bounded occluder list (extra hints may be conservatively ignored).

## Explicit buffer release (optional GUI_FEATURE_BUFFER_RELEASE)
A client may subscribe per surface with GUI_ENABLE_BUFFER_RELEASE. After a
successful front-slot switch the synchronous software renderer no longer reads
the old slot. GUI_BUFFER_RELEASE carries that slot and its last commit serial,
independently of GUI_FRAME. It is not a presentation timestamp; no event is
sent for an in-place commit or a rejected transaction. Events are not coalesced.
Clients must not alias backing storage still used by another surface. Future
asynchronous render/display backends must defer releases until their fences
complete; this implementation is specific to the current synchronous pipeline.
Legacy clients receive no new events. libgui exposes subscription but retains
its existing GUI_FRAME canvas pacing. Ordinary libgui damage now uses checked
attachments on scene-capable servers, preventing a rejected mapping from being
followed by a commit of a stale slot. Attachment is deferred out of flip() to
avoid nested synchronous waits inside event dispatch.

On scene-capable servers gui_resize() prepares the new canvas locally; its
attachment is checked at the next damage request. An attachment failure is
therefore returned from damage instead of resize. Older servers retain the
legacy asynchronous path.

## Client storage
Connections use non-moving blocks of 16, grown on demand. Slot zero remains
reserved for the shell. Capacity is bounded by the native 64-entry waitset
minus six system handles (58 total connections today). All live window owner
pointers remain valid as blocks are added. A round accepts at most 32 new
connections to avoid starvation. This is not an unlimited connection manager;
a larger ceiling requires a scalable kernel event multiplexer.

## Configure serial extension
GUI_FEATURE_CONFIGURE_SERIAL advertises opt-in GUI_FLAG_CONFIGURE_SERIAL on
window creation (not visual-only subsurfaces). GUI_RESIZE.ch then carries a
nonzero per-window serial. GUI_ACK_CONFIGURE accepts only the latest serial;
old serials return EAGAIN. A subsequent commit of the requested dimensions
applies the acknowledged configuration and clears placement_pending. Late or
unacknowledged buffers may still be displayed but cannot satisfy pending
placement or overwrite the requested size. Both ordinary and scene commits
use the same rule. Existing windows remain size-based; applications must
explicitly opt in and call gui_ack_configure after receiving GUI_RESIZE.

## Surface viewport
GUI_FEATURE_VIEWPORT adds an immediate acknowledged source crop for visual
subsurfaces. The crop is in buffer pixels; a zero scene destination extent
uses its native size, otherwise the existing extent and quarter-turn rotate
and scale the cropped image. Reset restores the whole buffer. A later buffer
that cannot contain the crop automatically resets it. Damage and opaque hints
are intersected with the crop and mapped through the same geometry. Changes
invalidate old and new subtree bounds. Root geometry and input are unchanged.

## Surface sampling
GUI_FEATURE_SURFACE_FILTER adds an opt-in nearest/linear choice for visual
subsurfaces. Linear sampling uses fixed-point pixel centers, edge clamping
inside the source crop and alpha-weighted interpolation, avoiding color bleed
from fully transparent pixels. The existing opaque identity-copy fast path
is preserved. For linear filtering, damage within the crop conservatively
invalidates the visible child, and partial opaque hints are ignored (entire
XRGB opaque surfaces remain eligible for culling). The default is nearest,
so existing clients retain their rendering and damage behavior.

## Affine leaf surfaces
GUI_FEATURE_AFFINE adds signed 16.16 2D matrices for visual subsurface
leaves. The matrix acts after the crop, quarter turn and destination scale;
its origin is the existing child origin. Negative determinant (reflection),
shear, translation, rotation and fractional scale are supported. Linear
coefficients are bounded to +/-4 and translation to +/-4096 pixels; near
singular matrices are rejected. The inverse maps pixel centers and clips to
the exact transformed rectangle and the parent bounds. Affine nodes use
conservative bounding-box damage and never occlude other nodes via that box.
Nearest and bilinear filtering both work. A transformed leaf cannot gain
children until its affine transform is reset; full inherited matrix trees
and transformed input are deliberately not part of this extension.

## Server-side surface animations
GUI_FEATURE_ANIMATION provides timed interpolation of child position and
surface contents opacity, using the compositor's monotonic ticks and adaptive
frame interval. Linear, smoothstep and cubic ease-out are available, with a
1..10000 ms duration. Requests acknowledge acceptance; GUI_ANIMATION_DONE
reports completion or cancellation with the caller's cookie. Replacing or
manually updating visual scene state cancels the previous animation, and
destroying a surface discards its timeline. Input and decorations are not
animated. Damage covers old and new bounds, and hidden sessions do not render
intermediate frames; on re-enable the timeline catches up. This is a primitive
for effects, not automatic open/close/minimize animations or GPU timing.

## Retained scene topology
The independent scene_graph module owns generation-tagged nodes, ordered
parent/child/sibling links, non-window group nodes, visibility and explicit
lifetime. It has no dependency on the desktop, protocol or renderer. Layer
roots are actual group nodes. The desktop adapter binds opaque surface tokens
and updates graph links on creation, restacking and removal; collection now
traverses retained links instead of rebuilding adjacency from desk.order.
Surface geometry, buffer lifetime and input/window policy remain supplied by
the window adapter for now; no IPC or libgui changes are needed. The graph has
256 nodes, with current surface policy still limited to 128 windows. Generic
nodes reject cycles and stale handles, and destruction is leaf-first. Renderer
snapshots still carry projected geometry and are culled separately.

## Renderer-facing scene snapshot
The window adapter projects render nodes with retained graph identity, pixel
storage, stride, alpha, sampling/affine state, destination/crop and decoration
metadata. Normal drawing and sampling no longer access window_t or desk.
Only policy-derived overlays and the existing direct fullscreen shortcut
still read desktop state. The occlusion cache retains spans on unchanged
coverage but refreshes every projected payload, so front-slot changes and
visual properties cannot leave stale render references. Snapshots borrow
mapped buffers and title strings for the current synchronous dispatch only.

## Render Graph v1
The backend-neutral render_graph module declares up to 32 logical-resource
passes and compiles a deterministic DAG. Resource versions follow declaration
order; RAW/WAW/WAR hazards generate dependencies, with optional explicit
edges. Reads of uninitialized resources and cyclic dependencies fail before
execution; execution stops on the first failing pass. The software renderer
now runs compiled projection, clear, composition, overlay, cursor and present
passes for each damage region. Capture has its own graph ending in readback
and omits overlays/cursor/present. The existing direct fullscreen CPU-copy
shortcut is preserved outside the graph. Graphs are compiled once and reused;
resources are logical names for existing synchronous storage, not yet transient
allocations, GPU barriers, queues, fences or cross-frame resource lifetimes.

## Independent scene primitives
SG_RECT stores geometry and color directly in a retained graph node, with no
window, client or backing buffer. The compositor's internal scene_solid_*
API places such nodes in a separate overlay group above all window layers.
They participate in snapshots, culling, damage and capture, but never input
or window policy. A live rectangle conservatively disables the direct
fullscreen shortcut. Primitive admission reserves 128 surface slots and five
layer groups. Projection capacity follows the graph (256), independently of
the window table. Snapshot scratch storage is static under the single-threaded
contract. Future effects can add more graph-owned primitive/resource types.

## Render resource manager
A renderer-independent CPU image manager provides generation-tagged leases,
reference counts, owned/imported storage, checked image layouts, byte budgets
and reuse of idle owned allocations with matching dimensions/pitch/pixel
size. Idle allocations are evicted under pressure; imported memory is never
freed. Acquired contents are undefined until a producer initializes them.
Release invalidates the handle immediately; cache reuse receives a new
handle. Close rejects outstanding leases. Budget counts owned pixel bytes,
not malloc overhead, client surface mappings, or hardware allocations.

## Resource lifetimes and offscreen capture
The Render Graph compiler records first/last scheduled use for every logical
resource. Execution hooks acquire before first use, release after last use,
and unwind all acquired resources if a later acquisition or pass fails.
The software renderer owns its persistent backbuffer through the resource
manager (192 MiB owned pixel budget). Capture uses an independent compact
native-format transient target of exactly the requested region; a target view
maps screen coordinates into its local pitch. The readback buffer is imported
for the last pass and released before returning. This avoids changing the
screen backbuffer or output and permits reuse of the scratch allocation.
Capture errors propagate through the existing GUI_ERROR response. Normal
composition and the fullscreen CPU shortcut retain their existing behavior.
No client protocol or libgui API changes are required. Resources are still
CPU allocations; GPU fences and device-local storage are not implemented.

## Device-independent image references
Snapshots now contain frame-local image IDs and copied decoration titles,
not CPU pixel pointers. The surface adapter supplies an import descriptor
with format, pitch, graph identity, slot and commit revision. A mapped
client buffer retains its restricted VMO handle until destruction; devices
can upload from the host mapping or import the VMO when their driver supports
it. CPU sampling takes its resolved image separately. A frame must complete
before changing or destroying the borrowed sources; persistent device caches
must not retain unowned VMO handles or treat serials as globally unique.

## Render device contract
The common frontend builds one immutable frame (scene snapshot, image imports,
visibility spans, damage regions, resize/snap and pointer state). The common
Render Graph records abstract pass operations through a render_device_t;
software rendering is one implementation, not the owner of graph construction
or desktop policy. The optional direct path is a device capability. A device
submits a completion ticket and must retire all borrowed data at wait/abort,
even on failure. The frontend waits before dispatching client requests, so
legacy buffer reuse and release remain safe on an asynchronous GPU executing
behind this synchronous frame boundary. Failed display submissions retain full
damage. No actual GPU implementation or multi-frame overlap is claimed.

## Native output and device conformance
A native-only output may expose dimensions with no CPU framebuffer layout.
Device initialization receives capability flags and optional CPU layout, not
an assumed scanout pointer. Native presentation accepts an opaque device image
and transfers a retained scanout reference to the display implementation;
renderer completion is not equivalent to scanout release. CPU presentation
remains available on existing backends. The software device rejects a
native-only display, rather than silently pretending to render to it.
A deferred test device exercises the real frontend and common graph without
CPU framebuffer storage, including recording/submit/wait failures, retained
damage and readback. It is a conformance fixture, not hardware acceleration.
Client image descriptors now include an allocation identity independent of
slot/commit serial; zero means no persistent cache identity. The VMO import
rights and actual GPU/display synchronization depend on the future driver.

Native display backends must provide a drain operation that retires all
scanout references. The frontend drains native presentation before closing
the rendering device; output_close also drains when used independently.
The fullscreen fast path remains eligible with obscured windows below it.
The host suite additionally syntax-checks the production event loop and
client VMO/drag adapters instead of relying solely on pixel-test stubs.

## Interactive resize
All eight border/corner handles preserve the opposite edge using anchored
content geometry, with 64x32 minimum and GUI_MAX bounds. Motion requests
are paced to about 30 Hz and release sends the final target. The outline
tracks desired geometry independently of the committed buffer; late commits
retain the fixed edge. Esc requests the starting geometry. Fullscreen, tiled,
maximized and NORESIZE windows do not expose resize handles. Cursor shape and
preview travel in the device-independent frame. No wire protocol changes.

Resize hit-testing uses a two-pixel exterior halo to avoid stealing distant
pointer hits from the desktop. Once the final requested size is committed
(and acknowledged for serial-aware clients), the anchor is retired so normal
application-initiated resizing can resume.

Composition also invalidates the current pointer footprint when any damage
is pending: a geometry or stacking change can alter its resize shape without
mouse motion.

## Server decoration theme
Shared decoration metrics and style values are in decoration.h/c. The title
bar is 32 pixels high, borders are 3 pixels, and controls are 24-pixel rounded
buttons with precise hit rectangles and hover feedback. Focus changes the
palette and accent. A bounded translucent shadow falls off quadratically
outside the frame; maximized/tiled windows omit it and use square corners.
Top corners are rounded within decorations only, preserving rectangular
client content and culling. Damage includes all shadow edges and the entire
hover button footprint. Theme state travels in the renderer-facing snapshot.
