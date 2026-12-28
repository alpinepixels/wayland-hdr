# Keeping frames in order

A video player juggles hundreds of frames and images a second, shared between the CPU, the GPU and the desktop. Many playback bugs, such as freezes, flashes of the wrong frame, or crashes on seek, come from two parts of the program disagreeing about who is using something. Kodi follows a few simple rules to prevent that.

This chapter covers:

- the idea, with an analogy;
- the rules;
- the numbers that identify every frame, and how they compare with Android's BufferQueue;
- how each stage is kept to a fixed amount of work;
- how they handle seeking, display changes and shutdown;
- what you see as a result.

## The idea

Think of an airport. Every plane has its own transponder code, so controllers always know exactly which plane they're talking about. A plane is handed from one controller to the next explicitly: one says "handing over", the other says "got it". A runway is only cleared for the next plane once the last one has actually left it, not when it probably has.

Kodi treats frames, GPU images and screen outputs the same way.

## The rules

**1. Everything has one owner.** At any moment, exactly one part of Kodi is responsible for each frame or image: the decoder, the renderer, the GPU, or the desktop. Only the owner may change it or give it away.

**2. Handovers are explicit.** A frame passes from one owner to the next in a recorded step. Nothing is shared informally.

**3. Nothing is reused until its own users say they're finished.** Three different signals come back after a frame is drawn, and they're tracked separately, because they don't arrive in a fixed order:

- **The GPU finished.** The work that read the decoded frame and the menus, and wrote the screen image, is complete.
- **The desktop reported.** The compositor says the image was shown, and when, or that it was skipped.
- **The driver returned the image.** The swapchain image is free to draw into again.

Each resource waits only for the signals that concern it. The decoded frame and the menu image can go back as soon as the GPU has finished reading them. The screen image waits for the driver to hand it back. The desktop's report is used for timing and for counting frames shown; it doesn't, by itself, free anything. Each signal refers to that exact frame or image, never "the latest one".

```mermaid
%% Title: Three independent signals after a frame is drawn
flowchart LR
  A[Frame drawn and handed to the desktop] --> B[GPU finished]
  A --> C[Desktop reports shown or skipped]
  A --> D[Driver returns the screen image]
  B --> E[Decoded frame and menu image released]
  D --> F[Screen image reused]
  C --> G[Timing and Video FPS]
```

**4. Everything carries an identity and a generation.** Each output, window, swapchain and decoder session gets a number when it's created. Every frame and request carries the numbers it was made for. If something turns up carrying an old number, for example a frame decoded before a seek, or an image made for a swapchain that's since been replaced, it's refused, not used.

**5. Reserve first, then do the work.** Before work is sent to the GPU, the image it will draw into is reserved. Work is never sent hoping an image will be free by the time it's needed.

**6. Wait for the real event, never a timer.** In the video path, Kodi doesn't sleep "long enough", retry after a delay, or give up after a timeout to paper over an ordering problem. It waits for the specific signal from the specific owner: this image finished on the GPU, this frame was shown. A wait that never ends points to a real bug, and the log shows which owner it's waiting on. Where a wait depends on hardware or another program that may never answer, such as a device that has disappeared, it has a limit. Reaching that limit is reported as an error, not treated as normal.

**7. The GPU orders GPU work.** When one GPU step depends on another, the GPU is told directly. The CPU only waits on the GPU when it needs to reuse or release something.

**8. Each thing retires on its own terms.** When something is replaced, the old one is retired once *its own* work is done. It doesn't depend on unrelated parts going idle.

## Slots, epochs and generations

Rule 4 is what makes the rest work, so here's what the numbers actually are.

**Every decoded picture carries three numbers:**

- **Epoch.** Which decoder session made it. A seek, a flush or a decoder restart starts a new epoch.
- **Sequence.** Its place within that session: first, second, third picture, and so on.
- **Timeline generation.** Which stretch of playback it belongs to. A new file or a seek starts a new one.

Together they name one decoded picture exactly. "Picture 1,204 of epoch 7 on timeline 3" can't be confused with anything else, even if two pictures have the same timestamp. That's how a picture from before a seek is recognised and refused.

**The compressed packet has its own identity.** Each packet read from the file carries its own number and timeline generation. A packet, the picture decoded from it, and the frame eventually presented are different things with different lifetimes, so each is named separately. Dolby Vision FEL pairing uses the packet identity: each base-layer picture records exactly which packet it came from, and that is what its enhancement layer is matched against.

### Timestamps for timing, identities for everything else

Media players usually rely on each picture's presentation timestamp (PTS), the time it should appear, to decide when to show it. Many also use it to work out which things belong together.

Kodi still uses the PTS for timing: deciding when each picture is due. But it doesn't use it as a name. Timestamps can be duplicated, missing, or jump around at a seek or a join between parts of a file. Matching things by timestamp means guessing whenever that happens.

So for everything else, which picture belongs with which, who owns it, and when it can be released, Kodi uses the exact identities above. Nothing has to be inferred from a timestamp.

This matters most for Dolby Vision FEL. The base layer and the enhancement layer are decoded separately, can finish in a different order from each other, and must each be matched with the right RPU instructions. Matching by identity makes that pairing exact every time, whatever order the pieces arrive in.

Subtitles work the same way. Their timestamps decide when each line appears, but every rendered subtitle image is stamped with the content it shows, and that stamp is checked before it's combined with the video. A subtitle image that's still correct can be reused frame after frame instead of being drawn again, and one that's out of date, after a seek, a change of subtitle track, or a display change, is never shown.

Audio follows the same idea. Every audio packet carries its own number and timeline generation, so audio decoded before a seek is refused rather than played. As audio is resampled, mixed and handed to the sound device, Kodi keeps track of which source samples each piece came from, and each opening of the audio device gets its own number. That's how Kodi knows exactly which part of the soundtrack the device has played, and what format it was actually opened with. [Audio, network and the main loop](Kodi-Audio-Network-and-Add-ons.md#following-audio-through-the-pipeline) has more.

**The renderer holds frames in a fixed set of slots.** A slot usually moves through these steps:

```mermaid
%% Title: A renderer slot's life
flowchart LR
  A[Free] --> B[Being filled]
  B --> C[Queued]
  C --> D[Current presentation]
  D --> E[Previous presentation]
  E --> F[Retiring]
  F --> A
  B -. cancelled .-> A
  C -. dropped or replaced .-> F
```

That's the usual path, not the only one. Filling can be cancelled, and a queued frame can be retired without ever being presented, for example after a seek or when a later frame is due first. "Current presentation" means it's the frame Kodi has chosen to present now; whether it actually reached the screen is a separate signal from the desktop.

A slot is referred to by its **number and a generation**. The generation goes up every time the slot is reused. So if part of Kodi still holds a reference to "slot 3, generation 41" after slot 3 has moved on to generation 42, that reference no longer matches. It's refused instead of touching the new frame.

The same idea applies further out. Windows, outputs and swapchains each get a generation, so an image prepared for an output that has since been replaced is recognised as stale.

### Compared with Android's BufferQueue

Android moves every app's frames to the screen through a system called BufferQueue. A producer takes a free buffer from a fixed set, fills it, and queues it. The consumer takes it, shows it, and hands it back. Fences say when the GPU has finished with each buffer.

Kodi's ownership model draws on BufferQueue's design: a fixed set of slots, explicit handovers, and completion signals instead of guesses. BufferQueue also uses generation numbers to reject incompatible buffers, numbers its frames, and tracks GPU synchronisation separately for each buffer. If you know BufferQueue, you already know the shape of Kodi's model.

The difference is scope. BufferQueue manages the exchange of graphics buffers between one producer and one consumer. Kodi applies similar ownership principles across its entire playback pipeline, extending them to media-specific lifetimes and the coordination of multiple independently managed resources:

- **Media identities.** Packets, decoded pictures and presented frames each carry their own numbers, so decoder sessions, seeks and Dolby Vision layer pairing are tracked exactly.
- **Several resources per frame.** A frame's decoded picture, menu image and screen image each have their own lifetime and their own release signal, as in rule 3.
- **Whole-output replacement.** When the display changes, a new output with a new generation is built while the old one finishes, and the same ownership rules cover the handover.

### Keeping work bounded

The rules above make sure work is matched up and released correctly. They don't, on their own, stop one stage producing more than the next can handle. If the decoder ran ahead of the screen, frames would pile up: more memory, more work done on frames that may never be shown, and a growing delay between pressing a button and seeing the result.

So every stage holds a fixed, small amount of work. When the stage after it is full, the stage before it waits until a place frees up. That wait is on the specific signal that frees the place, like everything else.

| Stage | How much it holds |
|---|---|
| Reading the file | Up to 4 seconds or 256 MiB of packets per stream, by default. Reading pauses when it's full. |
| Dolby Vision FEL pairing | Up to 16 base-layer pictures waiting for their enhancement layer. |
| Renderer slots | A few decoded frames, three on the Vulkan renderer. The decoder waits for a free slot. |
| Processing on the GPU | Two frames in flight, plus one being prepared. Kodi doesn't start a third until one finishes. |
| Screen images | The swapchain's small set of images. The next frame waits for one to come back from the driver. |
| Menu images | Three. |
| Audio sent to the device | Two short periods, 25 ms each by default. |

Because each stage is small and fixed, the amount of work in flight, and so the delay through the whole pipeline, stays roughly constant however long you watch. A late frame is skipped at the renderer rather than processed and then thrown away.

### Beyond playback

These principles extend beyond media processing. GUI images, artwork, network requests, file and directory caches, display configuration and background application tasks all use identities or generations to tell current work from superseded work. That lets resources be reused safely, lets background operations finish in their own time, and lets out-of-date results be rejected without getting in the way of newer activity. For example:

- **Menus.** A menu image is reused only while the content it was drawn from is still current.
- **Network reads.** A read or seek that finishes after you've moved on carries an old operation number, and is discarded.
- **Folder listings.** A listing that finishes after you've left the folder, or after the folder was refreshed, isn't shown or cached.
- **Display changes.** Each refresh-rate or HDR change is tied to the display and the playback it was made for, so a late answer from the desktop can't be applied to the wrong one.
- **The main loop.** Waiting for work uses generation numbers, so a notification that arrives just before Kodi starts waiting isn't missed.
- **Python add-ons.** An interpreter's lifetime is tracked separately from each run of an add-on inside it. See [Python add-ons](Kodi-Python-Add-ons.md).

It isn't a video optimisation. It's one approach to correctness, concurrency and resource management, used throughout Kodi.

## How the rules play out

**Seeking.** The seek starts a new generation for the video. Frames already decoded for the old position carry the old generation, so if any arrive late they're dropped instead of flashing up after the jump.

**Changing the display.** A new refresh rate or HDR mode means a new output with a new generation. Kodi prepares it, moves playback across, and the old output stays alive until its GPU work has finished and the driver has returned its images. Because it's retired on its own terms, a slow desktop can't leave Kodi drawing into something that's already been destroyed.

**Dolby Vision FEL.** Each base-layer frame is paired with its own enhancement-layer frame by identity, never by "whatever arrived next". A frame that's ready early waits its turn in display order.

**Shutdown.** Each owner releases what it holds once its users have finished. Nothing is torn down while the GPU, the driver or the desktop might still be using it, which is what lets Kodi close cleanly in the middle of playback or a display change.

## What you see

- Live switching between SDR and HDR, refresh rates, and windowed and fullscreen, without restarting playback.
- Seeking without stale frames or crashes.
- **Video FPS** in the Player Process Information window that counts frames the desktop actually showed.
- Information rows that only appear once Kodi knows the value is true.

## For developers

- Frame queue, slot states, scheduling and release: `xbmc/cores/VideoPlayer/VideoRenderers/RenderManager.cpp`, `RenderManager.h`.
- Picture identity (epoch, sequence, timeline generation): `xbmc/cores/VideoPlayer/DVDCodecs/Video/VideoFrameIdentity.h`.
- Packet identity, used for FEL pairing: `xbmc/cores/VideoPlayer/DVDCodecs/Video/SourceContributorIdentity.h`.
- Audio identities: `xbmc/cores/VideoPlayer/DVDCodecs/Audio/AudioPacketIdentity.h`, `AudioFrameAdmission.h`, `xbmc/cores/AudioEngine/Engines/ActiveAE/PhysicalOutputRealization.h`.
- Subtitle content stamps: `xbmc/cores/VideoPlayer/VideoRenderers/OverlayContentState.h`, `xbmc/rendering/vulkan/VulkanGuiTargetPool.h`.
- Slot handles (number and generation): `xbmc/cores/VideoPlayer/VideoRenderers/LibPlacebo/RendererSlotHandle.h`.
- Output ownership: `xbmc/cores/VideoPlayer/VideoOutputCoordinator.h`.
- GPU completion: `xbmc/rendering/vulkan/VulkanCompletionAuthority.cpp`, `VulkanDeferredRetirement.cpp`.
- Output targets and swapchain images: `xbmc/rendering/vulkan/VulkanOutputTargetPool.cpp`, `VulkanWaylandSwapchain.cpp`.
- Replacing the output at runtime: `xbmc/rendering/vulkan/VulkanRuntimeBundle.cpp`, `xbmc/windowing/wayland/WinSystemWaylandVulkan.cpp`.
