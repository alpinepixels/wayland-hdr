# Vulkan/Wayland portability boundaries

Status: current as of C10 (HEAD `ea4228b411`, 2026-12-19).

## Purpose and scope

Kodi's Vulkan renderer depends on Wayland at exactly two points: output colour is described with Wayland image descriptions, and the presentation surface is a raw `wl_display`/`wl_surface` pair. Everything else in `xbmc/rendering/vulkan` is generic Vulkan.

This document records where those two dependencies live after the C10 reorganisation (commits `768befdb04` to `ea4228b411`) and where a second backend would attach. It deliberately adds no abstraction and implements no other backend: the boundaries are described, not wrapped.

The codebase is a self-directed Kodi fork on branch `integration/vulkan-qualified-20261106`; file paths are relative to `xbmc/`.

## Code layout

The Vulkan renderer is split across three directories. Only the middle one, `rendering/vulkan/wayland/`, is Wayland-specific by design.

| Directory | Holds | Wayland dependency |
| --- | --- | --- |
| `rendering/vulkan/` (≈185 files) | Device, foundation, runtime bundle and generation controller, video/GUI/composition graphs, SDR and PQ output pipelines, libplacebo producer, swapchain, frame lifecycle, presentation executors | Generic, except the points listed under Boundary 1, Boundary 2 and the section on generic code reaching into the Wayland folder |
| `rendering/vulkan/wayland/` (9 files) | `VulkanWaylandSurfaceOwner`, `VulkanRuntimeWaylandTarget`, `VulkanWaylandOutputRealization`, `VulkanWaylandPresentationFormat`, `VulkanPqSurfaceActivation`, `VulkanGamescopePqActivation` | By design: native surface, runtime target, output realisation, presentation format, PQ and Gamescope activation |
| `windowing/wayland/` | `CWinSystemWaylandVulkan` and its diagnostics, `ImageDescriptionPreparation*`, colour management, compositor protocols | The window system itself; owns the Wayland connection and image-description protocol |

C10 moved the six component groups above into `rendering/vulkan/wayland/`. `VulkanWaylandSurfaceFacts` stayed in `rendering/vulkan/` because it only classifies Vulkan surface formats, colour spaces and capabilities. Several files with "Wayland" in their name also stayed (swapchain, frame lifecycle, presentation target, the two presentation executors and the SDR coordinator): they use no Wayland symbols beyond what the next sections list.

## Boundary 1: output colour is a Wayland image description

The colour of every presented image is declared to the compositor as a `wp_color_manager_v1` image description, and generic Vulkan code holds that description directly. The renderer computes colour in Vulkan (libplacebo, the SDR and PQ output pipelines); what it hands to the compositor, and waits on, is a Wayland object.

The description is prepared, attached and retired by `windowing/wayland/ImageDescriptionPreparation.h` (`WaylandImageDescriptionPreparationRequest`, `…Snapshot`, `WaylandCandidateImageDescriptionIdentity`, the physical-lifetime and completion records). Seven Vulkan files include that header:

| File | What it does with the description |
| --- | --- |
| `rendering/vulkan/VulkanRuntimeBundle.cpp` | Holds the runtime's candidate description; compares identities; drives retirement (`ImageDescriptionRetirementResult`, `…Terminal`) |
| `rendering/vulkan/VulkanRuntimeGenerationController.cpp` | Gates generation replacement on description retirement (`ImageDescriptionRetirementStatus`) |
| `rendering/vulkan/VulkanRuntimePqPresentationGraph.cpp` | Owns the PQ path's description owner for each presented output |
| `rendering/vulkan/VulkanVideoRenderer.cpp` | Builds the image-description contract and resource for the video output and creates its preparation |
| `rendering/vulkan/VulkanWaylandPresentationExecutor.cpp` | Attaches the description before present and checks its attachment state |
| `rendering/vulkan/VulkanSdrWaylandPresentationCoordinator.h` | Carries the SDR path's description owner, snapshot and identity |
| `rendering/vulkan/wayland/VulkanPqSurfaceActivation.h` | Activates PQ on the surface with a prepared description |

Only the last of these is in the Wayland folder. In the other six the dependency is real but narrow: they treat the description as an owned resource with an identity, a lifecycle (prepared, attached, retired) and a completion they wait on. They do not build protocol messages; `windowing/wayland` does.

The colour values themselves are backend-neutral: `KODI::VIDEO` output policy, output environment and `OutputSurfaceEncoding` decide transfer, primaries and luminance, and `VulkanWaylandPresentationFormat` maps them to a swapchain format and colour space.

## Boundary 2: the presentation surface is a raw wl_display and wl_surface

The native surface reaches generic Vulkan code as two raw pointers, `wl_display*` and `wl_surface*`, forward-declared where they are used. Only one Wayland-specific Vulkan call is made with them in generic code: the device's presentation-support query.

| File | Holds or uses | Purpose |
| --- | --- | --- |
| `rendering/vulkan/VulkanInstance.cpp` | `VK_KHR_wayland_surface` | Enables the Wayland WSI instance extension |
| `rendering/vulkan/VulkanDevice.h` / `.cpp` | `wl_display*`; includes `vulkan_wayland.h`; `VulkanWaylandPresentationSupportFn` (`vkGetPhysicalDeviceWaylandPresentationSupportKHR`) | Picks a queue family that can present to the display |
| `rendering/vulkan/VulkanRuntimeFoundation.h` | `VulkanRuntimeFoundationInput::display` | Passes the display into device creation |
| `rendering/vulkan/VulkanNativeRuntimeBuilder.h` | `wl_surface*` in the runtime recipe and request; `wl_display*` + `wl_surface*` in `VulkanNativeRuntimeSnapshot` | Carries the native surface into each runtime generation and lets the window system compare generations |
| `rendering/vulkan/wayland/VulkanWaylandSurfaceOwner.h` / `.cpp` | Includes `vulkan_wayland.h`; creates the `VkSurfaceKHR` with `vkCreateWaylandSurfaceKHR` | The one place that turns the Wayland surface into a Vulkan surface |
| `rendering/vulkan/wayland/VulkanRuntimeWaylandTarget.h` / `.cpp` | `wl_display*`, `wl_surface*` | Binds the surface owner, swapchain and frame lifecycle into one presentation target |

Every other generic component works on the `VkSurfaceKHR` and swapchain that the surface owner produces. Surface identity is backend-neutral: `KODI::WINDOWING::PresentationSurfaceIdentity` and `PresentationDrawableGeneration` sit beside the raw pointers and are what generation and target authority actually compare.

## Generic code that reaches into the Wayland folder

Eleven generic files include headers from `rendering/vulkan/wayland/`, almost all to hold a Wayland-specific member type. These includes are the coupling a second backend would have to break; none of them calls Wayland itself.

| Generic file | Includes | Why |
| --- | --- | --- |
| `VulkanWaylandSwapchain.h` | `VulkanWaylandSurfaceOwner.h`, `VulkanWaylandPresentationFormat.h` | The swapchain request carries the surface owner and the presentation format contract and representation |
| `VulkanWaylandPresentationTarget.h` | `VulkanWaylandSurfaceOwner.h` | The target is built on the surface owner |
| `VulkanRuntimeBundle.h` | `VulkanRuntimeWaylandTarget.h`, `VulkanGamescopePqActivation.h` | The bundle owns its Wayland target and Gamescope PQ activation state |
| `VulkanRuntimeBundle.cpp` | `VulkanGamescopePqActivation.h` | Gamescope PQ handoff on presentation |
| `VulkanNativeRuntimeBuilder.h` | `VulkanRuntimeWaylandTarget.h` | The builder creates the Wayland target for each generation |
| `VulkanRuntimePresentationGraph.h` | `VulkanRuntimeWaylandTarget.h` | SDR presentation graph presents through the target |
| `VulkanRuntimePqPresentationGraph.h` | `VulkanRuntimeWaylandTarget.h` | PQ presentation graph presents through the target |
| `VulkanRuntimeSdrOutputGraph.h` | `VulkanWaylandOutputRealization.h` | SDR output graph is realised for the current output |
| `VulkanSdrWaylandPresentationCoordinator.h` | `VulkanWaylandOutputRealization.h` | SDR coordinator follows the output realisation |
| `VulkanPqWaylandPresentationExecutor.h` | `VulkanWaylandOutputRealization.h` | PQ executor follows the output realisation |
| `VulkanVideoRenderer.cpp` | `VulkanGamescopePqActivation.h` | Video output capability under Gamescope PQ |

The window system side (`windowing/wayland/WinSystemWaylandVulkan*`, `GamescopeHdrPolicyBridge.h`) also includes the Wayland folder; that direction is expected.

The heaviest coupling is the runtime target: the bundle, the builder and both presentation graphs name `VulkanRuntimeWaylandTarget` directly. The output realisation is the second: three SDR/PQ components follow it.

## What a second backend would supply

This section records where a non-Wayland presentation backend (X11/XCB, DRM/KMS direct display, Windows or Android) would attach. It is a map, not a plan: nothing here should be built until such a backend is actually wanted, and its needs should then shape any shared interface.

| Wayland component today | What the other backend supplies | Attachment point |
| --- | --- | --- |
| `VK_KHR_wayland_surface` in `VulkanInstance.cpp` | Its own surface instance extension | Instance extension list |
| `wl_display*` + `vkGetPhysicalDeviceWaylandPresentationSupportKHR` in `VulkanDevice` and `VulkanRuntimeFoundationInput` | Its own native display handle and presentation-support query (or `vkGetPhysicalDeviceSurfaceSupportKHR` once a surface exists) | Device creation and queue-family selection |
| `VulkanWaylandSurfaceOwner` | A surface owner that creates and retires the `VkSurfaceKHR` from its native window | Swapchain request and presentation target |
| `VulkanRuntimeWaylandTarget` | A runtime target binding that surface owner, swapchain and frame lifecycle | Runtime bundle, native runtime builder, both presentation graphs |
| `wl_surface*` in `VulkanNativeRuntimeBuilder` recipes and snapshot | The native window handle; identity continues to come from `PresentationSurfaceIdentity` and `PresentationDrawableGeneration` | Runtime generation inputs |
| Image descriptions from `windowing/wayland/ImageDescriptionPreparation` | Its way of declaring output colour: HDR metadata through `VK_EXT_hdr_metadata`, a KMS connector property, or a DXGI colour space; possibly nothing beyond the swapchain colour space | Runtime bundle and generation controller (retirement), video renderer (contract), presentation executors (attach before present), SDR coordinator and PQ graph (ownership) |
| `VulkanWaylandOutputRealization` | Its own output realisation for SDR and PQ | SDR output graph, SDR coordinator, PQ executor |
| `VulkanWaylandPresentationFormat` | Its own mapping from output encoding to swapchain format and colour space, which may largely reuse the Wayland one | Swapchain |
| `VulkanPqSurfaceActivation`, `VulkanGamescopePqActivation` | Nothing, or its own PQ activation | Window system and runtime bundle |

The image-description boundary is the harder of the two. Surface creation is a small, well-defined Vulkan operation; output colour today is an owned compositor resource with its own lifecycle that generation replacement waits on. A backend whose colour declaration is synchronous (swapchain colour space plus `vkSetHdrMetadataEXT`) would need that lifecycle to complete immediately rather than removed, so the generation and retirement logic stays as it is.

The backend-neutral parts that would be reused unchanged: device and command execution, the libplacebo producer, video, GUI and composition graphs, SDR and PQ output pipelines, swapchain and frame lifecycle, output policy and output environment, and the scheduler and present-owner model.

## Rules for keeping the boundary clean

1. New code that names a Wayland protocol object, `wl_*` type or `vulkan_wayland.h` goes in `rendering/vulkan/wayland/` or `windowing/wayland/`, never in `rendering/vulkan/`.
2. Generic code may hold an image description only as an owned resource with an identity, lifecycle and completion; building or sending protocol requests stays in `windowing/wayland/`.
3. Generic code compares surfaces by `PresentationSurfaceIdentity` and `PresentationDrawableGeneration`, never by raw pointer.
4. A new include of a `rendering/vulkan/wayland/` header from generic code is added to the table above in the same commit.
5. No abstraction is introduced until a second backend exists to define it; the two boundaries are documented, not wrapped.

A quick check for rule 1:

```bash
grep -rlE '\bwl_(display|surface)\b|vulkan_wayland\.h|VK_KHR_wayland_surface' xbmc/rendering/vulkan --include='*.h' --include='*.cpp' | grep -v -e '/wayland/' -e '/test/'
```

It should print only `VulkanDevice.h`, `VulkanDevice.cpp`, `VulkanInstance.cpp`, `VulkanRuntimeFoundation.h`, `VulkanNativeRuntimeBuilder.h` and `VulkanPqWaylandPresentationExecutor.cpp` (the last for a comment only).
