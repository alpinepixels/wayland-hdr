# Wayland HDR technical documentation

These pages explain how to install and use Wayland HDR, how it works, and which of its fixes could help Kodi itself. Start with the [Overview](markdown/Kodi-Overview.md).

## Getting started

- [Overview](markdown/Kodi-Overview.md). A personal fork of Kodi for Linux that plays HDR and Dolby Vision properly, and shows you exactly what it's doing. Not affiliated with the Kodi project.
- [Installing and running](markdown/Kodi-Installing-and-Running.md). What to install, how to build Kodi, and how to start it with the renderer, decoder and GPU you want.
- [Settings and picture options](markdown/Kodi-Settings.md). Kodi's video and display settings, what each one does, and when you'll see it.
- [Player Process Information](markdown/Kodi-Player-Process-Information.md). The window that shows what's in the file, what Kodi did with it, and what went to the screen.
- [Gamescope](markdown/Kodi-Gamescope.md). Running Kodi inside Gamescope with HDR, using one command.

## How it works

- [How playback works](markdown/Kodi-How-Playback-Works.md). One video frame's journey from the file to your screen.
- [HDR, Dolby Vision and colour](markdown/Kodi-HDR-and-Dolby-Vision.md). What each video format is, and what Kodi does with it on SDR and HDR screens.
- [libplacebo](markdown/Kodi-Libplacebo.md). The library that turns a decoded frame into the picture you see, and what it makes possible.
- [The Vulkan renderer](markdown/Kodi-Vulkan-Renderer.md). Why Kodi draws with Vulkan, and what it needs from your GPU.
- [Desktops, HDR switching and refresh rate](markdown/Kodi-Desktops-and-Display.md). How Kodi works with KDE and GNOME to show HDR and match the screen to the video.
- [Keeping frames in order](markdown/Kodi-Keeping-Frames-in-Order.md). The few simple rules that keep playback from freezing, flashing or crashing.
- [Audio, network and the main loop](markdown/Kodi-Audio-Network-and-Add-ons.md). Changes outside the video path: how audio is tracked, network playback, and a main loop that only works when there is work to do.
- [Python add-ons](markdown/Kodi-Python-Add-ons.md). How Kodi runs add-ons, keeps track of what they own, waits for their work, and shuts them down cleanly.

## When something goes wrong

- [Logs and the flight recorder](markdown/Kodi-Diagnostics.md). What to collect when something goes wrong, and how.
- [What's been tested](markdown/Kodi-Testing-and-Limits.md). The hardware and desktops this has run on, and the known limits.
- [Glossary](markdown/Kodi-Glossary.md). The terms used in these pages, explained plainly.

## For Kodi developers

- [Fixes that could stand alone](markdown/Kodi-Standalone-Fixes.md). Bug fixes in this fork that could be useful to official Kodi on their own, with the files and commits for each.

## Looking ahead

- [Beyond Wayland, and thanks](markdown/Kodi-Beyond-Wayland.md). Where the same design could go next, what this build is and isn't, and thanks to the people it builds on.

## Reading offline

`Kodi-Technical-Documentation.html` holds every chapter in one file, with navigation and search. Download it and open it in a browser; it works without an internet connection.

## Editing these pages

- `markdown/` holds the chapters, and `images/` the screenshots.
- `docs-manifest.json` sets the chapter order and titles.
- `tools/` builds the HTML. It needs Python 3 with the `Markdown` and `beautifulsoup4` packages, and Graphviz for the diagrams.

To rebuild the HTML after editing a chapter:

```sh
python3 tools/build_site.py --root .
```
