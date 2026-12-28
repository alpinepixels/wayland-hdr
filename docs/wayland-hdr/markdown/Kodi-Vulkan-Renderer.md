# The Vulkan renderer

A renderer is the part of Kodi that draws everything you see: the video and the menus. This build's main renderer is built on Vulkan, a modern graphics interface where the program, not the driver, says exactly what happens and in what order.

This chapter covers:

- why Vulkan;
- how the menus are drawn;
- the three ways a video frame reaches the screen, including drawing straight into the screen image;
- high-precision output;
- how the image gets from Kodi to the display, and what the desktop does with it;
- what the renderer needs from your GPU and driver;
- how it compares with the OpenGL renderer.

## Why Vulkan

With OpenGL, the driver decides a lot behind the program's back: when work actually runs, when memory is reused, how images are shared. That makes it hard to know for certain what state a frame is in.

Vulkan makes all of that explicit. Kodi says which work depends on which, when memory may be reused, and when each image is handed to the desktop. For video that's exactly what's needed:

- **One device, end to end.** Decoding (Vulkan Video), processing (libplacebo), the menus and presentation all run on the same Vulkan device, so a frame never has to be translated between graphics systems.
- **Known order.** The GPU is told directly that step B waits for step A, instead of the CPU waiting for A to finish before starting B.
- **Known completion.** Kodi knows exactly when the GPU has finished with an image, so it's reused at the right moment.

## How the menus are drawn

Kodi's menus, fonts and artwork are drawn with Vulkan too, not handed off to another graphics system.

- **High precision.** The menus are drawn into a 16-bit floating-point image in linear light. That's what lets them be placed correctly on top of HDR video, and converted to HDR when the output is HDR. See [HDR, Dolby Vision and colour](Kodi-HDR-and-Dolby-Vision.md#the-menus).
- **Kept, not redrawn.** Kodi keeps three menu images. One can be on screen or being combined with the video while the next is drawn into another. If nothing in the menus has changed, the last image is reused as it is.
- **Quiet during video.** While a video plays fullscreen with an unchanged on-screen display, the menus aren't redrawn at all. Only the video changes.
- **Uploaded once.** Artwork and font glyphs are uploaded to the GPU once and reused until they change.

The menus are then combined with the video in the same pass that produces the screen image, as the next section describes.

## How a video frame reaches the screen

The **swapchain** is a small set of images shared with the desktop. Kodi draws into one while the desktop shows another. There are three ways Kodi can produce each swapchain image during video. Kodi uses the most direct one your system allows, and falls back to the next if it can't use it.

```mermaid
%% Title: Three ways to the screen
flowchart LR
  A[Decoded frame] --> B{Route}
  B -->|Direct, preferred| C[libplacebo draws video and menus into the screen image]
  B -->|One pass, then copy| D[libplacebo draws video and menus into Kodi's own image]
  B -->|Two passes, then copy| E[libplacebo draws video; a second pass adds menus]
  D --> F[Copy into the screen image]
  E --> F
  C --> G[Hand to the desktop]
  F --> G
```

**1. Direct.** Kodi takes a free swapchain image first, then libplacebo draws the video and the menus straight into it, in one pass. Nothing is copied. Kodi prefers this route when the system allows it.

**2. One pass, then copy.** libplacebo draws the video and menus together into an image Kodi owns, which is then copied into the swapchain image. Used when drawing straight into the swapchain image isn't possible, for example when the driver doesn't support `VK_KHR_swapchain_maintenance1`, or the swapchain format can't be drawn into directly.

**3. Two passes, then copy.** libplacebo draws the video, then a second pass adds the menus, then the result is copied. This is the most widely supported, and the most work.

The two copy routes aren't just emergency fallbacks: they're the normal routes on drivers or swapchain formats that can't be drawn into directly. All three are designed to produce the same picture; they differ in how much work and memory they use. When there's no video, the menus are drawn into their own image and copied to the screen.

**Direct-to-swapchain isn't direct scanout.** Drawing straight into the swapchain image saves Kodi a copy. Whether the desktop then composites that image or puts it straight on the display is a separate decision, made by the desktop; see [From Kodi to the display](#from-kodi-to-the-display).

## High-precision output

The swapchain image can be stored three ways:

| Format | Used for | What it means |
|---|---|---|
| Linear FP16 (`R16G16B16A16_SFLOAT`) | SDR and HDR | 16 bits per colour, in linear light. Kodi hands the desktop the light values, and the desktop converts them to the display's signal. |
| 8-bit (`B8G8R8A8_UNORM`, `R8G8B8A8_UNORM`) | SDR | The conventional SDR format, already in the display's signal. |
| Packed 10-bit PQ (`A2B10G10R10_UNORM_PACK32`) | HDR | The conventional HDR format, already in the display's PQ signal. |

**Why FP16 is the default.** Kodi's processing and menus already work in linear FP16 internally. With a linear FP16 swapchain, Kodi can write that straight out, with no final conversion step, and the desktop does the conversion as part of compositing. That makes it the most accurate choice, and it can be the cheaper one too. But each FP16 image is twice the size of an 8-bit or packed 10-bit one, so on a GPU with little memory bandwidth the conventional formats can be faster. If playback struggles, try them.

**What FP16 needs.** The desktop has to accept FP16 linear images through Wayland's colour-management protocol. If it doesn't, or the driver can't create that swapchain, Kodi falls back to 8-bit or packed 10-bit. The video is processed the same way either way.

You can choose per SDR and HDR in [Settings](Kodi-Settings.md#display-settings).

## From Kodi to the display

Kodi doesn't drive the display itself. It uses **Vulkan WSI** (window-system integration), Vulkan's standard way of presenting to a window, to hand each swapchain image to the Wayland compositor: KWin on KDE, Mutter on GNOME, or Gamescope. The colour description of the image goes with it.

What the compositor does next depends on the situation:

- **Compositing.** Usually, the compositor draws Kodi's image into its own image of the whole screen, alongside any other windows, converting colour as needed, then shows that. This is where an FP16 image is converted to the display's signal, and where SDR and HDR windows are combined on an HDR desktop.
- **Direct scanout.** When Kodi is fullscreen and its image is in a format the display hardware can show directly, the compositor can skip compositing and put Kodi's image straight on the display. That saves a full-screen copy. Whether it happens is up to the compositor, and Kodi doesn't depend on it: drawing straight into the swapchain image saves Kodi's copy either way.
- **Gamescope.** Gamescope is built for one fullscreen application, and receives HDR through its own Vulkan layer. See [Gamescope](Kodi-Gamescope.md).

Either way, the compositor tells Kodi when each image was actually shown, or that it was skipped. Kodi uses that to keep its timing honest and to count **Video FPS** in the Player Process Information window. Freeing images is separate: the swapchain image comes back when the driver returns it, and the decoded frame and menu image once the GPU has finished with them. See [Keeping frames in order](Kodi-Keeping-Frames-in-Order.md#the-rules).

Kodi presents in the normal, tear-free way: at most one image per screen refresh, and nothing at all when the picture hasn't changed.

When the window size, refresh rate or SDR/HDR mode changes, Kodi builds a new swapchain and moves across to it. The old one is retired only once its GPU work has finished and the driver has returned its images.

## How decoded frames arrive

| Decoder | How the frame reaches the renderer |
|---|---|
| Vulkan Video | Already a Vulkan image on the same device. libplacebo reads it in place. |
| VAAPI | Shared as a DMA-BUF, a handle to the frame in GPU memory. No CPU copy. |
| Software | Uploaded from system memory to the GPU once. |

If a frame arrives in a layout Kodi doesn't recognise, it's refused rather than guessed at.

## What it needs

**Required:**

- Vulkan **1.3** on the GPU and driver.
- Dynamic rendering and timeline semaphores, both part of Vulkan 1.3.
- Swapchain support (`VK_KHR_swapchain`), for presenting to a Wayland window.

**Used when available:**

| Feature | What it adds |
|---|---|
| Vulkan Video decode (`VK_KHR_video_decode_queue` and the codec extensions for H.264, H.265, VP9, AV1) | Hardware decoding straight into Vulkan images. Each codec is checked separately. |
| DMA-BUF import (`VK_KHR_external_memory_fd`, `VK_EXT_external_memory_dma_buf`, `VK_EXT_image_drm_format_modifier`) | Sharing VAAPI-decoded frames without a copy. All three are needed together. |
| `VK_KHR_swapchain_maintenance1` | Drawing straight into the screen image, and handing back images that weren't used. |
| `VK_EXT_swapchain_colorspace` | HDR colour spaces on the swapchain. |
| `VK_EXT_hdr_metadata` | Passing HDR brightness information in Gamescope. |
| `VK_EXT_physical_device_drm` | Identifying each GPU exactly, for choosing the rendering GPU. |

To see what your GPU supports:

```bash
vulkaninfo --summary
```

```bash
vulkaninfo | grep -E 'VK_KHR_video_decode|VK_EXT_image_drm_format_modifier|VK_KHR_swapchain_maintenance1'
```

## Vulkan and OpenGL compared

| | Vulkan | OpenGL |
|---|---|---|
| Video processing | libplacebo | libplacebo |
| Decoders | Vulkan Video, VAAPI, software | VAAPI, software |
| Video and menus in one pass, straight into the screen image | Yes | No |
| Output format choice | Linear FP16, 8-bit, packed 10-bit | Fixed |
| Video FPS from the desktop's confirmations | Yes | Yes |

Both make the same processing decisions and use libplacebo. Vulkan is the default, and the one most of the testing has been done on. OpenGL is there for systems where Vulkan can't start.

## Switches for testing

These environment variables turn off the more direct routes, to compare them or rule them out when tracking down a problem. They're read once at start-up.

| Variable | Effect |
|---|---|
| `KODI_VULKAN_F15_DIRECT=0` | Don't draw straight into the screen image. |
| `KODI_VULKAN_G3=0` | Don't combine video and menus in one pass (SDR). |
| `KODI_VULKAN_G3_PQ=0` | The same, for HDR. |
| `KODI_VULKAN_F15_DIRECT_GUI=1` | When there's no video, draw the menus straight into the screen image as well. Off by default. |

## For developers

- Device, queues and features: `xbmc/rendering/vulkan/VulkanDevice.cpp`, `VulkanInstance.cpp`.
- GPU selection: `xbmc/rendering/vulkan/VulkanDeviceSelection.cpp`.
- Menus: `CRenderSystemVulkan.cpp`, `VulkanGuiConsumer.cpp`, `VulkanGuiFrameExecutor.cpp`, `VulkanGuiTargetPool.cpp`, all in `xbmc/rendering/vulkan/`.
- The three routes: `VulkanRuntimeFrameCoordinator.cpp`, `VulkanLibplaceboProducerBundle.cpp`, `VulkanFusedOutputExecutor.cpp`, `VulkanProductionRoutePolicy.h`.
- Presenting: `VulkanWaylandSwapchain.cpp`, `VulkanWaylandPresentationExecutor.cpp`.
- Output format and colour on Wayland: `xbmc/rendering/vulkan/wayland/`.
- Vulkan Video: `xbmc/rendering/vulkan/decode/`.
- Window system: `xbmc/windowing/wayland/WinSystemWaylandVulkan.cpp`.
- Shaders: `system/shaders/Vulkan/`.
- Tests: `xbmc/rendering/vulkan/test/`.
