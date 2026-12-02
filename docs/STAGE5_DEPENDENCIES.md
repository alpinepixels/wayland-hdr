# Stage 5 external dependency contract

This document captures the dependency versions and ABI assumptions used by the Stage 5 working implementation. The custom libraries are not vendored; each build must record its actual include and runtime library paths.

## FFmpeg 9.1 layered recovery

Baseline: FFmpeg release 9.1 source archive, `ffmpeg-9.1.tar.xz`, SHA-256 `1a4d394ae63d190a526cd052eb4415c156b5c5e2df37efab41a7de0b8fde2433`. The repository patch is `tools/depends/target/ffmpeg/009-ffmpeg-all-layered-video-recovery.patch`, SHA-256 `13ffd644cde237ad2a120e93a2116e0565e75e8d19aef44ed8e2c72055974a76`.

Apply the patch to a clean 9.1 source tree. It adds `AV_PKT_DATA_LAYERED_VIDEO_RECOVERY`, its payload and availability marker, and the `dovi_split` enhancement-layer recovery classification. Do not apply it to a different FFmpeg release without reviewing/rebasing the patch.

```bash
set -euo pipefail
FFMPEG_SRC=/path/to/ffmpeg-9.1
FFMPEG_PREFIX=/path/to/ffmpeg-9.1-layered-recovery
KODI_SRC=/path/to/kodi-wayland-hdr

cd "$FFMPEG_SRC"
patch --dry-run -p1 < "$KODI_SRC/tools/depends/target/ffmpeg/009-ffmpeg-all-layered-video-recovery.patch"
patch -p1 < "$KODI_SRC/tools/depends/target/ffmpeg/009-ffmpeg-all-layered-video-recovery.patch"

./configure \
  --prefix="$FFMPEG_PREFIX" \
  --libdir="$FFMPEG_PREFIX/lib" \
  --shlibdir="$FFMPEG_PREFIX/lib" \
  --enable-shared --disable-static --enable-pic --enable-gpl \
  --enable-vaapi --enable-libdrm --enable-libdav1d --enable-libass \
  --enable-gnutls --disable-doc
make -j4
make install
```

The private recovery side-data enum follows all standard FFmpeg 9.1 entries, immediately before `AV_PKT_DATA_NB`. This preserves upstream packet side-data values. The patched release uses recovery type 44 and a 16-byte payload. Consumers of the private recovery API must use matching patched headers and libraries; rebuild dependent objects when upgrading from the older downstream enum layout. The qualified library versions are libavcodec 63.24.100, libavformat 63.16.100, libavutil 61.19.100, libavfilter 12.8.100, libswscale 10.5.100 and libswresample 7.6.100.

The native Linux Vulkan Video build uses the external FFmpeg prefix above. Verify Vulkan Video, VAAPI, HTTPS and `dovi_split` availability. The generic bundled dependency retains its existing platform-specific configuration policy; patch application does not establish platform build or hardware decoding qualification.

## libplacebo 7.403.0

Minimum required version: 7.403.0. The qualified upstream development
revision is `40a885d63faf387477bddc62f2a147939eea9d3d`
from `https://code.videolan.org/videolan/libplacebo.git`.
This is a development revision, not a release tag.

The qualified build uses API 403 and `libplacebo.so.403`,
with Vulkan, OpenGL, shaderc, DOVI, libdovi and LCMS enabled.
No downstream libplacebo patches are required.

Reproduce the qualified source and build:

    git clone https://code.videolan.org/videolan/libplacebo.git
    cd libplacebo
    git checkout --detach 40a885d63faf387477bddc62f2a147939eea9d3d
    git submodule update --init --recursive
    meson setup build --prefix=/path/to/libplacebo-7.403.0 --libdir=lib64 --buildtype=release --default-library=shared -Dvulkan=enabled -Dopengl=enabled -Dshaderc=enabled -Dglslang=disabled -Ddovi=enabled -Dlibdovi=enabled -Dlcms=auto -Dxxhash=auto -Dtests=true -Ddemos=false -Dbench=false -Dfuzz=false
    meson compile -C build
    meson test -C build --print-errorlogs
    meson install -C build

The qualified Vulkan-Headers submodule is
`74d8a6cb930c68ef617b202c3ff3c59d919e086b` (v1.4.345).
Keep all submodules at the revisions recorded by the pinned source.
Verify resolved features and external dependencies on each host.

Qualification: 18 native libplacebo tests and 3,768 Kodi regression
passes, zero failures, nine unchanged skips, and operator-reported
physical playback acceptance. No renderer adaptations were required.

Rebuild dependent objects when changing libplacebo ABI versions
and verify the intended runtime library is selected.

The relevant NLQ contract in 7.387 is code-unit based: `nlq.offset` is the raw EL offset; `deadzone_slope`, `deadzone_threshold`, and `hdr_in_max` are scaled by `2^-coefficientLog2Denominator`. The pre-387 normalized-offset and EL-range-folded slope mapping is not equivalent. For the 7.387 pivot representation, Kodi's parsed pivot values are converted from division by `(2^BL_bit_depth - 1)` to the API's `pivot_code / 2^BL_bit_depth` representation. The integration gates these conversions with `PL_API_VER` so older API builds use their corresponding mapping. Do not change these numeric mappings without checking the exact libplacebo API/shader contract and regression tests.

## Kodi build selection and verification

For an out-of-tree Release build, make pkg-config and CMake resolve the same custom prefixes:

```bash
set -euo pipefail
KODI_SRC=/path/to/kodi-wayland-hdr
KODI_BUILD=/path/to/kodi-release-build
FFMPEG_PREFIX=/path/to/ffmpeg-9.1-layered-recovery
LIBPLACEBO_PREFIX=/path/to/libplacebo-7.403.0

export PKG_CONFIG_PATH="$FFMPEG_PREFIX/lib/pkgconfig:$LIBPLACEBO_PREFIX/lib64/pkgconfig:$LIBPLACEBO_PREFIX/lib/pkgconfig${PKG_CONFIG_PATH:+:$PKG_CONFIG_PATH}"
test "$(pkg-config --modversion libplacebo)" = 7.403.0
cmake -S "$KODI_SRC" -B "$KODI_BUILD" \
  -DCMAKE_BUILD_TYPE=Release \
  -DENABLE_INTERNAL_FFMPEG=OFF \
  -DFFMPEG_PATH="$FFMPEG_PREFIX" \
  -DFFMPEG_INCLUDE_DIRS="$FFMPEG_PREFIX/include" \
  -DENABLE_LIBPLACEBO=ON
cmake --build "$KODI_BUILD" --target kodi kodi-test -j4
```

Before using a binary, verify its compile dependency files use the intended include roots, inspect its dynamic dependencies (`ldd`/`readelf -d`), and record SHA-256 and ELF Build ID. `PKG_CONFIG_PATH` must point to the intended `.pc` files at configure time; an existing CMake cache can retain an older discovery result and should be checked rather than assumed correct. Confirm `PL_API_VER 403` for the pinned build, `PL_HAVE_DOVI`, `PL_HAVE_LIBDOVI`, `PL_HAVE_SHADERC`, and `PL_HAVE_VULKAN` in the selected installed `libplacebo/config.h` for the Vulkan/DV build.
