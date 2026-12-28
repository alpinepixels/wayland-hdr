#!/usr/bin/env bash
# Build Wayland HDR (this Kodi fork) with the exact FFmpeg and libplacebo it needs.
#
# Follows the steps in docs/wayland-hdr/markdown/Kodi-Installing-and-Running.md.
# Everything goes under your home folder; nothing replaces system libraries.
# Tested on Fedora. Run with --help for the options.

set -euo pipefail

FFMPEG_VERSION=9.1
FFMPEG_SHA256=1a4d394ae63d190a526cd052eb4415c156b5c5e2df37efab41a7de0b8fde2433
FFMPEG_URL="https://ffmpeg.org/releases/ffmpeg-${FFMPEG_VERSION}.tar.xz"
LIBPLACEBO_VERSION=7.403.0
LIBPLACEBO_API=403
LIBPLACEBO_REVISION=40a885d63faf387477bddc62f2a147939eea9d3d
LIBPLACEBO_URL=https://code.videolan.org/videolan/libplacebo.git
GAMESCOPE_REVISION=e6674a98118ca7b098b98a3874b8f195ae1bf750
GAMESCOPE_URL=https://github.com/ValveSoftware/gamescope.git

SCRIPT_DIR="$(cd -- "$(dirname -- "$0")" && pwd -P)"
KODI_SOURCE="$(cd -- "$SCRIPT_DIR/../.." && pwd -P)"

OPT_DIR="$HOME/opt"
SRC_DIR="$HOME/src"
BUILD_DIR="$HOME/kodi-wayland-hdr-build"
PREFIX="$HOME/opt/kodi-wayland-hdr"
JOBS=""
WANT_DEPS=0
WANT_GAMESCOPE=0
WANT_TESTS=0
WANT_INSTALL=0

usage() {
  cat <<EOF
Usage: $(basename "$0") [options]

Builds FFmpeg ${FFMPEG_VERSION} and libplacebo ${LIBPLACEBO_VERSION} into ~/opt, then builds
Kodi against them. Running it again reuses anything already built at the right version.

Options:
  --dependencies    Install the Fedora packages needed to build (uses sudo dnf).
  --gamescope       Also build the Gamescope HDR layer.
  --tests           Also build and run Kodi's automated tests.
  --install         Install Kodi into the prefix after building.
  --jobs N          Parallel build jobs (default: CPU cores, limited by memory).
  --prefix PATH     Where --install puts Kodi (default: ~/opt/kodi-wayland-hdr).
  --build-dir PATH  Kodi build folder (default: ~/kodi-wayland-hdr-build).
  --opt-dir PATH    Where FFmpeg and libplacebo go (default: ~/opt).
  --src-dir PATH    Where downloaded sources go (default: ~/src).
  -h, --help        Show this help.
EOF
}

step() { printf '\n==> %s\n' "$*"; }
note() { printf '    %s\n' "$*"; }
fail() { printf '\nERROR: %s\n' "$*" >&2; exit 1; }

while [[ $# -gt 0 ]]; do
  case "$1" in
    --dependencies) WANT_DEPS=1 ;;
    --gamescope) WANT_GAMESCOPE=1 ;;
    --tests) WANT_TESTS=1 ;;
    --install) WANT_INSTALL=1 ;;
    --jobs) JOBS="${2:?--jobs needs a number}"; shift ;;
    --prefix) PREFIX="${2:?--prefix needs a path}"; shift ;;
    --build-dir) BUILD_DIR="${2:?--build-dir needs a path}"; shift ;;
    --opt-dir) OPT_DIR="${2:?--opt-dir needs a path}"; shift ;;
    --src-dir) SRC_DIR="${2:?--src-dir needs a path}"; shift ;;
    -h|--help) usage; exit 0 ;;
    *) usage >&2; fail "unknown option: $1" ;;
  esac
  shift
done

[[ $EUID -ne 0 ]] || fail "run this as your normal user, not root. --dependencies uses sudo itself."
[[ -z "$JOBS" || "$JOBS" =~ ^[1-9][0-9]*$ ]] || fail "--jobs must be a positive number"

FFMPEG_DIR="$OPT_DIR/ffmpeg-${FFMPEG_VERSION}"
LIBPLACEBO_DIR="$OPT_DIR/libplacebo-${LIBPLACEBO_VERSION}"

# Distribution check -------------------------------------------------------------------------

IS_FEDORA=0
if [[ -r /etc/os-release ]]; then
  # shellcheck disable=SC1091
  . /etc/os-release
  [[ "${ID:-}" == fedora || " ${ID_LIKE:-} " == *" fedora "* ]] && IS_FEDORA=1
fi
if [[ $IS_FEDORA -eq 0 ]]; then
  note "This isn't Fedora. The build steps are the same elsewhere, but package names differ"
  note "and only Fedora has been tested. Install the equivalents of the packages in"
  note "docs/README.Fedora.md and the install chapter yourself."
  [[ $WANT_DEPS -eq 0 ]] || fail "--dependencies only knows Fedora's package names."
fi

# Dependencies ---------------------------------------------------------------------------------

if [[ $WANT_DEPS -eq 1 ]]; then
  step "Installing build packages with dnf"
  # Kodi's own list, from docs/README.Fedora.md.
  KODI_PACKAGES=(git alsa-lib-devel autoconf automake avahi-compat-libdns_sd-devel avahi-devel
    bluez-libs-devel bzip2-devel cmake crossguid2-devel curl dbus-devel exiv2-devel flatbuffers
    flatbuffers-devel fmt-devel fontconfig-devel freetype-devel fribidi-devel fstrcmp-devel gawk gcc
    gcc-c++ gettext gettext-devel giflib-devel gperf gtest-devel java-11-openjdk-headless jre
    json-devel lcms2-devel libao-devel libass-devel libbluray-devel libcap-devel libcdio-devel
    libcec-devel libcurl-devel libidn2-devel libjpeg-turbo-devel libmicrohttpd-devel libmpc-devel
    libnfs-devel libplist-devel libpng12-devel libsmbclient-devel libtool libtool-ltdl-devel
    libudev-devel libunistring libunistring-devel libusb1-devel libuuid-devel libva-devel
    libvdpau-devel libxkbcommon-devel libxml2-devel libXmu-devel libXrandr-devel libxslt-devel
    libXt-devel lirc-devel lzo-devel make mariadb-devel mesa-libEGL-devel mesa-libGL-devel
    mesa-libGLU-devel mesa-libGLw-devel mesa-libOSMesa-devel nasm openssl-devel openssl-libs patch
    pcre2-devel pulseaudio-libs-devel python3-devel python3-pillow shairplay-devel spdlog-devel
    sqlite-devel swig taglib-devel tinyxml-devel tinyxml2-devel trousers-devel uuid-devel
    zlib-devel)
  # Wayland, Vulkan, FFmpeg and libplacebo, from the install chapter.
  EXTRA_PACKAGES=(mesa-libGLES-devel wayland-devel waylandpp-devel wayland-protocols-devel
    vulkan-loader vulkan-loader-devel vulkan-headers vulkan-tools mesa-vulkan-drivers glslang
    libdrm-devel libdav1d-devel gnutls-devel meson ninja-build libshaderc-devel libdovi-devel
    python3-jinja2 pkgconf-pkg-config tar xz)
  sudo dnf install "${KODI_PACKAGES[@]}" "${EXTRA_PACKAGES[@]}"
fi

for tool in git curl sha256sum tar make gcc g++ cmake meson ninja nasm pkg-config; do
  command -v "$tool" >/dev/null 2>&1 ||
    fail "'$tool' isn't installed. Run again with --dependencies, or install it yourself."
done

# Parallel jobs: one per core, but no more than one per 2 GiB of available memory, because a
# Kodi build can run out of memory before it runs out of cores.
if [[ -z "$JOBS" ]]; then
  cores=$(nproc)
  mem_gib=$(awk '/^MemAvailable:/ { print int($2 / 1048576) }' /proc/meminfo)
  by_mem=$(( mem_gib / 2 ))
  (( by_mem >= 1 )) || by_mem=1
  JOBS=$(( cores < by_mem ? cores : by_mem ))
fi
note "Using $JOBS parallel jobs."

mkdir -p "$SRC_DIR" "$OPT_DIR"

# FFmpeg -----------------------------------------------------------------------------------------

FFMPEG_CONFIGURE=(--prefix="$FFMPEG_DIR" --libdir="$FFMPEG_DIR/lib" --shlibdir="$FFMPEG_DIR/lib"
  --enable-shared --disable-static --enable-pic --enable-gpl --enable-vaapi --enable-libdrm
  --enable-libdav1d --enable-libass --enable-gnutls --disable-doc)
FFMPEG_STAMP="$FFMPEG_DIR/.wayland-hdr-build"
FFMPEG_STAMP_WANT="$FFMPEG_SHA256 ${FFMPEG_CONFIGURE[*]}"

if [[ -f "$FFMPEG_STAMP" && "$(cat "$FFMPEG_STAMP")" == "$FFMPEG_STAMP_WANT" &&
      -f "$FFMPEG_DIR/include/libavutil/hwcontext_vulkan.h" ]]; then
  step "FFmpeg ${FFMPEG_VERSION}: already built in $FFMPEG_DIR"
elif [[ ! -f "$FFMPEG_STAMP" && -f "$FFMPEG_DIR/include/libavutil/hwcontext_vulkan.h" &&
        -n "$(ls "$FFMPEG_DIR"/lib/libavcodec.so.* 2>/dev/null)" ]]; then
  step "FFmpeg ${FFMPEG_VERSION}: using your existing build in $FFMPEG_DIR"
else
  [[ ! -e "$FFMPEG_DIR" || -f "$FFMPEG_STAMP" ]] ||
    fail "$FFMPEG_DIR exists but isn't a complete FFmpeg build with Vulkan. Move it aside, or use --opt-dir."
  step "FFmpeg ${FFMPEG_VERSION}: downloading and checking"
  tarball="$SRC_DIR/ffmpeg-${FFMPEG_VERSION}.tar.xz"
  [[ -f "$tarball" ]] || curl -fL --proto '=https' -o "$tarball.part" "$FFMPEG_URL"
  [[ -f "$tarball" ]] || mv "$tarball.part" "$tarball"
  echo "$FFMPEG_SHA256  $tarball" | sha256sum -c --quiet - ||
    fail "the FFmpeg download doesn't match the expected checksum: $tarball"
  ffmpeg_src="$SRC_DIR/ffmpeg-${FFMPEG_VERSION}"
  [[ -d "$ffmpeg_src" ]] || tar -xJf "$tarball" -C "$SRC_DIR"
  step "FFmpeg ${FFMPEG_VERSION}: building"
  ( cd "$ffmpeg_src" && ./configure "${FFMPEG_CONFIGURE[@]}" && make -j"$JOBS" && make install )
  [[ -f "$FFMPEG_DIR/include/libavutil/hwcontext_vulkan.h" ]] ||
    fail "FFmpeg was built without Vulkan. Check vulkan-headers is installed, then run again."
  echo "$FFMPEG_STAMP_WANT" > "$FFMPEG_STAMP"
fi

# libplacebo -------------------------------------------------------------------------------------

LIBPLACEBO_OPTIONS=(--prefix="$LIBPLACEBO_DIR" --libdir=lib64 --buildtype=release -Dvulkan=enabled
  -Dopengl=enabled -Dshaderc=enabled -Dglslang=disabled -Ddovi=enabled -Dlibdovi=enabled
  -Ddemos=false)
LIBPLACEBO_STAMP="$LIBPLACEBO_DIR/.wayland-hdr-build"
LIBPLACEBO_STAMP_WANT="$LIBPLACEBO_REVISION ${LIBPLACEBO_OPTIONS[*]}"
LIBPLACEBO_CONFIG="$LIBPLACEBO_DIR/include/libplacebo/config.h"

LIBPLACEBO_PROBLEM=""
libplacebo_ok() {
  LIBPLACEBO_PROBLEM=""
  if [[ ! -f "$LIBPLACEBO_CONFIG" ]]; then
    LIBPLACEBO_PROBLEM="$LIBPLACEBO_CONFIG is missing"
    return 1
  fi
  if ! grep -Eq "^#define PL_API_VER ${LIBPLACEBO_API}\$" "$LIBPLACEBO_CONFIG"; then
    LIBPLACEBO_PROBLEM="PL_API_VER isn't ${LIBPLACEBO_API}"
    return 1
  fi
  local feature
  for feature in PL_HAVE_DOVI PL_HAVE_VULKAN PL_HAVE_SHADERC; do
    if ! grep -Eq "^#define $feature 1\$" "$LIBPLACEBO_CONFIG"; then
      LIBPLACEBO_PROBLEM="$feature isn't set to 1"
      return 1
    fi
  done
}

if [[ -f "$LIBPLACEBO_STAMP" && "$(cat "$LIBPLACEBO_STAMP")" == "$LIBPLACEBO_STAMP_WANT" ]] &&
   libplacebo_ok; then
  step "libplacebo ${LIBPLACEBO_VERSION}: already built in $LIBPLACEBO_DIR"
elif [[ ! -f "$LIBPLACEBO_STAMP" ]] && libplacebo_ok; then
  step "libplacebo ${LIBPLACEBO_VERSION}: using your existing build in $LIBPLACEBO_DIR"
else
  [[ ! -e "$LIBPLACEBO_DIR" || -f "$LIBPLACEBO_STAMP" ]] ||
    fail "$LIBPLACEBO_DIR exists but isn't a complete libplacebo build with Dolby Vision. Move it aside, or use --opt-dir."
  step "libplacebo ${LIBPLACEBO_VERSION}: getting revision ${LIBPLACEBO_REVISION:0:12}"
  placebo_src="$SRC_DIR/libplacebo"
  [[ -d "$placebo_src/.git" ]] || git clone "$LIBPLACEBO_URL" "$placebo_src"
  [[ -z "$(git -C "$placebo_src" status --porcelain --untracked-files=no)" ]] ||
    fail "$placebo_src has local changes. Commit or stash them, or use --src-dir."
  git -C "$placebo_src" cat-file -e "${LIBPLACEBO_REVISION}^{commit}" 2>/dev/null ||
    git -C "$placebo_src" fetch origin
  git -C "$placebo_src" checkout --detach "$LIBPLACEBO_REVISION"
  git -C "$placebo_src" submodule update --init --recursive
  step "libplacebo ${LIBPLACEBO_VERSION}: building"
  if [[ -d "$placebo_src/build" ]]; then
    meson setup --wipe "$placebo_src/build" "$placebo_src" "${LIBPLACEBO_OPTIONS[@]}"
  else
    meson setup "$placebo_src/build" "$placebo_src" "${LIBPLACEBO_OPTIONS[@]}"
  fi
  meson compile -C "$placebo_src/build" -j "$JOBS"
  meson install -C "$placebo_src/build"
  libplacebo_ok ||
    fail "libplacebo didn't build as needed: $LIBPLACEBO_PROBLEM. Check $LIBPLACEBO_CONFIG."
  echo "$LIBPLACEBO_STAMP_WANT" > "$LIBPLACEBO_STAMP"
fi

# Kodi ------------------------------------------------------------------------------------------

step "Kodi: configuring in $BUILD_DIR"
CACHE="$BUILD_DIR/CMakeCache.txt"
if [[ -f "$CACHE" ]]; then
  cached() { sed -n "s/^$1:[A-Z]*=//p" "$CACHE"; }
  [[ "$(cached CMAKE_HOME_DIRECTORY)" == "$KODI_SOURCE" ]] ||
    fail "$BUILD_DIR belongs to a different source folder. Use --build-dir."
  if [[ "$(cached FFMPEG_PATH)" != "$FFMPEG_DIR" || "$(cached LIBPLACEBO_ROOT)" != "$LIBPLACEBO_DIR" ]]; then
    fail "$BUILD_DIR was configured with a different FFmpeg or libplacebo. Delete $CACHE, then run again."
  fi
fi
cmake -S "$KODI_SOURCE" -B "$BUILD_DIR" \
  -DCMAKE_BUILD_TYPE=Release \
  -DCORE_PLATFORM_NAME=wayland \
  -DAPP_RENDER_SYSTEM=gl \
  -DENABLE_INTERNAL_FFMPEG=OFF \
  -DFFMPEG_PATH="$FFMPEG_DIR" \
  -DENABLE_LIBPLACEBO=ON \
  -DLIBPLACEBO_ROOT="$LIBPLACEBO_DIR" \
  -DCMAKE_INSTALL_PREFIX="$PREFIX"

step "Kodi: building with $JOBS jobs"
cmake --build "$BUILD_DIR" -j "$JOBS"

step "Kodi: checking it uses the right libraries"
# A Wayland-only build makes kodi-wayland; a build for several platforms makes kodi.bin.
KODI_BIN="$BUILD_DIR/kodi-wayland"
[[ -x "$KODI_BIN" ]] || KODI_BIN="$BUILD_DIR/kodi.bin"
[[ -x "$KODI_BIN" ]] || fail "the build finished, but there's no kodi-wayland or kodi.bin in $BUILD_DIR."
LDD_OUTPUT="$(ldd "$KODI_BIN")" || fail "ldd couldn't read $KODI_BIN."
check_lib() {
  local name="$1" want="$2" found
  # Search the saved output, so nothing in a pipeline is cut short.
  found="$(awk -v n="$name" 'index($1, n) == 1 && !done { print $3; done = 1 }' <<<"$LDD_OUTPUT")"
  [[ -n "$found" ]] || fail "Kodi isn't linked against $name."
  [[ "$found" == "$want"/* ]] || fail "Kodi uses $found, not the copy in $want."
  note "$name -> $found"
}
check_lib libavcodec "$FFMPEG_DIR"
check_lib libplacebo "$LIBPLACEBO_DIR"

# Tests -----------------------------------------------------------------------------------------

if [[ $WANT_TESTS -eq 1 ]]; then
  step "Tests: building and running kodi-test"
  cmake --build "$BUILD_DIR" -j "$JOBS" --target kodi-test
  ( cd "$BUILD_DIR" && ./kodi-test )
fi

# Gamescope HDR layer ---------------------------------------------------------------------------

if [[ $WANT_GAMESCOPE -eq 1 ]]; then
  step "Gamescope HDR layer"
  gamescope_src="$SRC_DIR/gamescope-3.17.0"
  if [[ ! -e "$gamescope_src" ]]; then
    git clone "$GAMESCOPE_URL" "$gamescope_src"
    git -C "$gamescope_src" checkout --detach "$GAMESCOPE_REVISION"
    git -C "$gamescope_src" submodule update --init --recursive
  fi
  [[ "$(git -C "$gamescope_src" rev-parse HEAD)" == "$GAMESCOPE_REVISION" ]] ||
    fail "$gamescope_src isn't at Gamescope 3.17.0 ($GAMESCOPE_REVISION)."
  KODI_BUILD_DIR="$BUILD_DIR" GAMESCOPE_SOURCE="$gamescope_src" \
    "$KODI_SOURCE/tools/wayland/gamescope-wsi/build-wsi.sh"
fi

# Install ---------------------------------------------------------------------------------------

if [[ $WANT_INSTALL -eq 1 ]]; then
  step "Installing into $PREFIX"
  cmake --install "$BUILD_DIR"
fi

# Done ------------------------------------------------------------------------------------------

step "Done"
if [[ $WANT_INSTALL -eq 1 ]]; then
  note "Kodi is installed in $PREFIX. Add $PREFIX/bin to your PATH, then run: kodi"
else
  note "Run it from the build folder: $KODI_BIN"
  note "Or run this script again with --install to install it into $PREFIX."
fi
note "Binary add-ons, such as inputstream.adaptive for streaming services, aren't built."
note "Python add-ons, such as Emby or Jellyfin, work without them."
