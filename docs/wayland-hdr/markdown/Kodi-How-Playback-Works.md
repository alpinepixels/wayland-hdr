# How playback works

A video file is a long list of compressed pictures and sounds. Playing it means unpacking each picture, getting it ready for your screen, and showing it at exactly the right moment. This chapter follows one picture through that process.

This chapter covers:

- the stages a frame goes through, and which part of Kodi does each one;
- how Dolby Vision profile 7's two layers are decoded and put back together;
- how Kodi decides when to show a frame, and how it knows it was shown;
- what happens when you pause, seek or stop.

## The stages

```mermaid
%% Title: The stages of playback
flowchart LR
  A[Read and split] --> B[Decode]
  B --> C[Decide]
  C --> D[Process]
  D --> E[Add menus]
  E --> F[Desktop shows it]
  F -. reports back .-> G[Release, each on its own signal]
```

**1. Read and split.** Kodi reads the file from disk or the network. The demuxer splits it into separate streams for video, audio and subtitles, each made of packets.

**2. Decode.** The video decoder turns each compressed packet back into a picture. The decoder can be:

- **Vulkan Video**, on the GPU. The picture stays in GPU memory.
- **VAAPI**, also on the GPU, through a different driver interface. The picture is shared with the renderer without passing through the CPU.
- **Software**, on the CPU. The picture is then uploaded to the GPU once.

Video files store pictures out of order, so that later pictures can borrow from earlier ones. The decoder puts them back into display order.

**3. Hand over.** Each decoded frame goes into a queue for the renderer, along with its timestamp and colour information.

**4. Decide.** Before drawing, Kodi works out what this frame needs on this screen. Is the video SDR, HDR10 or Dolby Vision? Is the screen output SDR or HDR? Does it need tone mapping? Kodi makes this decision once per video and screen, and every renderer follows it. If Kodi can't do something correctly, it refuses rather than doing something else quietly. [HDR, Dolby Vision and colour](Kodi-HDR-and-Dolby-Vision.md) covers the choices.

**5. Process.** libplacebo converts the colour, scales the picture, applies Dolby Vision and tone mapping, and debands if asked. See [libplacebo](Kodi-Libplacebo.md).

**6. Draw the menus.** The on-screen menus and subtitles are drawn on top. On Vulkan this usually happens in the same pass, straight into the image that goes to the screen, so the picture isn't copied in between.

**7. Present.** The finished image is handed to the desktop compositor, along with a description of its colour (SDR or HDR, and the HDR brightness information). The compositor puts it on the screen.

**8. Confirm and release.** Three separate things have to happen before anything is reused, and they can happen in any order:

- the GPU finishes the work that reads the decoded frame and writes the screen image;
- the desktop reports whether the image was shown, and when, or that it was skipped;
- the graphics driver hands the swapchain image back, so it can be drawn into again.

Each resource is released when the signals it depends on have arrived. A decoded frame can be released as soon as the GPU has finished reading it, without waiting for the desktop. A screen image goes back into use only when the driver returns it. [Keeping frames in order](Kodi-Keeping-Frames-in-Order.md#the-rules) explains why.

## Dolby Vision profile 7: putting two layers back together

```mermaid
%% Title: Rebuilding a Dolby Vision FEL frame
flowchart LR
  A[FEL stream] --> B[Split]
  B --> C[Base-layer decoder]
  B --> D[Enhancement-layer decoder]
  B --> E[RPU instructions]
  C --> F[Pair by exact packet identity, in display order]
  D --> F
  E --> F
  F --> G[libplacebo applies RPU and combines layers]
  G --> H[Add menus and present]
```

A Dolby Vision profile 7 FEL video is stored as two video streams and a stream of instructions:

- the **base layer**, an ordinary HDR10 picture;
- the **enhancement layer**, a smaller picture holding the extra detail;
- the **RPU**, the per-frame instructions for combining them.

### A second decoder for the enhancement layer

Most profile 7 files keep both layers in one video stream, interleaved frame by frame. Kodi splits that stream as it arrives: the base layer and the RPU go to the main decoder, and the enhancement layer goes to a second decoder of its own.

- **It uses the same hardware.** With Vulkan Video decoding, the second decoder shares the main decoder's Vulkan device, so both layers decode on the GPU with no second device. With VAAPI, it opens its own decoder on the same GPU.
- **It falls back on its own.** If the hardware can't open the second decoder, it decodes the enhancement layer in software, and the base layer stays on the GPU.
- **It runs for MEL as well as FEL.** The two look the same until each frame's RPU says whether the enhancement layer carries real detail. When it doesn't, which is what makes a file MEL, Kodi applies the RPU to the base layer and leaves the enhancement layer out. When it does, the layers are combined.
- **Files with the layers in separate tracks** play the base layer and RPU only. The container doesn't say which enhancement-layer picture belongs to which base-layer picture, and Kodi won't guess.

### Pairing the layers

The hard part is pairing them: each base-layer frame must be combined with *its own* enhancement-layer frame and RPU, never a neighbour's. Kodi pairs them by the exact identity of the compressed packet each picture came from, not by timestamps, which can be ambiguous. Frames are kept in display order, so a frame that's ready early waits its turn instead of jumping the queue.

libplacebo then combines each pair into the full picture. The Player Process Information window can capture one frame and confirm each step happened; see [Player Process Information](Kodi-Player-Process-Information.md#fel-frame-capture).

## When a frame is shown

Every frame has a timestamp saying when it should appear. Kodi's clock follows the audio, because people notice audio glitches more than an occasional repeated frame.

For each screen refresh, Kodi picks the frame whose time has come. It only presents a new image when the picture has actually changed. If the screen runs at 60 Hz and the film at 24 fps, Kodi presents 24 new frames a second, not 60, and the desktop keeps showing each one until the next arrives. That keeps the GPU from redrawing the same picture over and over.

When the desktop confirms a frame was shown, it also says when. Kodi uses that to keep its timing honest, and to count the **Video FPS** in the Player Process Information window, which counts frames actually shown, not frames Kodi meant to show.

## Pausing, seeking and stopping

- **Pause:** the last frame stays on screen. If you change a picture option, or open the OSD or another menu while paused, Kodi redraws that frame with the change, once per change. With nothing changing, it does no drawing at all until you resume.
- **Seek:** queued frames and packets from the old position are thrown away. Anything still in flight from before the seek is refused if it turns up late, so a stale frame can't appear after the jump.
- **Stop:** each stage finishes or cancels its work, and every frame and GPU image is released only once whatever was using it has finished. Kodi doesn't use fixed waits to guess when something is done.

## When the screen changes

Changing the refresh rate, switching between SDR and HDR, resizing the window, or going between windowed and fullscreen all change the image Kodi presents into. Kodi prepares the new output, moves playback across to it, and retires the old one only once its GPU work has finished and the driver has returned its images. Playback is designed to carry on through the change; a brief pause while the display itself switches mode is normal.

## For developers

The main pieces, in order along the path:

| Stage | Where it lives |
|---|---|
| Player and demuxing | `xbmc/cores/VideoPlayer/VideoPlayer.cpp`, `DVDDemuxers/` |
| Decoding | `xbmc/cores/VideoPlayer/DVDCodecs/Video/DVDVideoCodecFFmpeg.cpp`, `xbmc/rendering/vulkan/decode/` |
| FEL pairing | `DVDVideoCodecFFmpeg.cpp`, `xbmc/cores/VideoPlayer/SecondaryVideoContributor.cpp`, `PendingPrimaryContributorQueue.cpp` |
| Frame queue and timing | `xbmc/cores/VideoPlayer/VideoRenderers/RenderManager.cpp` |
| Colour decision | `xbmc/cores/VideoPlayer/VideoColorPolicy.cpp` |
| Processing | `xbmc/cores/VideoPlayer/VideoRenderers/LibPlacebo/` |
| Vulkan output | `xbmc/rendering/vulkan/`, `xbmc/windowing/wayland/WinSystemWaylandVulkan.cpp` |
| Desktop colour and feedback | `xbmc/windowing/wayland/` |
