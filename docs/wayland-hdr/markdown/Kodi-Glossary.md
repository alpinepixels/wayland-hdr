# Glossary

These are the terms that come up in these pages, explained plainly. They're grouped by topic.

## Video and colour

**SDR (standard dynamic range).** Ordinary video, made for a screen of about 100 nits.

**HDR (high dynamic range).** Video with brighter highlights and a wider range of colours than SDR.

**Nit.** A unit of brightness. A typical SDR screen is a few hundred nits; HDR content can be mastered for 1,000 nits or more.

**PQ.** The brightness scale used by HDR10 and Dolby Vision. It describes brightness in absolute terms, up to 10,000 nits.

**HDR10.** HDR using PQ, with one set of brightness information for the whole video (static metadata).

**HDR10+.** HDR10 with brightness information for each scene (dynamic metadata).

**HLG.** A broadcast HDR format designed to look acceptable on SDR screens too.

**Dolby Vision.** An HDR format with per-frame instructions for shaping the picture. See [HDR, Dolby Vision and colour](Kodi-HDR-and-Dolby-Vision.md#the-formats).

**RPU.** The per-frame instructions in a Dolby Vision video.

**Base layer, enhancement layer.** In Dolby Vision profile 7, the base layer is an ordinary HDR picture and the enhancement layer carries extra detail to combine with it.

**FEL, MEL.** Full and minimal enhancement layer. FEL carries real picture detail and needs both layers combined to look right; MEL carries little or none.

**BT.709, BT.2020.** The colour ranges (colour spaces) of SDR and HDR video. BT.2020 covers more colours.

**Tone mapping.** Fitting HDR's brightness range into a screen that can't show all of it, such as an SDR screen.

**Peak detection.** Measuring how bright each scene actually is, so tone mapping can use the screen's full range.

**Chroma.** The colour part of a picture. Video usually stores it at a lower resolution than brightness, and the renderer rebuilds it.

**Debanding.** Smoothing visible steps in gradients, such as skies.

**Deinterlacing.** Turning interlaced video, made of alternating half-pictures, into whole frames.

## Kodi's video path

**Demuxer.** Splits a file into separate video, audio and subtitle streams.

**Decoder.** Turns compressed video back into pictures.

**Renderer.** The part of Kodi that draws the video and the menus.

**libplacebo.** The library that processes video frames on the GPU. See [libplacebo](Kodi-Libplacebo.md).

**FFmpeg.** The library Kodi uses to read files and decode audio and video.

**Owner.** The one part of Kodi responsible for a frame or image at a given moment. See [Keeping frames in order](Kodi-Keeping-Frames-in-Order.md).

**Generation.** A number given to each output, window or decoder session when it's created. Anything carrying an old number is refused.

**Epoch.** A number for each decoder session. A seek, flush or decoder restart starts a new one.

**Slot.** One of the fixed set of places the renderer keeps frames in. Each slot has a generation that goes up every time it's reused.

**BufferQueue.** Android's system for moving frames from apps to the screen. Kodi's ownership model has the same basic shape. See [Keeping frames in order](Kodi-Keeping-Frames-in-Order.md#compared-with-androids-bufferqueue).

## Graphics

**GPU.** The graphics processor. It does the decoding (with hardware decoding), processing and drawing.

**Vulkan.** A modern graphics interface where the program states exactly what happens and in what order.

**OpenGL.** An older graphics interface, where the driver manages more behind the scenes.

**Vulkan Video.** Hardware video decoding through Vulkan.

**VAAPI.** Hardware video decoding through Linux's video acceleration interface.

**Software decoding.** Decoding on the CPU.

**DMA-BUF.** A way of sharing an image in GPU memory between different parts of the system without copying it.

**Swapchain.** A small set of images shared between Kodi and the desktop: Kodi draws into one while another is on screen.

**Linear FP16.** Storing each colour as a 16-bit floating-point number in linear light. High precision, and the desktop does the final conversion to the display signal.

**Packed 10-bit PQ.** Storing each colour in 10 bits, already in HDR's PQ signal format.

**PRIME offload.** Rendering on one GPU, usually the more powerful one, while the screen is connected to another.

**Mesa.** The open-source graphics drivers for AMD and Intel on Linux. RADV is its AMD Vulkan driver, ANV its Intel one.

## Desktop

**Wayland.** The modern way Linux applications talk to the desktop.

**Compositor.** The part of the desktop that puts every application's images on screen. KWin (KDE), Mutter (GNOME) and Gamescope are compositors.

**Colour management (Wayland).** The protocol Kodi uses to tell the compositor whether an image is SDR or HDR, and how bright.

**Refresh rate.** How many times a second the screen updates, in Hz.

**3:2 pulldown.** Showing 24 fps film on a 60 Hz screen by holding frames for alternately three and two refreshes.

**Gamescope.** A compositor that runs one application fullscreen, with HDR support. See [Gamescope](Kodi-Gamescope.md).

## Diagnostics

**Flight recorder.** Detailed playback telemetry: a timestamped record of what Kodi did during playback. It's saved on your computer and never sent anywhere. See [Logs and the flight recorder](Kodi-Diagnostics.md).

**Presentation feedback.** The compositor telling Kodi that an image was shown, and when, or that it was skipped.
