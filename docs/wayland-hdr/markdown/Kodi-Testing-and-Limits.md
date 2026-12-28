# What's been tested

This page lists the hardware and desktops this build has been run on, what hasn't been tried, and the known limits. If your setup isn't listed, it may well work; it just hasn't been checked.

This chapter covers:

- tested hardware;
- tested desktops;
- what to expect on older desktops and drivers;
- tested formats and decoders;
- automated tests;
- performance;
- platforms;
- known limits.

## Hardware

| GPU | Driver | Notes |
|---|---|---|
| AMD Radeon RX 7800 XT | Mesa RADV | The main development machine; most testing was done here. |
| Intel UHD Graphics 630 (Coffee Lake) | Mesa ANV | Works. Vulkan HEVC decoding needs the HuC firmware loaded (see [Installing and running](Kodi-Installing-and-Running.md#intel-notes)). It's a weak GPU, so the output format can make a big difference to smoothness. |
| NVIDIA | NVIDIA driver | Tested through PRIME offload, with the NVIDIA GPU rendering and another GPU driving the screen. A screen connected straight to an NVIDIA GPU hasn't been tested. |

AMD and Intel were tested with Mesa 26.3.2. Mesa 25.1 is the oldest version with the Wayland colour support this build needs.

## Desktops

| Desktop | Minimum | Tested on | HDR | Refresh-rate and HDR mode switching |
|---|---|---|---|---|
| KDE Plasma | 6.4 | 6.8.4 | Yes | Yes |
| GNOME | 48 | 51.2 | Yes | Yes, on by default |
| Gamescope | 3.17.2 | 3.17.4 | Yes, with Kodi's HDR layer | No; see [Gamescope](Kodi-Gamescope.md#what-gamescope-cant-do) |

Other Wayland desktops haven't been tested. HDR needs Wayland's colour-management protocol. The minimum versions are the first releases with that protocol; this build hasn't been run on those exact versions, only on the newer ones listed.

## Older desktops and drivers

Below the minimum versions, this build still runs and plays everything. What you lose is HDR output. This comes from how the code behaves; nobody has run it on those versions.

- **Older KDE Plasma or GNOME.** Plasma before 6.4 and GNOME before 48, such as GNOME 46 on Ubuntu 24.04, don't have the final version of Wayland's colour-management protocol. Earlier Plasma 6 releases had only a draft version, which this build doesn't use. Kodi notices the protocol is missing when it starts and treats the screen as SDR. It never sends HDR without being able to describe it.
- **Mesa older than 25.1.** The Vulkan driver can't let Kodi describe its own colour on Wayland, so Kodi refuses the HDR route even on a new enough desktop. The result is the same: SDR.
- **Gamescope older than 3.17.2.** The mouse pointer stays on screen over the video. Before 3.17.1, HDR colour information can also be corrupted on its way to the desktop, and fullscreen requests go unanswered; see [Gamescope](Kodi-Gamescope.md#what-you-need).

On an SDR-only setup:

- HDR and Dolby Vision videos, FEL included, are tone mapped to SDR, exactly as on an SDR screen.
- The output is 8-bit SDR. Linear FP16 and 10-bit HDR output need the same protocol.
- Automatic switching to HDR mode does nothing, because there's no HDR output to switch to. Refresh-rate matching uses a separate service and should still work, but hasn't been tested there.
- Player Process Information shows what's really happening: SDR output, with tone mapping Active.

## Formats and decoders

- SDR, HDR10, HDR10+ and HLG.
- Dolby Vision profiles 5, 7 FEL, 7 MEL, 8.1, 8.4 and 10.
- Vulkan Video, VAAPI and software decoding, on the Vulkan renderer.
- VAAPI and software decoding on the OpenGL renderer.
- Live switching between SDR and HDR videos, refresh rates, and windowed and fullscreen.

## Automated tests

The automated tests run with `kodi-test`, built alongside Kodi. As well as the normal build, they were run under three of the compiler's error checkers, which catch mistakes that ordinary testing misses:

- **AddressSanitizer and LeakSanitizer** catch memory used after it's freed, reads past the end of a buffer, and memory that's never freed.
- **UndefinedBehaviorSanitizer** catches arithmetic overflow, misaligned reads and other code whose result the C++ language doesn't define.
- **ThreadSanitizer** catches two threads using the same data without a lock.

| Run | Test suites | Tests | Passed | Skipped |
|---|---|---|---|---|
| AddressSanitizer, LeakSanitizer and UndefinedBehaviorSanitizer | 814 | 11,642 | 11,623 | 19 |
| ThreadSanitizer | 814 | 11,642 | 11,623 | 19 |

The skipped tests need a real GPU and display, which the checker builds don't use. Another 750 tests are disabled in the code. The problems these runs found are fixed, and several are listed in [Fixes that could stand alone](Kodi-Standalone-Fixes.md#undefined-behaviour).

These runs were made on 28 December 2026, on the source just before the latest renderer changes were merged in. They haven't yet been repeated on the exact revision these pages describe.

## Performance

This build only draws when something changes: a new video frame, or a change to the menus. Between frames it gives the GPU no drawing work, so the GPU can drop into its low-power states. On a 24 fps film at a matching 23.98 Hz there are about 42 ms between frames, and this build keeps the GPU busy for only a small part of that time. Video decoding and the desktop's own drawing still go on.

In this test, at 23.98 Hz, this build drew 29% less GPU power than mpv on the same Dolby Vision profile 7 FEL film. At 144 Hz the two were close.

### How it was measured

- **System:** AMD Ryzen 5 9600X with a Radeon RX 7800 XT, Fedora KDE on Wayland, 3840 × 2160 with HDR on.
- **Players:** this build at revision `de55775969` with default settings, and mpv, built against the same FFmpeg 9.1 and libplacebo versions. Both used Vulkan hardware decoding, played fullscreen, and passed Dolby TrueHD audio through to the receiver.
- **Material:** the same Dolby Vision profile 7 FEL film, the most demanding kind this build plays.
- **Output:** each player used its own output format: linear FP16 for this build, and 16-bit UNORM, which mpv selects on Wayland.
- **Timing:** 20 seconds for playback to settle, then a 90-second average.
- **Tools:** Linux process statistics, the kernel's GPU engine counters, and AMD's GPU sensors, all read from outside the players. GPU power is the graphics card's own reading, as reported by the AMD driver, not the power of the whole system. The flight recorder was off.
- **CPU:** a percentage of one logical CPU core. The player and KWin, the desktop's compositor, were measured separately. Memory is resident set size (RSS).

### Results

| Measure | This build, 144 Hz | mpv, 144 Hz | This build, 23.98 Hz | mpv, 23.98 Hz |
|---|---|---|---|---|
| GPU power | 36.60 W | 37.63 W | 25.76 W | 36.25 W |
| GPU utilisation | 9.74% | 10.74% | 6.91% | 8.28% |
| GPU memory activity | 4.13% | 4.51% | 3.12% | 3.52% |
| Player CPU | 5.98% | 3.84% | 6.06% | 4.46% |
| KWin CPU | 3.63% | 3.40% | 1.20% | 1.34% |
| Combined CPU | 9.61% | 7.24% | 7.26% | 5.80% |
| Memory (RSS) | 572.53 MiB | 308.70 MiB | 561.04 MiB | 308.40 MiB |
| GPU core clock | 181 MHz | 194 MHz | 131 MHz | 158 MHz |
| GPU memory clock | 459 MHz | 528 MHz | 480 MHz | 491 MHz |

What the numbers show:

- **The difference is at 23.98 Hz.** There, this build's GPU power drops by about 11 W, while mpv's barely moves. At 144 Hz, the display and KWin do most of the work at every refresh, whatever the player does, so the two end up within about 1 W.
- **This build's GPU work doesn't follow the refresh rate.** It used about 4 seconds of graphics time over the same stretch of film at 23.98, 120 and 144 Hz. So letting Kodi switch the display to the video's frame rate saves the most power.
- **Turning off mpv's peak detection didn't close the gap.** With it off, mpv did about the same GPU work as this build, but still drew 44.70 W. Across three mpv runs at 23.98 Hz, mpv drew between 36 and 45 W, while this build stayed at 26 W.
- **This build uses more CPU and memory.** Kodi is a whole media centre, with its skin, library and add-on services, where mpv is a player. Its CPU use stays at about 6% at every refresh rate.
- **120 Hz is a poor mode on this TV.** This build drew 54.23 W there, because the GPU's memory couldn't drop to a lower speed at that mode. That comes from the display mode, not the player.

These results are for this hardware and these settings. Other GPUs, drivers and displays will give different numbers.

## Platforms

This build runs on **Linux with Wayland** only. The Vulkan renderer and the display integration haven't been written for X11, for Linux without a desktop (GBM), or for other operating systems.

## Known limits

**Video**

- Kodi doesn't send a Dolby Vision signal to the TV. It does the Dolby Vision processing itself and sends HDR.
- Per-scene HDR10+ information is used for processing, but isn't passed on to the desktop or TV.
- HLG is converted to PQ or SDR, not sent as HLG.
- Vulkan Video decoding can't be used with the OpenGL renderer.
- Peak detection's Auto and On settings behave the same.

**Display**

- Gamescope can't change refresh rate or HDR mode while running.

**Hotkeys**

- Alt+F11 cycles through tone-mapping curves, including ACES, which isn't supported.
- F11 (toggle HDR) does nothing on Wayland, because Kodi switches HDR automatically.

**The information window**

- It shows what Kodi sends to the desktop, not what the TV receives.
- It doesn't show which GPU decoded the video, only which one rendered it.
