# Contributing to Wayland HDR

Wayland HDR is an independent build of Kodi for Linux. It isn't official Kodi, and the Kodi team doesn't support it.

## Reporting a problem

Open an issue in this repository, using the **Problem report** template. Please don't report problems with this build on Kodi's forum or bug tracker.

A good report says:

- the version, from Kodi's About screen or the top of the log, for example `22.0-RC1-WaylandHDR`;
- your GPU, driver and Mesa version;
- your desktop and its version, for example KDE Plasma 6.8 or GNOME 51;
- what kind of file it was, for example Dolby Vision profile 7 FEL or HDR10;
- what you expected, and what happened instead.

A screenshot of the Player Process Information window helps with picture problems. For stutter, freezes or crashes, a flight recording is the most useful thing you can send; [Logs and the flight recorder](../docs/wayland-hdr/markdown/Kodi-Diagnostics.md) explains how to make one. Check a recording before you attach it, because it includes some details of your system.

## Fixes for Kodi itself

Some bugs found here also affect official Kodi. They're listed in [Fixes that could stand alone](../docs/wayland-hdr/markdown/Kodi-Standalone-Fixes.md). A fix meant for Kodi should go to Kodi, following Kodi's own [contributing guide](../docs/CONTRIBUTING.md), not to this repository.

## Changes to this build

Pull requests are welcome. Please open an issue first for anything large, so it can be discussed before you put the work in. The design rules every change follows are in [Keeping frames in order](../docs/wayland-hdr/markdown/Kodi-Keeping-Frames-in-Order.md).
