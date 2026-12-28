# Desktops, HDR switching and refresh rate

On Wayland, Kodi doesn't drive the screen itself. It hands each finished image to the desktop's compositor, and the compositor puts it on the screen. This chapter explains how Kodi and the desktop work together to show HDR correctly and to match the screen to the video.

This chapter covers:

- the three separate things: what the menus are drawn in, describing the image, and changing the display mode;
- how the refresh rate is chosen;
- KDE Plasma;
- GNOME;
- what happens while the display is changing.

## Three separate things

People often mix these up, so it's worth being exact. Each is controlled separately.

![Settings, System, Display: GUI output mode](../images/settings-gui-output.jpg)

*Settings → System → Display: GUI output mode, which decides whether the menus are drawn in SDR or HDR.*

**What the menus are drawn in.** The **GUI output mode** setting chooses whether Kodi draws its menus in SDR or HDR. In SDR mode, Kodi's output switches to HDR while HDR video plays and back to SDR afterwards. In HDR mode, Kodi's output stays HDR all the time, and SDR video and menus are placed at standard SDR brightness within it. This only changes what Kodi sends. It doesn't touch the display.

**Describing the image.** Every image Kodi hands over comes with a description: SDR or HDR, which colours, and for HDR how bright. This uses Wayland's colour-management protocol. The compositor uses it to show the image correctly, whatever mode the display is in. This always happens; there's nothing to turn on.

**Changing the display mode.** Kodi can also ask the desktop to change the display itself: its refresh rate, and whether HDR mode is on. This is what the **Adjust display refresh rate** and **Automatically switch display to HDR/SDR** settings control. See [Settings](Kodi-Settings.md#matching-the-screen-to-the-video).

These are independent. For example:

- The desktop is already in HDR mode, GUI output mode is SDR, automatic switching is off. The menus go out as SDR, and the desktop shows them at SDR brightness within its HDR picture. An HDR video goes out as HDR, and is shown as HDR. The display never changes mode.
- The desktop is in SDR mode, automatic HDR switching is on. When an HDR video starts, Kodi asks the desktop to turn the display's HDR mode on, and its output switches to HDR. When playback ends, both go back.
- GUI output mode is HDR, the desktop is in SDR mode, automatic switching is off. Kodi sends HDR, and it's up to the desktop to fit it to the SDR display.

Display changes only happen while video plays fullscreen. When playback ends, Kodi puts the display back the way it found it.

## Choosing the refresh rate

Kodi looks for the display mode that shows the video's frame rate most evenly, at the current resolution. In order of preference:

1. a refresh rate equal to the frame rate, for example 23.976 Hz for a 23.976 fps film;
2. a whole multiple of it, for example 47.952 Hz;
3. a rate that suits 3:2 pulldown, for example 24 fps film at 60 Hz, if nothing better exists.

If no mode is clearly best, Kodi leaves the display as it is.

## KDE Plasma

On KDE Plasma 6, Kodi changes the display through KDE's own output-configuration protocol, the same one KDE's display settings and `kscreen-doctor` use.

- Kodi only changes the display if the protocol is available, and only uses modes the display reports.
- It waits for KDE to confirm a change before carrying on.
- If you change the display yourself while a video plays, Kodi treats your change as final. It won't undo it when playback ends.

## GNOME

On GNOME, Kodi changes the display through GNOME's display-configuration service, the same one GNOME Settings uses. This is on by default.

To stop Kodi changing the display on GNOME, start it with:

```bash
KODI_MUTTER_NATIVE_ADAPTATION=0 kodi
```

Kodi still describes each image's colour either way. Like on KDE, it confirms each change, and leaves your own changes alone.

When GNOME changes the refresh rate, it briefly removes the display and adds it back. Kodi expects this: it stops presenting to the old display, waits for the new one, and carries on.

## Gamescope

Gamescope is different: Kodi runs inside it as its only window, and Gamescope's own size and refresh rate are fixed when it starts. Kodi can't change them. See [Gamescope](Kodi-Gamescope.md).

## What happens while the display changes

Changing the refresh rate or the HDR mode, going between windowed and fullscreen, or resizing the window all mean Kodi must present into a new image size or format. Kodi:

1. prepares the new output alongside the old one;
2. moves playback across to it;
3. retires the old output only once its GPU work has finished and the driver has returned its images.

Nothing is torn down while it's still in use. Playback is designed to carry on through the change; a brief pause while the display switches mode is normal.

## For developers

- Colour description: `xbmc/windowing/wayland/ColorManager.cpp`, `ImageDescriptionPreparationWayland.cpp`.
- Mode selection: `xbmc/windowing/DisplayModeSelector.cpp`.
- Display change control and restoring the display afterwards: `xbmc/application/ApplicationPlayer.cpp`.
- KDE: `xbmc/windowing/wayland/KWinPhysicalDisplayAdaptation.h`, `KWinNativeConfigurationSubmission.h`.
- GNOME: `xbmc/windowing/wayland/MutterDisplayConfiguration.h`, `MutterDisplayConfigTransactionOwner.h`.
- Window and output changes: `xbmc/windowing/wayland/WinSystemWayland.cpp`.
