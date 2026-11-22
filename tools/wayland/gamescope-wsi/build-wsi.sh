#!/usr/bin/env bash
set -euo pipefail

TOOL_DIR="$(cd -- "$(dirname -- "$0")" && pwd -P)"
KODI_SOURCE="$(cd -- "$TOOL_DIR/../../.." && pwd -P)"
KODI_BUILD_DIR=${KODI_BUILD_DIR:-/home/dana/kodi-wayland-hdr-build}
GAMESCOPE_SOURCE=${GAMESCOPE_SOURCE:-/home/dana/src/gamescope-3.17.0}
GAMESCOPE_REVISION=e6674a98118ca7b098b98a3874b8f195ae1bf750
PATCH_FILE="$TOOL_DIR/gamescope-3.17.0-native-wayland-hdr-wsi.patch"
PATCH_SHA="$(sha256sum "$PATCH_FILE" | awk '{print $1}')"
PATCH_ID="${PATCH_SHA:0:12}"
INTEGRATION_ROOT="$KODI_BUILD_DIR/gamescope-wsi-native-wayland-3.17.0-$PATCH_ID"
SOURCE_SNAPSHOT="$INTEGRATION_ROOT/source"
BUILD_DIR="$INTEGRATION_ROOT/build"
APP_PREFIX="$INTEGRATION_ROOT/app"
STATE_FILE="$SOURCE_SNAPSHOT/.kodi-native-wsi-source-id"

fail() {
  printf 'ERROR: %s\n' "$*" >&2
  exit 1
}

[[ -d "$KODI_BUILD_DIR" ]] || fail "Kodi build directory not found: $KODI_BUILD_DIR"
[[ -f "$KODI_BUILD_DIR/CMakeCache.txt" ]] || fail "not a configured Kodi build: $KODI_BUILD_DIR"
grep -Fq "CMAKE_HOME_DIRECTORY:INTERNAL=$KODI_SOURCE" "$KODI_BUILD_DIR/CMakeCache.txt" ||
  fail "Kodi build cache does not belong to $KODI_SOURCE"
[[ -d "$GAMESCOPE_SOURCE/.git" || -f "$GAMESCOPE_SOURCE/.git" ]] ||
  fail "Gamescope source is not a Git checkout: $GAMESCOPE_SOURCE"
[[ "$(git -C "$GAMESCOPE_SOURCE" rev-parse HEAD)" == "$GAMESCOPE_REVISION" ]] ||
  fail "Gamescope source HEAD must be $GAMESCOPE_REVISION"
[[ -f "$PATCH_FILE" ]] || fail "integration patch missing: $PATCH_FILE"

mkdir -p "$INTEGRATION_ROOT"
if [[ -f "$STATE_FILE" ]]; then
  expected_state="$GAMESCOPE_REVISION $PATCH_SHA"
  actual_state="$(cat "$STATE_FILE")"
  [[ "$actual_state" == "$expected_state" ]] ||
    fail "existing source snapshot belongs to a different revision or patch; preserve it and select a separate build directory"
else
  [[ ! -e "$SOURCE_SNAPSHOT" ]] ||
    fail "unidentified source snapshot already exists: $SOURCE_SNAPSHOT"
  mkdir -p "$SOURCE_SNAPSHOT"
  git -C "$GAMESCOPE_SOURCE" archive --format=tar "$GAMESCOPE_REVISION" |
    tar -xf - -C "$SOURCE_SNAPSHOT"

  # Gamescope's WSI-only Meson graph needs vkroots plus the pinned GLM and
  # stb wrap sources. Archive exact revisions so dirty parent-tree files and
  # unrelated Gamescope submodules never enter the build.
  vkroots_revision="$(git -C "$GAMESCOPE_SOURCE" ls-tree "$GAMESCOPE_REVISION" subprojects/vkroots | awk '{print $3}')"
  [[ -n "$vkroots_revision" ]] || fail "pinned Gamescope commit has no vkroots gitlink"
  [[ "$(git -C "$GAMESCOPE_SOURCE/subprojects/vkroots" rev-parse HEAD)" == "$vkroots_revision" ]] ||
    fail "vkroots checkout is not at pinned gitlink $vkroots_revision"
  mkdir -p "$SOURCE_SNAPSHOT/subprojects/vkroots"
  git -C "$GAMESCOPE_SOURCE/subprojects/vkroots" archive --format=tar "$vkroots_revision" |
    tar -xf - -C "$SOURCE_SNAPSHOT/subprojects/vkroots"

  for dependency in glm stb; do
    wrap="$SOURCE_SNAPSHOT/subprojects/$dependency.wrap"
    [[ -f "$wrap" ]] || fail "missing pinned wrap: $wrap"
    dependency_revision="$(sed -n 's/^revision = //p' "$wrap" | head -n 1)"
    [[ -n "$dependency_revision" ]] || fail "no pinned revision in $wrap"
    dependency_source="$GAMESCOPE_SOURCE/subprojects/$dependency"
    [[ "$(git -C "$dependency_source" rev-parse HEAD)" == "$dependency_revision" ]] ||
      fail "$dependency source is not at pinned wrap revision $dependency_revision"
    mkdir -p "$SOURCE_SNAPSHOT/subprojects/$dependency"
    git -C "$dependency_source" archive --format=tar "$dependency_revision" |
      tar -xf - -C "$SOURCE_SNAPSHOT/subprojects/$dependency"
    cp "$SOURCE_SNAPSHOT/subprojects/packagefiles/$dependency/meson.build" \
       "$SOURCE_SNAPSHOT/subprojects/$dependency/meson.build"
  done

  patch -d "$SOURCE_SNAPSHOT" -p1 --forward < "$PATCH_FILE"
  grep -Eq '<interface name="gamescope_control" version="7">' \
    "$SOURCE_SNAPSHOT/protocol/gamescope-control.xml" ||
    fail "source snapshot is not using stock gamescope_control v7"
  ! grep -q 'active_display_luminance' "$SOURCE_SNAPSHOT/layer/VkLayer_FROG_gamescope_wsi.cpp" ||
    fail "v8 luminance callback unexpectedly entered the WSI patch"
  printf '%s %s\n' "$GAMESCOPE_REVISION" "$PATCH_SHA" > "$STATE_FILE"
fi

if [[ -f "$BUILD_DIR/meson-private/coredata.dat" ]]; then
  meson configure "$BUILD_DIR" \
    --prefix="$APP_PREFIX" \
    -Denable_gamescope=false \
    -Denable_gamescope_wsi_layer=true \
    -Denable_openvr_support=false \
    -Denable_tests=false \
    -Dpipewire=disabled
else
  meson setup --wrap-mode=nodownload "$BUILD_DIR" "$SOURCE_SNAPSHOT" \
    --prefix="$APP_PREFIX" \
    -Denable_gamescope=false \
    -Denable_gamescope_wsi_layer=true \
    -Denable_openvr_support=false \
    -Denable_tests=false \
    -Dpipewire=disabled
fi

meson compile -C "$BUILD_DIR" --jobs "${BUILD_JOBS:-4}"

build_manifest="$(find "$BUILD_DIR/layer" -maxdepth 1 -type f -name 'VkLayer_FROG_gamescope_wsi.*.json' -print -quit)"
[[ -n "$build_manifest" ]] || fail "Meson did not generate the FROG manifest"
library="$(python3 -c 'import json,sys; print(json.load(open(sys.argv[1]))["layer"]["library_path"])' "$build_manifest")"
build_library="$(find "$BUILD_DIR/layer" -maxdepth 1 -type f -name 'libVkLayer_FROG_gamescope_wsi_*.so' -print -quit)"
[[ -n "$build_library" ]] || fail "Meson did not build the FROG WSI library"
[[ "$library" == "$APP_PREFIX/"* ]] || fail "generated manifest does not point inside the app-local prefix: $library"
mkdir -p "$(dirname "$library")" "$APP_PREFIX/share/vulkan/implicit_layer.d"
cp "$build_library" "$library"
manifest="$APP_PREFIX/share/vulkan/implicit_layer.d/$(basename "$build_manifest")"
cp "$build_manifest" "$manifest"
[[ -f "$library" ]] || fail "app-local WSI library staging failed"

cat > "$INTEGRATION_ROOT/BUILD-INFO.txt" <<EOF
Gamescope source commit: $GAMESCOPE_REVISION
Gamescope protocol: stock v7
Kodi integration patch SHA-256: $PATCH_SHA
Build source snapshot: $SOURCE_SNAPSHOT
Meson build directory: $BUILD_DIR
Application-local prefix: $APP_PREFIX
Layer manifest: $manifest
Layer library: $library
Layer library SHA-256: $(sha256sum "$library" | awk '{print $1}')
Gamescope compositor target built: no
Kodi binary linkage to FROG: no
Gamescope default assets installed: no
EOF

printf 'WSI build and staging succeeded.\n'
printf 'Manifest: %s\nLibrary:  %s\n' "$manifest" "$library"
sha256sum "$library"
