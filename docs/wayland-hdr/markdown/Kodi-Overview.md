# Overview

This is a personal fork of Kodi for Linux. It isn't an official Kodi release, and it isn't affiliated with, or endorsed by, the Kodi project or the XBMC Foundation. See [About this build](Kodi-Beyond-Wayland.md#about-this-build).

It's built to do three things.

- **It plays HDR and Dolby Vision correctly on Linux.** That includes Dolby Vision profile 7 FEL, the hardest format to get right.
- **It shows the result on a modern Wayland desktop.** KDE Plasma, GNOME and Gamescope are all supported.
- **It tells you what it's doing.** You can see what the file is, what this build did to it, and what went to the screen.

These pages are written for two kinds of reader:

- **People who want to try it.** The Getting started chapters cover installing it, the settings, and reading what it reports.
- **Kodi developers weighing up the changes.** If parts of this work are ever proposed to Kodi, the How it works chapters explain the design behind them, and each chapter ends with pointers into the source. [Fixes that could stand alone](Kodi-Standalone-Fixes.md) lists bug fixes that don't need the rest of the fork.

The rest of this page covers what it does, what you need to run it, and where to read next.

## What it does

**Dolby Vision, including FEL**

- Plays Dolby Vision profiles 5, 7 (FEL and MEL), 8.1, 8.4 and 10.
- Profile 7 FEL is fully rebuilt from its two layers and its metadata, so you get the full-quality picture, not just the base layer.
- This build tells you whether a file is FEL or MEL. Normally you'd need a separate tool to find that out.

**HDR10, HDR10+ and HLG**

- HDR goes to the desktop as real HDR, using Wayland's colour-management support.
- On an SDR screen, HDR is tone mapped so it still looks right. You can pick the tone-mapping curve.
- HDR10+ and HLG are handled automatically.

**The screen follows the video**

- When the next video is SDR or HDR, this build switches the output to match, and goes back to SDR at the menu. Nothing needs restarting.
- It can change the display's refresh rate to suit the video (23.976, 24, 50, 60 Hz and so on) on KDE and GNOME.

**A Vulkan renderer**

- Video can be decoded on the GPU with Vulkan Video, as well as with VAAPI or in software.
- This build draws the video and its menus in one go, straight into the image that goes to the screen. That saves copying the picture around.
- The OpenGL renderer uses the same libplacebo processing. Vulkan is the default and the more thoroughly tested.

**Picture options**

- A choice of scalers, debanding, brightness and contrast, the tone-mapping curve and HDR peak detection.
- They're saved per file, like Kodi's other video settings.
- You only see the options that make a difference to the video that's playing.

**Output choices**

- High-precision 16-bit output (linear FP16) is the default. You can switch to conventional 8-bit SDR or 10-bit HDR output.
- On a machine with more than one GPU, you choose which GPU does the work.

**Seeing what's happening**

- The Player Process Information window shows the file's real format, the decoder in use, the processing applied, what was sent to the screen, and how hard the CPU and GPU are working.
- It only shows values this build knows to be true. If a row is missing, the value isn't known yet.
- A flight recorder captures detailed playback telemetry, a timeline of every step each frame takes, for tracking down hard problems. It stays on your computer.

## What you need

- **Linux with a Wayland desktop:** KDE Plasma 6.4 or newer, GNOME 48 or newer, or Gamescope 3.17.2 or newer. Plasma 6.4 and GNOME 48 are the first versions with Wayland's colour-management protocol, which HDR needs. On an older desktop or driver, this build still plays everything, but only in SDR, tone mapping HDR down; see [Older desktops and drivers](Kodi-Testing-and-Limits.md#older-desktops-and-drivers).
- **Mesa 25.1 or newer** on AMD and Intel. It's the first version whose Vulkan driver lets an application describe its own colour on Wayland, which Kodi's HDR output relies on.
- **A GPU with Vulkan 1.3.** AMD and Intel have been tested. NVIDIA has been tested through PRIME offload, where the NVIDIA GPU renders and another GPU drives the screen.
- **libplacebo 7.403.0 or newer,** built with Dolby Vision support.
- **FFmpeg 9.1 or newer.** It must be built with Vulkan if you want Vulkan Video decoding.

[Installing and running](Kodi-Installing-and-Running.md) covers building, the packages you need, and how to start Kodi.

## How the pieces fit

Playing a video is a relay with five legs. This build reads the file, decodes it, processes the picture, combines it with the menus, and hands the result to the desktop.

```mermaid
%% Title: The relay from file to screen
flowchart LR
  A[File or stream] --> B[Decode]
  B --> C[Process the picture]
  C --> D[Combine with menus]
  D --> E[Desktop compositor]
  E --> F[Screen]
```

- **Decode:** the compressed video is turned back into pictures. This is done by Vulkan Video, VAAPI or software, through FFmpeg.
- **Process the picture:** colour conversion, scaling, HDR and Dolby Vision. This is done by libplacebo, using Kodi's decisions about what the frame needs.
- **Combine and present:** the renderer combines the video with the menus. The desktop compositor puts it on the screen, then tells Kodi when it was shown.

At every handover, one part of Kodi is responsible for each frame. That part keeps the frame until the next stage confirms it's finished with it. Much of this build's stability comes from that rule. [Keeping frames in order](Kodi-Keeping-Frames-in-Order.md) explains it.

## Where to go next

The source is at [github.com/alpinepixels/wayland-hdr](https://github.com/alpinepixels/wayland-hdr). Report problems there, not to the Kodi project.


Each chapter opens with a short explanation, then an outline, then the detail. Read as far as you need.

**Using it**

- [Installing and running](Kodi-Installing-and-Running.md): building, packages, launching, choosing the renderer, decoder and GPU.
- [Settings and picture options](Kodi-Settings.md): the video and display settings, and what each one does.
- [Player Process Information](Kodi-Player-Process-Information.md): reading the playback information window.
- [Gamescope](Kodi-Gamescope.md): running Kodi inside Gamescope with HDR.

**How it works**

- [How playback works](Kodi-How-Playback-Works.md): one video frame from the file to the screen.
- [HDR, Dolby Vision and colour](Kodi-HDR-and-Dolby-Vision.md): what Kodi does with each video format.
- [libplacebo](Kodi-Libplacebo.md): the library that processes the picture, and what it makes possible.
- [The Vulkan renderer](Kodi-Vulkan-Renderer.md): why Vulkan, and what it needs from your system.
- [Desktops, HDR switching and refresh rate](Kodi-Desktops-and-Display.md): how Kodi works with KDE and GNOME.
- [Keeping frames in order](Kodi-Keeping-Frames-in-Order.md): the rule that keeps playback stable.
- [Audio, network and the main loop](Kodi-Audio-Network-and-Add-ons.md): how audio is tracked, network playback, and the main loop.
- [Python add-ons](Kodi-Python-Add-ons.md): how add-ons are run, tracked and shut down.

**When something goes wrong**

- [Logs and the flight recorder](Kodi-Diagnostics.md): what to collect and how.
- [What's been tested](Kodi-Testing-and-Limits.md): tested hardware and desktops, and known limits.
- [Glossary](Kodi-Glossary.md): the terms used in these pages.

**For Kodi developers**

- [Fixes that could stand alone](Kodi-Standalone-Fixes.md): bug fixes that could be useful to official Kodi on their own.

**Looking ahead**

- [Beyond Wayland, and thanks](Kodi-Beyond-Wayland.md): where the same design could go next, and what this build is and isn't.

