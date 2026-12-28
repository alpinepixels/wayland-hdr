# HDR, Dolby Vision and colour

HDR video can show brighter highlights and richer colour than ordinary video, but only if every step between the file and the screen handles it correctly. This chapter explains what this build does with each kind of video, and what it sends to the screen.

This chapter covers:

- the video formats, in plain terms;
- what this build does with each one;
- how HDR fits on an SDR screen, and SDR on an HDR screen;
- how the menus look right in both;
- what this build tells the desktop, and what it doesn't.

## The formats

- **SDR** is ordinary video, made for a screen of about 100 nits. Almost everything that isn't labelled HDR is SDR.
- **HDR10** describes brightness on an absolute scale (called **PQ**) up to 10,000 nits. It carries one set of brightness information for the whole film, called static metadata.
- **HDR10+** is HDR10 with extra brightness information for each scene, called dynamic metadata.
- **HLG** is a broadcast HDR format. It is designed to look acceptable on an SDR screen without any processing.
- **Dolby Vision** adds per-frame instructions, called the **RPU**, that say how to shape the picture for the screen. It comes in several profiles:
  - **Profile 5:** a single layer that only looks right once the RPU has been applied.
  - **Profile 7:** a base layer plus an enhancement layer. **MEL** (minimal enhancement layer) uses the enhancement layer barely or not at all. **FEL** (full enhancement layer) carries real picture detail in it.
  - **Profile 8.1:** an HDR10 picture plus an RPU. It plays as HDR10 without the RPU, and better with it.
  - **Profile 8.4:** an HLG picture plus an RPU.
  - **Profile 10:** Dolby Vision for AV1 video.

## What this build does with each format

Kodi reads the format from the file and decides how to process it. The decision is made once for each video and screen, and every renderer follows it. Kodi never quietly plays something else: if a file can't be processed properly, Kodi uses only a fallback it can prove is correct, or refuses.

![Player Process Information, Video tab, playing a Dolby Vision profile 5 episode](../images/ppi-video-dv5.jpg)

*Dolby Vision profile 5, which has no plain HDR10 picture underneath, played with its RPU applied and sent out as PQ.*

| Format | What this build does |
|---|---|
| SDR | Shows it as SDR. On an HDR output, it's mapped to the standard SDR brightness so it looks as it should. |
| HDR10 | On an HDR screen, sends it as HDR, adapted to the screen's peak brightness. On an SDR screen, tone maps it. |
| HDR10+ | Uses the per-scene information when tone mapping, if libplacebo was built with HDR10+ support. Otherwise plays it as HDR10. |
| HLG | Converts it to PQ for an HDR screen, or to SDR. |
| Dolby Vision 5 | Applies the RPU. Profile 5 has no plain fallback, so it needs a valid RPU. |
| Dolby Vision 7 FEL | Decodes both layers, pairs each frame with its enhancement layer and RPU, and rebuilds the full picture. |
| Dolby Vision 7 MEL | Applies the RPU to the base layer. |
| Dolby Vision 8.1 | Applies the RPU. If the RPU can't be used, plays the HDR10 base. |
| Dolby Vision 8.4 | Applies the RPU, or plays the HLG base. |
| Dolby Vision 10 | Applies the RPU, or plays the HDR10 or HLG base. |

The result of Dolby Vision processing is a finished HDR (or SDR) picture. Kodi does the Dolby Vision work itself and sends the result to the desktop as ordinary HDR. It doesn't send a Dolby Vision signal to the TV.

The Player Process Information window shows the format of the file under **Source**. **Output** shows what Kodi made of it. A Dolby Vision file is still listed as Dolby Vision under Source even when it plays from its base layer.

## HDR on an SDR screen

An SDR screen can't show HDR's brightest highlights. **Tone mapping** squeezes the HDR brightness range into the SDR range, keeping detail in both shadows and highlights. You can choose the curve in the video settings; see [Settings](Kodi-Settings.md#picture-options).

**Peak detection** measures how bright each scene of an HDR10 video actually is, so tone mapping can use the screen's full range instead of reserving room for highlights that never come.

When Kodi does the tone mapping itself, you get the same result on any desktop. When the desktop is set up to do the tone mapping, the Player Process Information window shows **System managed**.

## SDR on an HDR screen

When the output is HDR, SDR video and the menus are placed at 203 nits, the reference level for SDR white within HDR (ITU-R BT.2408), so they don't look too dim or too bright next to HDR content.

## The menus

Kodi's menus are drawn in high precision and combined with the video in the same pass. When the output is HDR, the menus are mapped to the same 203-nit level and converted to HDR colour, so they look the same whether the video underneath is SDR or HDR.

Skins were designed for 8-bit output. In high precision they can look slightly lighter in dark areas. **Classic skin colours**, on by default, keeps their original look. See [Settings](Kodi-Settings.md#display-settings).

## What this build tells the desktop

Each image Kodi hands to the desktop comes with a description of its colour, using Wayland's colour-management protocol:

- whether it's SDR or HDR, and which colour space;
- for HDR, the brightness information: the mastering display's range and the content's brightest levels.

The desktop uses this to show the image correctly in whatever mode the display is in. It's a description of the whole video: Kodi doesn't send per-scene HDR10+ or Dolby Vision information to the desktop, because it has already applied it to the picture.

Telling the desktop the image is HDR is different from switching the display into HDR mode. [Desktops, HDR switching and refresh rate](Kodi-Desktops-and-Display.md) covers switching the display.

## How the output is stored

Separately from SDR or HDR, the image sent to the screen can be stored in different ways:

- **Linear FP16:** 16 bits per colour in linear light. The desktop does the final conversion.
- **8-bit** for SDR, or **packed 10-bit PQ** for HDR: the conventional formats, already in the TV's signal format.

The choice doesn't change the processing before the output stage, only how the final result is stored. See [Settings](Kodi-Settings.md#which-output-format-to-use).

## For developers

- Format detection: `xbmc/cores/VideoPlayer/DVDCodecs/Video/VideoColorStateFFmpeg.cpp`.
- The per-format decisions: `xbmc/cores/VideoPlayer/VideoColorPolicy.cpp`.
- What goes to the desktop: `xbmc/cores/VideoPlayer/VideoOutputContractBuilder.cpp`, `xbmc/windowing/wayland/ColorManager.cpp`.
- Menu brightness and HDR mixing: `xbmc/rendering/vulkan/VulkanCompositionColor.h`.
