# Beyond Wayland

Everything in these pages runs on Linux with a Wayland desktop today. But most of what makes it work isn't tied to Linux or Wayland at all. This closing chapter looks at where else the same design could go. These are possibilities for this build, not plans, and they say nothing about the Kodi project's own direction.

This chapter covers:

- which parts are portable and which are Linux-specific;
- macOS, iPhone, iPad and Apple TV through MoltenVK;
- other platforms with Vulkan;
- RetroPlayer, Kodi's games player;
- about this build, and thanks.

## What travels and what doesn't

Although the current version targets Linux and Wayland, many of its building blocks don't depend on the operating system:

- **Frame identities and ownership.** Epochs, generations, slots and the release rules are plain program logic.
- **Scheduling and bounded work.** Deciding which frame is due, and keeping each stage to a fixed amount of work.
- **The colour decisions.** Working out what each video needs on each kind of output.
- **libplacebo.** It already runs on Vulkan, OpenGL and Direct3D 11.
- **Most of the Vulkan renderer.** The menus, the routes to the screen, and the GPU synchronisation use standard Vulkan.

These parts are tied to Linux and Wayland today, and each platform would need its own version:

- creating the window surface Vulkan draws into;
- presentation feedback, which on Wayland comes from the compositor;
- identifying GPUs, which currently uses Linux's DRM device numbers;
- sharing decoded frames between decoder and renderer, which uses Linux DMA-BUFs for VAAPI;
- display control: refresh rate and HDR mode through KDE, GNOME or Gamescope.

The structure already keeps these apart. The Vulkan device, queues and completion tracking are shared code, and the Wayland surface, swapchain target and compositor feedback sit in their own layer.

### What Gamescope showed

This build already sends HDR two different ways, and they differ in where the HDR description goes:

- **On KDE and GNOME,** it's attached to the Wayland surface, through Wayland's colour-management protocol. Only Wayland has this.
- **In Gamescope,** it's set on the Vulkan swapchain itself, as the swapchain's colour space plus `VK_EXT_hdr_metadata`. See [Gamescope](Kodi-Gamescope.md#how-hdr-works-in-gamescope).

The second way is the standard Vulkan one. Windows, Android and MoltenVK on Apple platforms all describe HDR like that. So supporting Gamescope made the renderer produce HDR the way it would have to on those platforms, with the same video processing, menus and ownership rules. Only the final handover changed.

```mermaid
%% Title: Two ways to describe HDR, and where the second leads
flowchart TB
  A[Shared Vulkan renderer: decoding, libplacebo, menus, ownership] --> B[Wayland output]
  B --> C[HDR description on the Wayland surface: KDE, GNOME]
  B --> D[HDR description on the Vulkan swapchain: Gamescope]
  D -. same method, not built .-> E[Windows, Android, MoltenVK]
```

Solid lines exist today; the dashed line is a possibility. Today the choice between the two ways lives inside the Wayland part of the renderer. Each new platform would still need its own surface, decoder integration, presentation feedback, display control and testing.

## macOS, iPhone, iPad and Apple TV

Apple's devices use Metal, not Vulkan. **MoltenVK** is a library that runs Vulkan programs on top of Metal, on macOS, iOS and tvOS.

Through MoltenVK, much of Kodi's rendering design could be reused on Apple hardware: the renderer, libplacebo processing, the menus and the ownership model. What each Apple platform would need of its own:

- **Decoding.** Apple's hardware decoder is VideoToolbox, not Vulkan Video. Its frames would need an adapter that hands them to the Vulkan renderer, with the same explicit ownership and synchronisation as the Linux importers.
- **The window and swapchain.** A Metal-backed Vulkan surface for each platform's windows.
- **HDR.** Apple's own way of signalling HDR and extended brightness to the display.
- **Timing and feedback.** Finding out when each frame was actually shown, so the timing and release rules have something exact to work from.
- **Vulkan features.** Checking that MoltenVK provides what Kodi requires, such as dynamic rendering and timeline semaphores, on each device.

Apple TV is the most interesting case. It's built to sit under a TV and drive an HDR display. A Vulkan route there would bring the same processing, picture options and frame tracking described in these pages.

## Other platforms with Vulkan

The same applies anywhere Vulkan is available, for example Android, or Linux running without a desktop (where Kodi drives the display directly). Each would need its own surface, decoding adapters, display control and qualification. The ownership and processing model wouldn't need to be redesigned. It was built to be explicit about every handover, which is exactly what makes it portable.

## RetroPlayer

RetroPlayer is Kodi's player for games, running emulator cores. Its renderers currently use OpenGL and OpenGL ES. Two Vulkan routes would fit the existing design:

- **Software-rendered games.** Many cores draw each frame on the CPU. Those frames could be uploaded into a Vulkan image, much as software-decoded video is, then combined with the menus and presented.
- **Vulkan-rendered games.** Some cores render with Vulkan themselves. They could share their images with Kodi directly. That needs exactly what the ownership model already provides: an agreed owner for each image, explicit handover, and synchronisation signals instead of guesses.

Games have their own timing (rewind, pause, fast-forward), so game frames would keep their own scheduling rather than going through the video player's. But they'd share the renderer, the menus, the presentation path and the release rules.

## The current target, not the limit

Wayland is where this has been built and tested. The design underneath it, exact identities, explicit ownership and bounded work, is a foundation that could carry it a lot further.

## About this build

I'm not a member of the official Kodi development team. This is an independent personal project, and it's neither supported nor endorsed by the Kodi project or the XBMC Foundation. Please don't report problems with this build through Kodi's official forums, support channels or bug tracker.

In these pages, "this build" means this fork. Where a page says "Kodi" while explaining how something works, it means this build. Official Kodi releases may work differently, and features described here may not exist in them.

This build was written with heavy use of AI coding assistants, under close supervision. I set the design and the rules it had to follow, reviewed the changes, and tested the build extensively on real hardware, alongside the automated tests, with flight recordings to back up what I saw. Nothing was accepted because an assistant said it worked.

Kodi is a registered trademark of the XBMC Foundation. This build is released under the same licence as Kodi, the GNU General Public License version 2 or later.

**Thank you** to the Kodi team and everyone who has contributed to Kodi over more than twenty years. None of this would exist without the player, the skins, the add-on system and the community they built. Thanks also to the projects this build leans on: libplacebo, FFmpeg, Mesa, libdovi, Vulkan and its tooling, KDE, GNOME, Gamescope and the Wayland colour-management work.
