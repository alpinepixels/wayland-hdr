# Settings and picture options

This build's video and display settings fall into two groups. Video settings during playback change how the current video looks. Display settings change what Kodi sends to the screen for every video.

This chapter covers:

- how the video settings menu decides what to show;
- each picture option and what it does;
- the display, renderer and GPU settings;
- automatic refresh-rate and HDR switching.

## The video settings menu only shows what applies

During playback, open the video settings from the player controls. The menu checks the video that's playing and the screen it's going to, and adjusts its list to match:

- **An option that can affect this video** is shown and can be changed.
- **An option that exists but can't affect this video right now** is shown greyed out. For example, brightness and contrast are greyed out while an HDR10 video goes to an HDR screen untouched.
- **An option that means nothing for this video** is hidden. For example, the tone-mapping options are hidden for SDR video.

So you don't have to know the theory to use the menu. If something can be changed, changing it will do something.

These settings are saved per file, like Kodi's other video settings. **Set as default for all media** saves them for every file.

## Picture options

These are processed by libplacebo; [libplacebo](Kodi-Libplacebo.md) explains it.

| Option | Choices | What it does |
|---|---|---|
| **Video scaling method** | Auto, Lanczos3, Spline36, Bicubic (Mitchell), Bicubic (Catmull-Rom) | The filter used to enlarge the picture, and to rebuild the colour detail that video stores at lower resolution. Auto uses Lanczos3, a sharp, high-quality filter. Shrinking always uses a soft filter that avoids shimmer. |
| **Debanding** | Off, Low, Medium, High | Smooths visible steps in smooth gradients, such as skies and dark scenes. Higher levels remove more banding but can soften fine detail. |
| **Brightness** and **Contrast** | 0–100, default 50 | Picture adjustments. They work whenever Kodi is already processing the colour of the video. They're greyed out when the video goes to the screen unchanged, or when Dolby Vision processing is active. |
| **Tone mapping** | Off, Spline, BT.2390, Reinhard, Hable | The curve used to fit an HDR10 video into an SDR screen's smaller brightness range. Each has a slightly different look; BT.2390 is the industry reference. |
| **Tone mapping parameter** | Number | Only used by Reinhard, as its contrast. |
| **Peak detection** | Off, Auto, On | Measures how bright each scene really is, so tone mapping to SDR can use the whole range. Only for HDR10 without Dolby Vision or HDR10+. Auto and On currently behave the same. |

**Deinterlacing** is automatic for interlaced video.

## Display settings

The renderer, GPU and output-format settings are under **Settings → Player → Videos**. GUI output mode is under **Settings → System → Display**.

![Settings, Player, Videos: graphics renderer, rendering GPU, decoder and output formats](../images/settings-player-engine.jpg)

*Settings → Player → Videos: the renderer, rendering GPU, decoder and output formats.*

| Setting | Choices | What it does |
|---|---|---|
| **Graphics renderer** | Auto, Vulkan, OpenGL | Which renderer Kodi uses. Auto prefers Vulkan and falls back to OpenGL. Needs a restart. |
| **Rendering GPU** | Auto, or a GPU from the list | Which GPU does the rendering, on a machine with more than one. Lets you render on a powerful GPU while the screen is connected to another. Needs a restart. |
| **SDR video output format** | Auto, Linear FP16, 8-bit | How precisely colour is stored in the image sent to the screen during SDR video. Auto uses Linear FP16 where the system supports it. |
| **HDR video output format** | Auto, Linear FP16, Packed 10-bit PQ | The same, for HDR video. |
| **GUI output mode** | SDR, HDR | Whether the menus are drawn in SDR or HDR. In SDR, Kodi switches to HDR for HDR video and back afterwards. In HDR, the menus stay in HDR, even during SDR video. This doesn't change the display's own mode; see [Desktops](Kodi-Desktops-and-Display.md#three-separate-things). |

**Classic skin colours** is under **Settings → Interface → Skin**, at the Advanced settings level. It's on by default. High-precision output can make skins look slightly washed out, because their colours were designed for 8-bit output. This setting keeps their original deep blacks and contrast. It doesn't affect video and applies immediately.

### Which output format to use

- **Linear FP16** stores 16 bits per colour in linear light. It keeps the most precision. It can also be cheaper, because Kodi skips the final conversion to the TV's signal format and leaves it to the desktop, but each image is twice the size of the other formats. Which is faster depends on the GPU.
- **8-bit** (SDR) and **Packed 10-bit PQ** (HDR) are the conventional formats. Use them if FP16 doesn't work well on your system.

If your system can't use the format you chose, Kodi falls back to the conventional format. The picture is processed the same way either way; only the storage changes.

## Matching the screen to the video

These are under **Settings → Player → Videos**. They work on KDE Plasma and GNOME; see [Desktops, HDR switching and refresh rate](Kodi-Desktops-and-Display.md).

![Settings, Player, Videos: refresh rate and HDR switching](../images/settings-player-playback.jpg)

*The refresh-rate and HDR switching settings.*

| Setting | Default | What it does |
|---|---|---|
| **Adjust display refresh rate** | On start/stop | Changes the screen's refresh rate to suit the video's frame rate, then changes it back afterwards. A 23.976 fps film looks smoother at 23.976 Hz than at 60 Hz. |
| **Automatically switch display to HDR** | Off | Turns on the display's HDR mode for HDR video, and restores the previous mode afterwards. |
| **Automatically switch display to SDR** | Off | Turns HDR off for SDR video, and restores the previous mode afterwards. |

These change the **display's** mode. Even with them off, Kodi still tells the desktop whether each video is HDR or SDR, and the desktop shows it correctly in whatever mode the display is in.

Refresh-rate and HDR switching only happen in fullscreen.
