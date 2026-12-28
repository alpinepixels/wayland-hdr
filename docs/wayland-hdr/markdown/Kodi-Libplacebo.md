# libplacebo

## What libplacebo is

libplacebo is a library that processes decoded video frames on the GPU and produces the image that is sent to the display.

A decoded frame is not yet ready to display. libplacebo performs the remaining steps:

- converting the frame's colour encoding to the display's;
- rebuilding the colour detail that video stores at reduced resolution;
- scaling the picture to the output size;
- applying Dolby Vision processing, including combining the enhancement layer for profile 7 FEL;
- adapting HDR brightness and colour to what the display can show, or to SDR;
- debanding and dithering.

The player describes the source frame and the output, and libplacebo works out and runs the processing in between. It runs on Vulkan, OpenGL and Direct3D 11.

This chapter covers:

- how this build uses libplacebo;
- what it gives Kodi;
- the options you can change;
- what libplacebo could do that this build doesn't offer yet;
- how the parts connect, for developers.

## How this build uses it

Both of this build's renderers, Vulkan and OpenGL, hand their video processing to libplacebo. Dolby Vision processing (including FEL), HDR10+ and HLG handling, HDR peak detection, debanding and the scalers all come from it.

The work is split cleanly:

- **Kodi decides.** It handles decoding, how long each frame lives, what the frame needs on this screen, and when the image is shown.
- **libplacebo does the image processing itself.**

## What it gives Kodi

- **Dolby Vision.** libplacebo applies the RPU for profiles 5, 8.1 and the other single-layer profiles, and fully rebuilds profile 7 FEL. Kodi pairs the base layer, enhancement layer and RPU for each frame; libplacebo combines them.
- **HDR on any display.**
  - HDR output to an HDR display, adapted to its peak brightness.
  - Tone mapping to SDR, with a choice of curve and optional peak detection.
  - HLG and HDR10+ handled automatically.
- **The same processing on both renderers.** The Vulkan and OpenGL renderers make the same decisions and ask libplacebo for the same processing. Vulkan has been tested much more thoroughly.
- **Frames used where they are.**
  - Vulkan Video frames are used in place, without a copy.
  - VAAPI frames are shared from GPU memory, without going through the CPU.
  - Software-decoded frames are uploaded to the GPU once.
- **Video and menus in one pass.** On Vulkan, libplacebo can draw the video and Kodi's menus straight into the image that goes to the display.

## What you can change

During playback, the video settings offer:

- the **scaling method** (Auto, Lanczos3, Spline36, and two Bicubic variants);
- **debanding** (Off, Low, Medium, High);
- **brightness** and **contrast**;
- the **tone-mapping** curve and its parameter;
- **peak detection**.

They're saved per file, and only shown when they apply to the video that's playing. [Settings and picture options](Kodi-Settings.md) explains each one.

## What libplacebo could do that this build doesn't offer yet

These are available in libplacebo, but this build doesn't offer them as settings yet. They currently run at libplacebo's defaults, or not at all:

- **More scalers.** Round (EWA) filters such as EWA Lanczos and Jinc, sigmoidal upscaling, and adjustable anti-ringing.
- **Dithering choices.** Blue-noise, ordered and error-diffusion dithering, and the dither depth.
- **Frame mixing.** Blending neighbouring frames to reduce judder when the frame rate and refresh rate don't match.
- **Film grain** for AV1 and H.274 streams.
- **Colour management.** ICC display profiles and 3D LUTs.
- **More picture adjustments.** Saturation, hue, gamma and colour temperature.
- **Gamut mapping modes** and finer tone-mapping controls.
- **Custom shaders.**

Offering one of these mostly means adding a setting and passing it to libplacebo; the processing already runs on both renderers. Because the menu hides options that don't apply, adding more won't crowd it.

## How it fits together

Kodi owns everything around the picture. libplacebo owns the processing in the middle.

```mermaid
%% Title: Where libplacebo sits
flowchart LR
  A[Decoded frame] --> B[Import]
  B --> C[Decide what it needs]
  C --> D[Describe to libplacebo]
  D --> E[libplacebo renders]
  E --> F[Image for the screen]
```

1. **Import.** The decoder's frame is turned into something libplacebo can read. Software frames are uploaded, VAAPI frames are shared from GPU memory, and Vulkan Video frames are used where they are. There's no way to feed Vulkan Video frames to the OpenGL renderer, so Kodi refuses that combination rather than copying.
2. **Decide.** Kodi works out what the frame needs on this output: pass it through, adapt it to the display's peak brightness, tone map it to SDR, apply Dolby Vision, and so on. This is also where Kodi refuses anything it can't do correctly.
3. **Describe.** Kodi describes the source frame, including its HDR and Dolby Vision information, the output, and the settings.
4. **Render.** libplacebo builds and runs the GPU work.
5. **Output.** On Vulkan, libplacebo usually draws video and menus together, straight into the image that goes to the screen. If that isn't possible, it renders into a separate image that's then copied. On OpenGL, it renders into a high-precision image that's then combined with the menus and presented.

On Vulkan, libplacebo shares Kodi's own GPU device, so decoding, processing and presentation all happen on one device. On OpenGL it uses Kodi's OpenGL context.

## Detail

### Dependencies

- **libplacebo 7.403.0 or newer.** Set `LIBPLACEBO_ROOT` to build against a particular install.
- **Dolby Vision support** in libplacebo (`PL_HAVE_DOVI` in its `config.h`). Without it, Kodi does no Dolby Vision processing.
- **Enhancement-layer support** for FEL: `pl_frame.enhancement_layer` and the NLQ parameters in `pl_dovi_metadata`. This is what combines the enhancement layer with the base layer.
- **FFmpeg 9.1 or newer.** Build it with Vulkan for Vulkan Video decoding.

To check which libplacebo and FFmpeg a binary actually uses:

```bash
ldd /path/to/kodi-wayland | grep -E 'libplacebo|libav'
```

### What Kodi sets, and what it leaves to libplacebo

Kodi sets these:

- the upscaler (which also rebuilds the colour detail), with Hermite for downscaling;
- the debanding strength;
- the tone-mapping curve, and Reinhard's contrast;
- whether peak detection runs;
- brightness and contrast.

Everything else stays at libplacebo's defaults for the version you build against: gamut mapping, dithering, anti-ringing and the remaining tone-mapping settings.

**Debanding levels:**

| Level | Iterations | Threshold | Radius | Grain |
|---|---:|---:|---:|---:|
| Low | 1 | 3.0 | 16 | 0 |
| Medium | 2 | 4.0 | 16 | 0 |
| High | 4 | 6.0 | 20 | 0 |

**Tone-mapping curves:**

| Curve | Used for | Parameter |
|---|---|---|
| Reinhard | HDR10 → SDR, when you choose it | Contrast, 0.001–0.99, default 0.5 |
| Hable | HDR10 → SDR, when you choose it | None |
| Spline | HDR10 → SDR; also used automatically when adapting HDR to an HDR display's peak | None |
| BT.2390 | HDR10 → SDR; also used automatically for HLG → SDR | None |

ACES Filmic isn't supported. If it's saved for a file, the menu marks it as unsupported rather than swapping in another curve.

**Peak detection:**

- It only runs for plain HDR10, without Dolby Vision or HDR10+.
- The GPU must support the storage buffers it needs.
- On Vulkan, it's only used for HDR10 → SDR, not when the output is HDR.

### Kodi's own shader steps

Kodi adds a few fixed processing steps of its own. None of them are settings:

- one keeps HDR10 values inside their valid range;
- one places SDR content at the right brightness on an HDR output;
- one draws Kodi's menus into the same pass as the video.

### For developers

| Step | Where it lives |
|---|---|
| Import | `CSoftwareFrameImporter`, `CVaapiDmaBufFrameImporter` (OpenGL: `COpenGLLibplaceboDmaBufImporter`), `CVulkanLibplaceboFrameImporter` |
| Decide | `xbmc/cores/VideoPlayer/VideoColorPolicy.cpp` |
| Describe | `LibplaceboSourceFrameBuilder.cpp`, `LibplaceboTargetFrameBuilder.cpp`, `LibplaceboRenderParamsBuilder.cpp` (settings and Kodi's shader steps) |
| Render | `CLibplaceboRenderCore`, `CLibplaceboRenderExecutor` |
| Output | Vulkan: `VulkanLibplaceboProducerBundle`. OpenGL: `CRendererLibplacebo` |
| GPU setup | `VulkanLibplaceboBackend`, `COpenGLLibplaceboBackend` |
| Capability checks | `LibplaceboFELCapability.h`, `LibplaceboHdr10PlusCapability.h` |

`VulkanLibplaceboBackend` and `VulkanLibplaceboProducerBundle` are in `xbmc/rendering/vulkan/`. The rest are in `xbmc/cores/VideoPlayer/VideoRenderers/LibPlacebo/`, apart from the colour policy.
