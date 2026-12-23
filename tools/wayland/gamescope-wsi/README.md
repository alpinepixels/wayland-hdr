# Native Wayland Gamescope FROG WSI HDR

This integration builds only the FROG Vulkan WSI layer from stock Gamescope
3.17.0. It does not patch or build the Gamescope compositor, and it does not
link the layer into Kodi.

The pinned source revision is
e6674a98118ca7b098b98a3874b8f195ae1bf750. The maintained patch is applied
to a source archive made from that commit, so unrelated modifications in a
developer's Gamescope checkout are excluded. The resulting app-local layout is
under the selected Kodi build in a directory named
gamescope-wsi-native-wayland-3.17.0-PATCHID/app, where PATCHID is the first
twelve characters of the integration patch checksum. This keeps a later patch
revision from replacing an earlier WSI build.

## Build

The build script defaults to a `build` directory in this Kodi checkout and a
Gamescope checkout at `$HOME/src/gamescope-3.17.0`. Override these paths with
`KODI_BUILD_DIR` and `GAMESCOPE_SOURCE` when your builds are elsewhere. The
pinned vkroots submodule and wrap sources for GLM and stb must be available
under the Gamescope checkout. The script checks their exact revisions,
archives only the required source, verifies stock control-protocol v7, builds
only the WSI target, and installs the library and JSON manifest into the
app-local prefix.

Run:

    tools/wayland/gamescope-wsi/build-wsi.sh

Use KODI_BUILD_DIR, GAMESCOPE_SOURCE, and BUILD_JOBS to override the defaults.
Build products and the exact source/build record remain under the selected
Kodi build directory.

## Starting Kodi in Gamescope

Installed builds include kodi-gamescope, also offered as "Open in Gamescope (HDR)"
in the Kodi desktop entry. It starts Gamescope fullscreen with --expose-wayland
and --hdr-enabled at the current desktop mode, then runs the normal kodi launcher
inside it with --windowing=wayland-vulkan --renderer=vulkan, so the private WSI
layer below is selected automatically.

    kodi-gamescope
    kodi-gamescope --size 1920x1080      # Kodi renders 1080p, Gamescope upscales
    kodi-gamescope --output 3840x2160    # override the detected desktop mode
    kodi-gamescope --no-hdr -- --debug   # arguments after -- go to Kodi

The desktop mode is read with kscreen-doctor on KDE, otherwise from XWayland
(which reports the scaled size on a scaled desktop; use --output there). Inside an
existing Gamescope session it starts Kodi directly. Quit Kodi from its Power menu:
closing the Gamescope window ends Gamescope and kills Kodi.

## Kodi launcher

Run the installed Kodi launcher normally. Its Linux launcher delegates through
the app-local selector installed beside Kodi when the WSI staging prefix exists.
For build-tree qualification, run the production executable through
run-kodi.sh, forwarding Kodi arguments unchanged. Automatic layer activation requires both the Gamescope-provided
Wayland display identity and an explicit --renderer=vulkan argument. This
avoids activating Vulkan WSI for the configured OpenGL default or an ordinary
KWin/Mutter Wayland session.

KODI_GAMESCOPE_WSI=auto|on|off controls selection. on is a diagnostic override
but still requires a matching Gamescope Wayland display and explicit Vulkan
renderer request. off disables FROG for the Kodi process.

When active, the launcher creates a private implicit-layer directory for that
Kodi process. It retains the caller's implicit-layer manifests, or reconstructs
the loader's standard XDG/system directories when no explicit
VK_IMPLICIT_LAYER_PATH was supplied. It excludes only an existing FROG WSI
manifest with the same layer identity and adds the app-local manifest. The
Vulkan loader's VK_IMPLICIT_LAYER_PATH override therefore does not silently
hide MangoHud, RenderDoc, Mesa or Steam implicit layers. The setting is scoped
to the Kodi child process and does not change global loader configuration.

The FROG implementation obtains native HDR capability from a live
gamescope_control v7 publication. It exposes HDR10 formats only while
GAMESCOPE_CONTROL_FEATURE_DISPLAY_INFO reports support and the active display
has GAMESCOPE_CONTROL_DISPLAY_FLAG_SUPPORTS_HDR. XWayland's existing feedback
path is retained. Missing protocol state fails closed; stale HDR swapchains are
retired. The separately qualified Gamescope HDR luminance limitation is outside
this integration.

## Compositor requirement

The WSI layer is pinned to 3.17.0, but the Gamescope compositor Kodi runs
inside should be 3.17.2 or newer. 3.17.2 added native Wayland cursor support:
earlier compositors ignore a native Wayland client's cursor requests, so Kodi
cannot hide the pointer (Gamescope keeps drawing its default arrow). Everything
else, including HDR10 presentation through this layer, works on 3.17.0.

Upstream still logs "NO CURSOR IMPL XDG" on 3.17.2 and later; the message is
left over and does not mean cursor support is missing.

## Physical qualification

physical-qualification.sh prepares the requested stock Gamescope launch,
production Kodi binary, private WSI layer, 3840x2160 fullscreen mode and 144 Hz
output. It selects the native Wayland Vulkan windowing backend and requests
--renderer=vulkan --decode=vulkan only for this manual qualification. It writes
separate timestamped Gamescope and Kodi logs on
Desktop and records each process status independently. It refuses to start if
another Kodi process is already running.

The outer Gamescope process is given DISABLE_GAMESCOPE_WSI=1 so only the Kodi
child can activate the private layer. The Kodi wrapper clears that disable
switch only after it confirms the exact Gamescope Wayland identity and Vulkan
renderer request.

The script does not test physical presentation by itself. An operator must
manually play the Sony HDR10 sample and inspect the display's HDR indication
and presented video.
