# Lynx GTK4 host (under development)

This source-only rendering gate embeds real Lynx content in a standalone GTK4
application. It introduces no Node or Lynxtron dependency. The optional ordinary-view GTK
factory and C ABI are being validated as M1; full Linux support remains pending.

## Layers

- `clay/shell/platform/linux/gtk/GtkSurface`: GTK widget, immutable software
  frames, shared-context GL FBO/texture presentation.
- `platform/linux/gtk/View`: existing Lynx embedder API, GLib task dispatch,
  basic pointer events and engine lifetime.
- `lynx_gtk_smoke`: standalone real-bundle fixture, viewport changes and closing.

Only building these optional targets requires GTK4; no default SDK or headless
build dependency is added. GTK/GDK 4.22+ is the full-support release baseline; older systems receive
the packaged runtime. Current 4.6 API rendering probes are compatibility
evidence only, and do not certify release packaging or accessibility. For this first gate,
`View` uses the ordinary GTK view factory, which reuses Clay host-driven engine
internals. Select `enable_lynx_gtk=true is_headless=false`; the headless build
mode is independent. GTK remains opt-in. Release configuration requires GTK
4.22 development files at generation time and rejects older GTK runtimes at
host initialization. Historical rendering experiments may explicitly set
`lynx_gtk_legacy_rendering_probe=true`; this is not a release profile. Use
`jsengine_type="quickjs" lynx_use_node_js_thread=false` for an independent
SDK build. Select `enable_skity=true flutter_use_fontconfig=true` for the
Linux rendering backend. System font matching uses Fontconfig, while Skity
loads and rasterizes the selected faces. CPU backing stores use Skity software
canvases with BGRA premultiplied pixels; GL uses Skity OpenGL with shared GTK
contexts (desktop GL 3.3). The default desktop configuration retains its Node JS-thread loop. The GTK host exports a C-compatible `lynx_gtk_view_capi.h` with opaque handles;
its borrowed engine/widget handles must not be released independently. The C++
adapter remains a source convenience interface.

## GPU presentation

Create and realize two compatible GDK GL contexts on UI before starting the
engine. Check context sharing explicitly. Clay writes into texture-backed FBOs
on its raster thread. GTK's GLArea blits the shared texture on UI into its own
framebuffer. The implementation never reads frame pixels back to the CPU.

Three texture slots bound storage: one writing, at most one pending frame, and
one retained front frame. New completed frames replace pending frames. The
front cannot be overwritten while GTK samples it. Each GL context owns its own
FBO; only texture storage is shared. Resize reallocates only a writable slot.

Producer and consumer exchange shared GL fences and flush their own command
queues. GPU waits prevent slot reuse until sampling has finished; normal frame
handoff does not wait for completion on the CPU. If consumer fence allocation
fails, a diagnostic and conservative `glFinish` preserve ownership. GL
initialization failure selects the software widget before creating the engine.
Mid-render context loss is not yet an automatic engine recreation/fallback.

The application must release `View` before destroying the GTK parent. This
stops the engine/raster work before releasing textures and contexts. Pending
widget updates and per-view tasks hold weak references. The GLib main context
is owned by the application and no second blocking loop is started by `View`.

## Build

Within an embedder-configured Lynx GN workspace with GTK4/epoxy development
packages installed:

```sh
gn gen out/GTK --root-target=//platform/linux/gtk \
  --root-pattern=//platform/linux/gtk:lynx_gtk_smoke
ninja -C out/GTK lynx_gtk_smoke
out/GTK/lynx_gtk_smoke fixture.bundle /path/to/icudtl.dat
out/GTK/lynx_gtk_smoke fixture.bundle /path/to/icudtl.dat gl
```

The source root is `//lynx/` in the current Lynxtron workspace; prefix target
labels with `//lynx` there. Existing local VM aids are in `tools/gtk-host/` in
that workspace. The VM rendering gate uses `out/GtkSkityArm64`; the original runtime build
arguments are restored after testing. The local helper reuses copied ARM64
objects in that isolated directory.

## Limits

The smoke fixture disables the background JS runtime by default to isolate
native rendering. Set `LYNX_GTK_ENABLE_JS=1` to enable the QuickJS runtime; the
local fixture also exercises two pointer clicks and counter updates. It does
not establish Node loop, full text input,
IME, scroll, gesture or accessibility support. Host configuration is process
wide and must be registered once before any view is created. Applications using
another UI task runner need integration rather than replacing it.

GLDirect retains the underlying engine's existing external-texture limitations.
GNOME/KDE compositor behavior, hardware drivers, fractional DPI, context loss,
reparent/unrealize, IBus/Fcitx and screen readers require additional acceptance
work. A llvmpipe run validates the GL path, not physical GPU acceleration.

## Local validation (2026-10-10)

Ubuntu 22.04 ARM64, GTK4 4.6.9, Mesa llvmpipe, Xvfb/Openbox and a private native
Wayland Weston compositor. The executable reports `GTK4_ENGINE skity` and checks
Latin/CJK font fallback before loading the bundle.

- Skity runner: four `SWCanvas` cases passed, including RGBA/BGRA channel order.
- X11: software/GL real pixels, twelve resizes, hide/show and clean close passed.
- QuickJS: software/GL pointer clicks updated the counter twice.
- CPU/GL: heading, counter and Chinese placeholder glyph coverage matched.
- Native Wayland: software/GL real pages and close passed; screenshots inspected.
- GTK task runner: delayed-closure shutdown cleanup regression passed.
- Missing GL driver: initialization selected Skity software fallback; real
  pixels, resize, hide/show and clean close passed.

The ARM NEON fast blending path is RGBA-specific; BGRA now uses format-aware
scalar blending. The software embedder renders to RGBA and converts to the
existing BGRA presentation contract. GL resolution uses the driver's resolver
provided by the host, avoiding statically linked ANGLE for GDK contexts.

These checks establish the rendering gate only. This VM exposes no `/dev/dri`,
so physical GPU acceleration and driver interoperability remain unverified.


## M1 lifecycle contract and validation

The host owns viewport/monitor-scale updates and map/unmap engine notifications.
All host operations run on the GTK UI thread and use the default GLib main
context. Views own strong widget references and engines. Destroy or detach views before destroying their containing GTK windows.
Software and GL views support detach/attach between GtkBoxes on the same GDK
display. GL retains a display-level producer context and recreates the consumer
context/FBO when the widget is realized again. Cross-display moves are rejected.
Per-view delayed GLib sources are removed on renderer disposal.

`gtk_lifecycle_smoke` is compiled as C against the exported host header. It
exercises two concurrent views, 20 creation/disposal cycles, software/GL reparent,
hide/show, wrong-thread rejection, null/invalid options and immediate disposal
during loading. Rendering/input correctness continues to use the real-pixel
smoke suite. A passing lifecycle test does not certify input methods, GPU loss,
producer context loss or the entire M1/M2 gates.

Linux text shaping now receives the same Fontconfig manager as Clay rendering.
It must not create Skity's standalone fixed-directory font manager: system font
locations differ between distributions. Compatibility checks run the binary
built on GTK 4.6 against a newer GTK runtime and inspect the actual Lynx page,
including Latin/CJK text.

Disposal waits for Clay IO service detach and for asynchronous QuickJS runtime
teardown before invalidating the GTK host. Early-close tests exercise disposal
while template loading is still in flight; a process exit and late-host log
check are required in addition to the fixture's PASS marker.

### GTK-free shared-code regression

`//lynx/platform/embedder/tests:windowless_lifecycle_smoke` is an independent
QuickJS/Skity SDK fixture for Linux, macOS and Windows. Configure a separate
output with `is_headless=true enable_lynx_gtk=false`,
`jsengine_type="quickjs" lynx_use_node_js_thread=false enable_skity=true`.
Generate the test root and build `windowless_lifecycle_smoke`; run it with the
real MVP bundle and ICU data file as its two arguments. Provide the generated
`lynx_core.js` beside the executable on Linux/Windows. On macOS put the
executable in an app's `Contents/MacOS` and the kernel in
`Contents/Resources/LynxResources.bundle/lynx_core.js`.

The first pair must display actual blue-button pixels and prepare both JS
runtimes. Subsequent pairs exercise disposal during loading. Acceptance requires
process exit zero, `WINDOWLESS_LIFECYCLE PASS cycles=20 views=40`, zero client
load errors, and no destroyed-thread-host or JS-loader errors in the full log.
Linux and macOS have been run locally. Windows target support is prepared;
Windows execution remains pending and is required for the M1 gate.
