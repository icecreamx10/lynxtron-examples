# Scintilla editor extension

The Linux backend embeds a real Scintilla GTK4 widget in the GTK Lynx host.
It uses the same `ScintillaExtensionModule` text, style, navigation, diagnostic,
hover and focus APIs as the existing macOS and Windows backends.

## Linux source build

Requires a GTK 4.22+ SDK, standard Node.js with cmake-js, and Lynx public headers.
The verified development target is Linux ARM64 with GTK 4.22.4. Linux x64 and
published Linux installers have not been validated by this work.

The GTK4 implementation is the community port
[xuges/Gtk4Scintilla](https://github.com/xuges/Gtk4Scintilla), pinned for this
validation to commit `7723bf6719a52b86501e8edbd550dec9901e6add` (Scintilla 5.5.2).
The vendored macOS/Windows Scintilla tree is unchanged. Do not substitute its
GTK3 build for the GTK4 shared library.

Build the pinned port in the GTK4 SDK:

```sh
CXXFLAGS='-fPIC -DGTK -include cstdint' make all -j4
```

Then build this extension in the same SDK:

```sh
GTK4_SCINTILLA_ROOT=/absolute/path/to/Gtk4Scintilla npm run build
```

The CMake cache variable `LYNX_HEADERS_INCLUDE` can select another public-header
installation. `GTK4_SCINTILLA_ROOT` must contain the source headers and the built
`libgtk4scintilla.so`. The extension emits both the `.node` module and its shared
library into `build/Release`; the module resolves the library beside itself via
`$ORIGIN`. The Go rspack build copies that runtime closure into `dist/desktop`.

When copying a source-built Go artifact away from its workspace, also stage its
installed production dependencies. From `lynxtron-go`, run
`npm run prepare:runtime-deps -- --dependencies-only` to stage them without
downloading a published runtime.
Copying only `dist/desktop` misses dependencies used by preload and the language
server. The launcher supplies the GTK Lynxtron executable explicitly; this does
not establish that a published npm Linux runtime exists.

## Hosting and current limits

The originating Lynx view returns a `GtkFixed` native hosting plane in logical
pixels. Empty parts of the plane pass pointer events to Lynx; Scintilla children
receive normal GTK keyboard, pointer and clipboard events. Calls to GTK are
marshalled to the GTK host thread at the host UI task priority, including calls
from the Lynx background JS thread. View disposal completes already queued GTK
calls before runtime teardown and rejects later requests for that view. Late
text reads return `null` at the N-API boundary, not an empty document.

The dispatch shutdown regression test is enabled with
`-DLYNXTRON_EDITOR_TESTS=ON`; run it with `ctest --test-dir <build directory>`.
It checks 100 queued-call shutdowns, late-call rejection, and isolation between
closing and surviving hosts.

The GTK host currently uses ordinary native child widgets. It does not advertise
Clay hybrid composition because the Linux overlay/presenter services are not
implemented. Go suppresses the editor widgets while gallery or dialog overlays
are visible, then restores them without replacing identical documents. This is
not full hybrid compositing support.

Linux compositor window capture returns failure. Chinese IME composition,
accessibility, Linux x64, and real hardware GPU validation require separate
acceptance. Synthetic X11 Unicode-key injection alone is not an IME test.
The shared registry's existing raw-pointer lifetime caveat, described in
`module/scintilla_view.h`, also remains; normal pane/window teardown must be
verified and must not be described as proof against every concurrent teardown.
