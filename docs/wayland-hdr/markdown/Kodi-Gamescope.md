# Gamescope

Gamescope is a small compositor, best known from the Steam Deck, that runs one application fullscreen and can output HDR. This build can run inside it with HDR, started with a single command.

This chapter covers:

- what you need;
- starting Kodi in Gamescope;
- how HDR works there, and what this build changed in Gamescope's layer;
- what Gamescope can't do.

## What you need

- **Gamescope 3.17.2 or newer.** Earlier versions are missing fixes this build depends on as a native Wayland application:
  - **HDR colour information.** Before 3.17.1, Gamescope could corrupt the mastering display's colour primaries when passing HDR information on to KDE, which could make HDR video show clipped, as if it were SDR.
  - **Fullscreen.** Before 3.17.1, Gamescope didn't answer a native Wayland application's requests to go fullscreen or maximise.
  - **Menus and pop-ups.** 3.17.1 added proper drawing of pop-ups and sub-surfaces, and correct pointer focus for them.
  - **Timing.** 3.17.1 fixed a scheduling problem that could miss refreshes at high refresh rates.
  - **The mouse pointer.** Before 3.17.2, Gamescope ignored a Wayland application's requests to hide the pointer, so the arrow stayed on screen over the video. Gamescope still logs "NO CURSOR IMPL XDG" on later versions; it's a leftover message and nothing is missing.
- **This build's Gamescope HDR layer**, built once, for HDR. Without it, Kodi runs in Gamescope in SDR.
- The Vulkan renderer. The layer is only used when Kodi runs with `--renderer=vulkan`, which the launcher does for you.

### Building the HDR layer

Gamescope's Vulkan layer is what lets an application send HDR to Gamescope. Kodi builds its own copy from Gamescope 3.17.0's source, with a patch that makes it work for native Wayland applications like Kodi. The layer doesn't need to match the Gamescope you run: the fixes listed above are all in Gamescope's own compositor, not in the layer, and the 3.17.0 layer has been tested with Gamescope 3.17.4. It's installed next to Kodi and used only by Kodi, so it doesn't affect games or other applications.

With a Gamescope 3.17.0 source checkout at `~/src/gamescope-3.17.0`:

```bash
~/kodi-wayland-hdr/tools/wayland/gamescope-wsi/build-wsi.sh
```

Use `GAMESCOPE_SOURCE` and `KODI_BUILD_DIR` if your Gamescope source or Kodi build are elsewhere.

## Starting Kodi in Gamescope

```bash
kodi-gamescope
```

It's also in the Kodi desktop entry as **Open in Gamescope (HDR)**.

`kodi-gamescope` starts Gamescope fullscreen with HDR on, at your desktop's current resolution, then starts Kodi inside it with the Vulkan renderer.

| Option | What it does |
|---|---|
| `--size 1920x1080` | Kodi renders at 1080p and Gamescope scales it up to the screen. Useful on a slower GPU. |
| `--output 3840x2160` | Sets Gamescope's output size, if the detected one is wrong. |
| `--no-hdr` | Starts Gamescope without HDR. |
| `-- ARGS` | Passes anything after `--` to Kodi, for example `-- --debug`. |

Examples:

```bash
kodi-gamescope --size 1920x1080
```

```bash
kodi-gamescope --no-hdr -- --debug
```

The desktop resolution is read from `kscreen-doctor` on KDE. Elsewhere it comes from XWayland, which reports the scaled size on a scaled desktop; use `--output` there.

If you're already inside a Gamescope session, `kodi-gamescope` just starts Kodi.

**Quit Kodi from its Power menu.** Closing the Gamescope window ends Gamescope, which kills Kodi without letting it shut down cleanly.

## How HDR works in Gamescope

On KDE and GNOME, Kodi describes each image's colour through Wayland's colour-management protocol. Gamescope uses a different route: its own Vulkan layer, called FROG, which carries the HDR description with the Vulkan image instead.

That layer was written for games running through XWayland. It learns whether HDR is available from XWayland, so native Wayland applications like Kodi had no way to use it, and the layer kept HDR switched off for them. This build adds that missing route to the layer, rather than moving Kodi back to XWayland.

```mermaid
%% Title: HDR inside Gamescope
flowchart TB
  A[Kodi and libplacebo: video, Dolby Vision and menus] --> B[Vulkan swapchain: packed 10-bit PQ, BT.2020]
  B --> C[Patched FROG layer]
  C --> D[Gamescope compositor]
  D --> E[Display]
  D -. HDR available? .-> C
  D -. HDR available? .-> A
```

### What the patch changes

The patch makes four changes to Gamescope 3.17.0's layer:

- **It finds out whether HDR is available.** The layer listens to Gamescope's own control protocol, which says whether the current display supports HDR, and keeps listening for changes.
- **It offers HDR formats.** Native Wayland applications are offered HDR formats, but only while Gamescope says HDR is available.
- **It reports formats correctly.** The layer miscounted the formats it returned, so an application could get an incomplete list. That's fixed.
- **It retires an HDR swapchain that can no longer be used.** If Gamescope stops reporting HDR, the old HDR swapchain is marked as finished, and Kodi replaces it instead of sending HDR to a display that can't show it.

The XWayland route is left as it was, so games behave as before.

### What Kodi does

Offering HDR formats is only half the job. Kodi also listens to Gamescope's reports itself. Before it uses HDR, it checks three things:

- the report is for its current connection and display;
- the swapchain supports the HDR10 format it needs;
- the renderer is ready to produce it.

These checks follow the same rules as the rest of the renderer: if the connection, display or swapchain changes, an old report no longer counts. See [Keeping frames in order](Kodi-Keeping-Frames-in-Order.md). That's also what lets Kodi move between SDR and HDR videos inside an HDR Gamescope session without restarting Gamescope.

### The output format

On KDE and GNOME, the default output is linear FP16. Inside Gamescope, Kodi sends packed 10-bit PQ in BT.2020 colour. The colour space is set on the Vulkan swapchain, and the static HDR information goes with `VK_EXT_hdr_metadata` instead of a Wayland description.

The processing before that doesn't change. libplacebo still does the scaling, Dolby Vision, tone mapping and colour conversion. Only the final handover to the compositor is different.

This is also the way Vulkan describes HDR on Windows, Android and Apple platforms. [Beyond Wayland](Kodi-Beyond-Wayland.md#what-gamescope-showed) explains why that matters.

### Kept separate from Gamescope

The patched layer is built from Gamescope 3.17.0's source and installed next to Kodi. It doesn't replace your installed Gamescope or need it rebuilt.

The launcher turns the layer on only when Kodi uses the Vulkan renderer and is connected to Gamescope's own Wayland display, so it never switches on in an ordinary KDE or GNOME session. Your system's own copy of the FROG layer is hidden from Kodi so the two don't clash, and other Vulkan layers, such as MangoHud, still load. `KODI_GAMESCOPE_WSI=off` turns the patched layer off.

| Part | Version | What it's for |
|---|---|---|
| FROG layer | 3.17.0, with this build's patch | Carrying HDR from a native Wayland application |
| Gamescope | 3.17.2 or newer | Hiding the mouse pointer for Wayland applications |
| This build | | Deciding on HDR, drawing, and presenting |

## What Gamescope can't do

- **Change the refresh rate.** Gamescope's size and refresh rate are fixed when it starts. Gamescope can only change refresh rate on handheld displays it has a profile for, so Kodi's refresh-rate matching doesn't work here.
- **Change the display's HDR mode.** HDR is on or off for the whole Gamescope session, chosen when it starts.

## For developers

- Launcher: `tools/Linux/kodi-gamescope.sh.in`.
- HDR layer build and patch: `tools/wayland/gamescope-wsi/`, with the patch in `gamescope-3.17.0-native-wayland-hdr-wsi.patch`.
- Gamescope HDR state: `xbmc/windowing/wayland/GamescopeHdrControl.cpp`, `GamescopeHdrControlState.h`, `GamescopeHdrPolicyBridge.h`, `WinSystemWaylandVulkan.cpp`.
- Gamescope output on the Vulkan side: `xbmc/rendering/vulkan/wayland/VulkanWaylandOutputRealization.cpp`, `VulkanGamescopePqActivation.h`.
- Main commits: [`52b818c3b1`](https://gitlab.com/alpinepixels/kodi-wayland-hdr/-/commit/52b818c3b1) (22 Nov), [`87160be059`](https://gitlab.com/alpinepixels/kodi-wayland-hdr/-/commit/87160be059) (23 Nov).
- A manual check script: `tools/wayland/gamescope-wsi/physical-qualification.sh`.
