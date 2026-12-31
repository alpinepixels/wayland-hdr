# Installing and running

You can install the ready-made Flatpak or build this project from source. The Flatpak is the easiest way to try Wayland HDR.

This chapter covers:

- Linux distribution and HDR requirements;
- installing the Flatpak;
- the quick way to build from source, with one script;
- what to install first;
- building FFmpeg and libplacebo, and which versions;
- building Kodi;
- checking the build used the right libraries;
- starting Kodi, and the command-line options;
- choosing the renderer, decoder and GPU, including NVIDIA PRIME offload;
- Intel-specific setup;
- checking what Kodi actually picked.

## Will it work on my Linux distribution?

You don't need Fedora to try the Flatpak. It is intended for 64-bit x86 Linux systems (Intel or AMD CPUs) with Flatpak installed. Fedora is the development and test distribution; Ubuntu, Debian, Linux Mint, Arch and other distributions have not been individually tested. The important thing for HDR is the version of your desktop and graphics stack, not the name of your distribution.

- **Use a Wayland session.** This build is designed for Wayland, not X11. On KDE Plasma or GNOME, choose a Wayland session at login if your distribution offers a choice.
- **For HDR output:** you need an HDR-capable display, KDE Plasma 6.4 or newer or GNOME 48 or newer, and a compatible graphics driver. On AMD and Intel, the Vulkan HDR path needs Mesa 25.1 or newer. With Flatpak, the graphics driver used inside the sandbox may be different from the Mesa version installed on the host.
- **Older desktops:** for example, Ubuntu 24.04's standard GNOME 46 desktop does not have the final Wayland colour-management protocol that this build needs for HDR output. HDR and Dolby Vision can instead be tone mapped to SDR. This is the expected behaviour; Ubuntu 24.04 has not been tested directly.
- **Graphics hardware:** Vulkan 1.3-capable GPUs are recommended for the Vulkan renderer. AMD and Intel have been tested. NVIDIA has been tested with PRIME offload, but not with a display connected directly to an NVIDIA GPU.
- **Gamescope:** HDR requires Gamescope 3.17.2 or newer and the patched HDR layer, and is experimental and disabled by default in the public Flatpak. See [Gamescope](Kodi-Gamescope.md#experimental-flatpak-support).

See [what's been tested](Kodi-Testing-and-Limits.md) for more detail, including exact hardware and known limitations.

## Installing the Flatpak

This is the simplest way to try the build. FFmpeg, libplacebo and the application dependencies are packaged with the Flatpak, so you don't need to compile or install those libraries yourself.

1. Make sure Flatpak is installed on your distribution and Flathub is configured for the required runtime.
2. Download the `.flatpak` file for x86-64 Linux from the [releases page](https://github.com/alpinepixels/wayland-hdr/releases).
3. Open the downloaded file with a Flatpak-capable software centre, or open a terminal in your download folder and run:

```bash
flatpak install ./Wayland-HDR-eb0d080549-branded-x86_64.flatpak
```

Use the filename of the release you downloaded if it is different. Launch Wayland HDR from your application menu when installation finishes.

The Flatpak includes the application libraries, but it does not upgrade your desktop compositor or host graphics stack. If your system cannot output HDR, installing the Flatpak alone won't add that capability.

The source build instructions below are for developers or anyone who prefers a native installation.

The source build commands below use Fedora, and put everything you build under `~/opt`. Change the paths to suit.

## The quick way

On Fedora, one script does steps 1 to 4 below. Get the source, then run it:

```bash
git clone -b integration/vulkan-qualified-20261106 https://github.com/alpinepixels/wayland-hdr.git ~/kodi-wayland-hdr
```

```bash
~/kodi-wayland-hdr/tools/Linux/build-wayland-hdr.sh --dependencies --install
```

It builds FFmpeg and libplacebo into `~/opt`, checks each one, builds Kodi against them, checks Kodi uses them, and installs Kodi into `~/opt/kodi-wayland-hdr`. Nothing outside your home folder changes, apart from the packages `--dependencies` installs with `dnf`. Running it again reuses anything already built at the right version, so after updating the source it only rebuilds Kodi.

| Option | What it does |
|---|---|
| `--dependencies` | Installs the Fedora packages needed to build. Leave it out once they're installed. |
| `--install` | Installs Kodi after building. Without it, run Kodi from the build folder. |
| `--gamescope` | Also builds the [Gamescope](Kodi-Gamescope.md) HDR layer. |
| `--tests` | Also builds and runs the automated tests. |
| `--jobs N` | Sets how many build jobs run at once. By default it's one per CPU core, but no more than one per 2 GB of free memory. |
| `--prefix PATH` | Installs somewhere other than `~/opt/kodi-wayland-hdr`. |

On other distributions the script runs the same steps, but it can't install packages for you; install the equivalents listed below first. It's only been tested on Fedora.

The rest of this chapter is the same process by hand, for anyone who wants to see or change each step.

## Why FFmpeg and libplacebo are built by hand

Kodi needs newer FFmpeg and libplacebo than most distributions ship:

| Library | Version | Where it comes from |
|---|---|---|
| FFmpeg | 9.1 | The FFmpeg 9.1 release, unchanged. |
| libplacebo | 7.403.0 | libplacebo's development branch, at revision `40a885d63faf387477bddc62f2a147939eea9d3d`. The newest libplacebo release, 7.387.0, is older than Kodi needs. |

Both are used exactly as their projects publish them, with no patches. You build each one into its own folder, and Kodi's build is pointed at those folders. Nothing replaces the versions your system already has.

When libplacebo publishes a release at 7.403.0 or newer, that release can be used instead of the development revision.

## 1. Install the build tools

Kodi's own build dependencies are listed in `docs/README.Fedora.md` in the source tree. Install those first, then the Wayland and Vulkan pieces:

```bash
sudo dnf install mesa-libGLES-devel wayland-devel waylandpp-devel wayland-protocols-devel
```

```bash
sudo dnf install vulkan-loader vulkan-loader-devel vulkan-headers vulkan-tools mesa-vulkan-drivers glslang
```

Then what FFmpeg and libplacebo need to build:

```bash
sudo dnf install nasm libva-devel libdrm-devel libdav1d-devel libass-devel gnutls-devel
```

```bash
sudo dnf install meson ninja-build libshaderc-devel libdovi-devel lcms2-devel python3-jinja2
```

Fedora's own Mesa leaves out some patent-encumbered video codecs. For hardware decoding of those, RPM Fusion's "freeworld" Mesa packages replace the standard ones; follow RPM Fusion's multimedia guide. Rendering works with either.

## 2. Build FFmpeg 9.1

Download and unpack the FFmpeg 9.1 release (`ffmpeg-9.1.tar.xz` from ffmpeg.org). Its SHA-256 is `1a4d394ae63d190a526cd052eb4415c156b5c5e2df37efab41a7de0b8fde2433`. Then, in the unpacked folder:

```bash
./configure --prefix=$HOME/opt/ffmpeg-9.1 --libdir=$HOME/opt/ffmpeg-9.1/lib --shlibdir=$HOME/opt/ffmpeg-9.1/lib --enable-shared --disable-static --enable-pic --enable-gpl --enable-vaapi --enable-libdrm --enable-libdav1d --enable-libass --enable-gnutls --disable-doc
```

```bash
make -j$(nproc) && make install
```

FFmpeg turns on Vulkan Video decoding by itself when it finds the Vulkan headers. Check that it did:

```bash
ls ~/opt/ffmpeg-9.1/include/libavutil/hwcontext_vulkan.h
```

If that file is missing, Vulkan wasn't found; check `vulkan-headers` is installed and run `configure` again.

## 3. Build libplacebo

```bash
git clone https://code.videolan.org/videolan/libplacebo.git ~/src/libplacebo
```

```bash
cd ~/src/libplacebo && git checkout --detach 40a885d63faf387477bddc62f2a147939eea9d3d && git submodule update --init --recursive
```

```bash
meson setup build --prefix=$HOME/opt/libplacebo-7.403.0 --libdir=lib64 --buildtype=release -Dvulkan=enabled -Dopengl=enabled -Dshaderc=enabled -Dglslang=disabled -Ddovi=enabled -Dlibdovi=enabled -Ddemos=false
```

```bash
meson compile -C build && meson install -C build
```

The options that matter:

- `-Ddovi=enabled` turns on Dolby Vision processing. Without it, Kodi can't do any Dolby Vision.
- `-Dvulkan=enabled` and `-Dopengl=enabled` are needed for Kodi's two renderers.
- `-Dshaderc=enabled` is the shader compiler libplacebo uses at runtime.

Setting an option to `enabled` makes the build stop with an error if something it needs is missing, rather than quietly leaving the feature out.

Check the result:

```bash
grep -E 'define PL_API_VER|PL_HAVE_DOVI|PL_HAVE_VULKAN|PL_HAVE_SHADERC' ~/opt/libplacebo-7.403.0/include/libplacebo/config.h
```

You should see `PL_API_VER 403` and the other three set to `1`.

## 4. Build Kodi

Get the source:

```bash
git clone -b integration/vulkan-qualified-20261106 https://github.com/alpinepixels/wayland-hdr.git ~/kodi-wayland-hdr
```

Point the build at your FFmpeg and libplacebo:

```bash
cmake -S ~/kodi-wayland-hdr -B ~/kodi-wayland-hdr-build -DCMAKE_BUILD_TYPE=Release -DCORE_PLATFORM_NAME=wayland -DAPP_RENDER_SYSTEM=gl -DENABLE_INTERNAL_FFMPEG=OFF -DFFMPEG_PATH=$HOME/opt/ffmpeg-9.1 -DENABLE_LIBPLACEBO=ON -DLIBPLACEBO_ROOT=$HOME/opt/libplacebo-7.403.0 -DCMAKE_INSTALL_PREFIX=$HOME/opt/kodi-wayland-hdr
```

```bash
cmake --build ~/kodi-wayland-hdr-build -j$(nproc)
```

- `LIBPLACEBO_ROOT` is strict: Kodi uses the libplacebo in that folder or stops with an error. It never falls back to another copy on the system.
- The build records the FFmpeg and libplacebo folders inside the Kodi binary, so you don't need to set `LD_LIBRARY_PATH`.
- Kodi's built-in FFmpeg option builds FFmpeg without Vulkan, so it can't do Vulkan Video decoding. Use the FFmpeg you built.
- If you change libplacebo or FFmpeg later, delete `CMakeCache.txt` in the build folder first. Otherwise CMake can keep using the old one.
- `cmake --install ~/kodi-wayland-hdr-build` installs Kodi into `~/opt/kodi-wayland-hdr`, along with the `kodi`, `kodi-standalone` and `kodi-gamescope` launchers in its `bin` folder. Add that folder to your `PATH`. Installing is optional: you can also run Kodi from the build folder.

For HDR in Gamescope, you also build this build's Gamescope HDR layer once; see [Gamescope](Kodi-Gamescope.md#building-the-hdr-layer).

## Checking the build

Make sure the binary uses the libraries you built, not the system's:

```bash
ldd ~/kodi-wayland-hdr-build/kodi-wayland | grep -E 'libplacebo|libav'
```

Each line should point into `~/opt`, with `libplacebo.so.403` and FFmpeg's `libavcodec.so.63`.

The binary is called `kodi-wayland` because this build is only for Wayland. If you build for more than one platform, it's called `kodi.bin` instead.

## Starting Kodi

With Kodi installed:

```bash
kodi
```

To start fullscreen:

```bash
kodi -fs
```

To run the binary straight from the build folder:

```bash
~/kodi-wayland-hdr-build/kodi-wayland
```

Kodi picks Vulkan by default and falls back to OpenGL if Vulkan can't start. You can force a choice:

```bash
kodi --windowing=wayland-vulkan --renderer=vulkan --decode=auto
```

For Gamescope, use `kodi-gamescope`; see [Gamescope](Kodi-Gamescope.md).

### Command-line options

| Option | Values | What it does |
|---|---|---|
| `--renderer=` | `auto`, `vulkan`, `gl` (or `opengl`) | Which renderer to use. Auto tries Vulkan, then OpenGL. |
| `--decode=` | `auto`, `vulkan`, `vaapi`, `software` | Which decoder to use. |
| `--gui=` | `sdr`, `hdr` | Draws the menus in SDR or HDR for this run, without changing the saved setting. |
| `--windowing=` | `wayland-vulkan`, `wayland`, and others built in | The window system. Vulkan needs `wayland-vulkan`. |
| `-fs` | | Start fullscreen. |
| `--debug` | | Turn on debug logging. |

Anything that isn't an option is treated as a file to play. For example, `kodi -fs /path/to/movie.mkv` starts playing straight away.

Options given on the command line win over saved settings, for that run only.

## How Kodi picks a decoder

With the decoder on Auto, Kodi tries the fastest route first and falls back if it can't be used:

- **Vulkan renderer:** Vulkan Video, then VAAPI, then software.
- **OpenGL renderer:** VAAPI, then software. Vulkan Video can't feed the OpenGL renderer, so Kodi refuses that pairing instead of copying the frames across.

If you ask for a specific hardware decoder and it can't handle the file, the file doesn't play, rather than Kodi quietly switching to another decoder. Only Auto falls back.

## Choosing the GPU

On a machine with more than one GPU, Kodi picks one using these rules, in this order:

1. **The Rendering GPU setting**, if you've chosen a GPU there. It takes effect the next time Kodi starts.
2. **PRIME offload**, if it's requested in the environment. `DRI_PRIME=1` or `__NV_PRIME_RENDER_OFFLOAD=1` tells Kodi to render on the offload GPU while the screen stays on the other one.
3. **Otherwise**, the GPU the desktop is using.

NVIDIA has been tested this way, with the NVIDIA GPU rendering through PRIME offload:

```bash
__NV_PRIME_RENDER_OFFLOAD=1 kodi
```

The Player Process Information window shows which GPU is rendering. On an offload setup it reads "*render GPU*, shown through *display GPU*".

## Intel notes

- **Vulkan Video on Intel is switched on automatically.** Intel's Vulkan driver hides video decoding unless `ANV_DEBUG=video-decode` is set. Kodi sets it on an Intel GPU unless you've already set `ANV_DEBUG` yourself.
- **HEVC decoding on older Intel GPUs needs the HuC firmware.** On a UHD 630 (Coffee Lake), Vulkan HEVC decoding only appeared after loading HuC with the kernel option `i915.enable_guc=2`. Check this is right for your machine before changing kernel options.
- **Weaker integrated GPUs struggle with the default output.** If playback stutters on an older Intel GPU, try the other output formats in [Settings](Kodi-Settings.md#display-settings).

## Checking what Kodi picked

What you asked for and what Kodi actually used can differ, for example when Auto falls back. Kodi's log records what it actually used:

```bash
grep -E 'RENDERER-SELECTION .*result=ACTIVE|VulkanRuntimeFoundation: render device|VIDEO-DECODE .*formatSelected' ~/.kodi/temp/kodi.log
```

- `RENDERER-SELECTION ... result=ACTIVE` names the renderer that started.
- `render device=` names the GPU that's rendering.
- `VIDEO-DECODE ... formatSelected=` names the decoder for the current video: `VULKAN_VIDEO`, `VAAPI` or `SOFTWARE`.

The Player Process Information window shows the same things during playback.

## Restarting

- Changing the renderer or the Rendering GPU needs Kodi to restart. Kodi offers to do it.
- A change to the decoder applies from the next video.
- The `kodi` launcher restarts Kodi automatically when Kodi asks it to.

## Environment variables you might use

| Variable | What it does |
|---|---|
| `DRI_PRIME=1`, `__NV_PRIME_RENDER_OFFLOAD=1` | Render on the offload GPU. |
| `KODI_MUTTER_NATIVE_ADAPTATION=0` | On GNOME, stop Kodi changing the display's refresh rate and HDR mode. |
| `KODI_GAMESCOPE_WSI=off` | In Gamescope, don't use Kodi's own HDR layer. |
| `ANV_DEBUG` | If you set it yourself, Kodi leaves it alone. |
