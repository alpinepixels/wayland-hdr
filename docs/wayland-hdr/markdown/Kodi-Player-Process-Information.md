# Player Process Information

The Player Process Information window answers the question "what is this build actually doing with this video?" Open it during playback from the player controls.

It shows what the file contains, how it's being decoded and processed, what's being sent to the desktop, and how hard the CPU and GPU are working. It has three parts:

- **Video** and **Audio**, each split into **Source** (what's in the file) and **Output** (what Kodi produces from it).
- **More…**, a longer technical list for video, plus live GPU details.
- **System**, a grid of CPU, GPU, memory and frame-rate measurements with Now / Min / Avg / Max columns.

Rows only appear when Kodi actually knows the value. A row that's missing means "not known yet" or "doesn't apply". It never means zero, and Kodi never guesses.

## Video

![Player Process Information, Video tab, playing a Dolby Vision profile 7 FEL film](../images/ppi-video-fel.jpg)

*The Video tab during a Dolby Vision profile 7 FEL film: decoded with Vulkan Video, processed by libplacebo, sent to the desktop as PQ in linear FP16.*

### Source

| Row | What it shows |
|---|---|
| Format | SDR, HDR10, HDR10+, HLG, or the Dolby Vision profile (P5, P7 FEL, P7 MEL, P8.1, P8.4, P10). |
| Metadata | Which HDR metadata the stream carries: Dolby Vision RPU, HDR10+ dynamic metadata, static HDR metadata. |
| Codec | Codec and profile, for example "H.265 (HEVC) Main 10". |
| Picture | Visible resolution and frame rate. The frame rate only appears once the stream has settled into a steady cadence. |
| Colour | Colour primaries and transfer, for example BT.2020 / PQ. |
| Bit depth | Bits per sample in the decoded video. |

These describe the file, not what reaches the screen. A Dolby Vision file still shows as Dolby Vision here even if it's being played as its HDR10 base layer.

### Output

| Row | What it shows |
|---|---|
| Video pipeline | Graphics backend and decoder, for example "Vulkan / Vulkan Video" or "Vulkan / VAAPI". |
| Processing | The processing engine. This is always libplacebo. |
| Tone mapping | **Active** when Kodi is tone mapping, **System managed** when the desktop is doing it, **Not required** when the video already matches the output. |
| Video output | The signal Kodi hands to the desktop: "SDR • BT.709" or "PQ • BT.2020". |
| Native output format | How the image sent to the screen stores each pixel, for example "A2B10G10R10 UNORM" (packed 10-bit) or "RGBA16 FP16 • linear". |
| Scaling | Upscale, Downscale or Mixed scaling. |

**"· configured".** Video pipeline, Processing and the detailed tone-mapping rows sometimes end in "· configured". It means Kodi knows which renderer and settings are set up, but hasn't yet confirmed that the current frame went through them. You'll mostly see it briefly after starting or seeking. Without the suffix, the value has been confirmed for the frame on screen.

## Audio

**Source** shows the selected audio stream: format, channels, sample rate, bit depth and bitrate.

![Player Process Information, Audio tab, passing Dolby TrueHD with Atmos through](../images/ppi-audio.jpg)

*The Audio tab with Dolby TrueHD and Atmos passed through to the receiver, packed for HDMI.*

**Output** depends on how the audio leaves Kodi:

- **PCM**: format, channel layout and sample rate are what the audio device was actually opened with, which can differ from the source after downmixing or resampling.
- **RAW / IEC-packed** (passthrough): the rows show the encoded stream being passed through, for example TrueHD at its own rate and channel count, not the PCM carrier.

The Route row shows which of these is in use.

## More…

More… lists everything in the Video section in more detail, grouped under these headings:

![Player Process Information, More list, with a captured FEL frame](../images/ppi-more-fel.jpg)

*The More… list for the same FEL film. The RPU was verified on a captured frame, and the enhancement layer's residual and NLQ processing are active.*

- **Source**: container, codec, profile, level, coded and display size, frame rate, scan type, pixel format, primaries, transfer, matrix, range and chroma location.
- **HDR**: shown for HDR sources. HDR format and structure, profile and level, and for Dolby Vision the DV version, base layer, enhancement layer, RPU and BL compatibility ID.
- **Static HDR metadata**: mastering display, white point, mastering maximum and minimum luminance, MaxCLL and MaxFALL. Values are shown as the stream carries them, without units.
- **Decode**: decoded size, surface bit depth, and how frames reach the renderer (Vulkan Video, VAAPI import, software import, external image import).
- **Output video processing**:
  - Renderer.
  - **Rendering GPU**: the GPU doing the rendering. On a PRIME offload setup it reads "*render GPU*, shown through *display GPU*".
  - Render target format.
  - **Tone mapping**: the curve, for example "Spline · configured", or "Compositor · requested".
  - Tone mapping route: HDR to SDR, HDR to HDR, HLG to PQ or HLG to SDR.
  - **RPU processing** for Dolby Vision: Verified, Not applied or Unknown.
  - Scaling.
- **Presentation**: target transfer (PQ and HLG only), video output and native output format.
- **GPU details**: GPU model, Kodi graphics and video engine usage, GPU and memory clocks, VRAM used / total. These are only measured while the More… list has focus, and a value older than 3 seconds is hidden rather than left showing.

**RPU processing** reports on the last frame the desktop confirmed showing. **Verified** means that frame went out with its Dolby Vision metadata applied.

### FEL frame capture

When a Dolby Vision Profile 7 FEL file is playing, opening the window captures one frame and follows it through the pipeline. If each stage succeeds, these rows are added:

- HDR: RPU "Valid · captured frame".
- Processing: "libplacebo · captured frame matched" and "FEL residual · NLQ active". The second line confirms the enhancement layer was fed into libplacebo for that frame.
- Presentation: "Render submission · Accepted" and "Frame presentation · Confirmed".

These rows describe the one captured frame, not every frame since. The capture is cancelled when you close the window, or if playback, the display or the video settings change before it completes. Reopen the window to capture again.

These rows confirm the enhancement layer was decoded, used and presented. They don't check the resulting pixels against a reference.

## System

Each row has **Now**, **Min**, **Avg** and **Max** columns, except screen resolution and monitored playback time. Min, Avg and Max cover the current playback, and reset when a new file starts. **Now** shows N/A when there's no recent reading. For CPU and RAM that's after 3 seconds, and for CPU temperature after 2 minutes. Min, Avg and Max keep their values.

![Player Process Information, System tab, during FEL playback at 24 Hz](../images/ppi-system.jpg)

*The System tab during FEL playback at 24 Hz. The menus redraw only when something changes, so GUI FPS sits near zero while video runs at 24 fps.*

| Row | What it measures |
|---|---|
| Screen resolution | Current mode. Refresh rate is shown in fullscreen only. |
| GUI FPS | How often Kodi draws its interface. This is not the video frame rate. |
| Video FPS | Video frames the desktop confirmed showing, counting only frames that changed. This is the real delivered rate, on both the Vulkan and OpenGL renderers, and it can be lower than the file's frame rate if frames are being dropped. |
| RAM, CPU usage, CPU temperature | System-wide readings from `/proc` and the configured hwmon sensor. |
| GPU usage / Busiest engine | Whole-GPU utilisation. The label switches to Busiest engine on drivers that only report per-engine figures. |
| VRAM, GPU temperature, GPU power | From the AMD, Intel or NVIDIA driver interfaces. Which ones appear depends on the driver and sensors. |
| Kodi graphics, Kodi video | Kodi's own share of the GPU's graphics and video engines, taken from the kernel's per-process accounting on AMD and Intel. On NVIDIA only Kodi video is available. |
| Monitored playback time | How long measurements have been collected during this playback. After playback stops it keeps showing the final total. |

## What the window can't tell you

- **What the TV receives.** Video output and native output format describe what Kodi sends to the desktop. The desktop and the TV can still change it. The window has no connector, EDID or HDMI-link information.
- **Whether the decoder and render GPU are the same.** Rendering GPU names the render device, but nothing shows which GPU decoded the frame, or whether frames were copied between GPUs.
- **Which decoder you asked for.** Video pipeline shows the decoder that actually produced the frame. Your setting isn't shown alongside it.
- **Whether audio is reaching your ears.** Audio output shows what the device was opened with, not what the speakers or receiver are doing.

## For developers

Where it lives:

- `xbmc/dialogs/GUIDialogPlayerProcessInfo.cpp`: builds the rows, handles the FEL capture, the GPU detail rows and the Rendering GPU row, and refreshes the lists about every 100 ms.
- `xbmc/dialogs/PlayerInfoVideoViewModel.cpp`, `PlayerInfoAudioViewModel.cpp`: turn playback state into the labels above.
- `xbmc/guilib/guiinfo/SystemGUIInfo.cpp`: the System grid.
- `xbmc/utils/GpuTelemetryService.cpp`, `GpuTelemetryLinux.cpp`: CPU, GPU and frame-rate measurement.
- `addons/skin.estuary/xml/DialogPlayerProcessInfo.xml`: layout. Lists 5561–5565 are video source, video output, audio source, audio output and More….

Tests: `TestPlayerInfoVideoViewModel`, `TestPlayerInfoAudioViewModel`, `TestPlayerInfoDialogBinding`, `TestFelVideoCapture`, `TestSystemGUIInfo`, `TestGpuTelemetryService`, `TestGpuTelemetryLinux`.

Prepared but not shown yet:

- A chroma subsampling row, which has no label yet.
- Technical audio rows (backend, device, output layout), which no list displays.
- Aspect ratio, decoded format, peak detection and target primaries, which are declared but not filled in.
