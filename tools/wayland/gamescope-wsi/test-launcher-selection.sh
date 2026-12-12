#!/usr/bin/env bash
set -euo pipefail

TOOL_DIR="$(cd -- "$(dirname -- "$0")" && pwd -P)"
KODI_SOURCE="$(cd -- "$TOOL_DIR/../../.." && pwd -P)"
KODI_BUILD_DIR=${KODI_BUILD_DIR:-$KODI_SOURCE/build}
PATCH_SHA="$(sha256sum "$TOOL_DIR/gamescope-3.17.0-native-wayland-hdr-wsi.patch" | awk '{print $1}')"
PATCH_ID="${PATCH_SHA:0:12}"
WSI_PREFIX="$KODI_BUILD_DIR/gamescope-wsi-native-wayland-3.17.0-$PATCH_ID/app"
TEMP_DIR="$(mktemp -d "${TMPDIR:-/tmp}/kodi-frog-launcher-test.XXXXXX")"
FAKE_KODI="$TEMP_DIR/fake-kodi"
trap 'rm -rf -- "$TEMP_DIR"' EXIT

cat > "$FAKE_KODI" <<'EOF'
#!/usr/bin/env bash
set -euo pipefail
printf 'ENABLE=%s\n' "${ENABLE_GAMESCOPE_WSI-<unset>}"
printf 'DISABLE=%s\n' "${DISABLE_GAMESCOPE_WSI-<unset>}"
printf 'IMPLICIT_PATH=%s\n' "${VK_IMPLICIT_LAYER_PATH-<unset>}"
printf 'ARGS=%s\n' "$(IFS='|'; printf '%s' "$*")"
if [[ -n "${VK_IMPLICIT_LAYER_PATH-}" ]]; then
  python3 - "$VK_IMPLICIT_LAYER_PATH" <<'PY'
import json
import pathlib
import sys

names = []
for path in pathlib.Path(sys.argv[1]).glob("*.json"):
    try:
        names.append(json.loads(path.read_text()).get("layer", {}).get("name", ""))
    except json.JSONDecodeError:
        pass
print("FROG_COUNT=" + str(sum(name.startswith("VK_LAYER_FROG_gamescope_wsi_") for name in names)))
print("TEST_MANIFEST=" + str(names.count("VK_LAYER_TEST_preserved")))
print("MESA_DEVICE_SELECT=" + str(names.count("VK_LAYER_MESA_device_select")))
print("MANGOHUD_64=" + str(names.count("VK_LAYER_MANGOHUD_overlay_x86_64")))
PY
fi
EOF
chmod +x "$FAKE_KODI"

fail() {
  printf 'FAIL: %s\n' "$*" >&2
  exit 1
}

has() {
  grep -Fq -- "$2" <<< "$1" || fail "missing expected output: $2"
}

run_case() {
  local mode="$1"
  local wayland="$2"
  local gamescope="$3"
  local renderer="$4"
  local desktop="$5"
  shift 5
  env -u ENABLE_GAMESCOPE_WSI -u DISABLE_GAMESCOPE_WSI \
    -u VK_IMPLICIT_LAYER_PATH -u GAMESCOPE_WAYLAND_DISPLAY -u WAYLAND_DISPLAY \
    KODI_BUILD_DIR="$KODI_BUILD_DIR" KODI_BIN="$FAKE_KODI" \
    KODI_GAMESCOPE_WSI="$mode" KODI_GAMESCOPE_WSI_PREFIX="$WSI_PREFIX" \
    XDG_CURRENT_DESKTOP="$desktop" \
    WAYLAND_DISPLAY="$wayland" GAMESCOPE_WAYLAND_DISPLAY="$gamescope" \
    "$TOOL_DIR/run-kodi.sh" "$renderer" --marker=test "$@"
}

output="$(run_case auto wayland-0 '' --renderer=vulkan KDE 2>&1)"
has "$output" 'ENABLE=<unset>'
has "$output" 'DISABLE=1'
has "$output" 'IMPLICIT_PATH=<unset>'
has "$output" 'ARGS=--renderer=vulkan|--marker=test'

output="$(run_case auto wayland-0 '' --renderer=vulkan GNOME 2>&1)"
has "$output" 'DISABLE=1'

output="$(run_case auto gamescope-0 gamescope-0 --renderer=gl gamescope 2>&1)"
has "$output" 'DISABLE=1'

output="$(run_case auto gamescope-0 gamescope-0 --renderer=vulkan gamescope 2>&1)"
has "$output" 'ENABLE=1'
has "$output" 'DISABLE=<unset>'
has "$output" 'FROG_COUNT=1'
has "$output" 'MESA_DEVICE_SELECT=1'
has "$output" 'MANGOHUD_64=1'
has "$output" 'ARGS=--renderer=vulkan|--marker=test'

CONFLICT_DIR="$TEMP_DIR/conflict-manifests"
mkdir -p "$CONFLICT_DIR"
cat > "$CONFLICT_DIR/old-frog.json" <<'EOF'
{"file_format_version":"1.0.0","layer":{"name":"VK_LAYER_FROG_gamescope_wsi_x86_64","type":"GLOBAL","api_version":"1.3.221","library_path":"/old/system/frog.so"}}
EOF
cat > "$CONFLICT_DIR/other-layer.json" <<'EOF'
{"file_format_version":"1.0.0","layer":{"name":"VK_LAYER_TEST_preserved","type":"GLOBAL","api_version":"1.3.0","library_path":"/test/preserved.so"}}
EOF
output="$(env -u ENABLE_GAMESCOPE_WSI -u DISABLE_GAMESCOPE_WSI \
  KODI_BUILD_DIR="$KODI_BUILD_DIR" KODI_BIN="$FAKE_KODI" \
  KODI_GAMESCOPE_WSI=auto KODI_GAMESCOPE_WSI_PREFIX="$WSI_PREFIX" \
  VK_IMPLICIT_LAYER_PATH="$CONFLICT_DIR" WAYLAND_DISPLAY=gamescope-0 \
  GAMESCOPE_WAYLAND_DISPLAY=gamescope-0 \
  "$TOOL_DIR/run-kodi.sh" --renderer=vulkan --marker=test 2>&1)"
has "$output" 'excluded 1 existing FROG manifest(s)'
has "$output" 'FROG_COUNT=1'
has "$output" 'TEST_MANIFEST=1'

output="$(run_case on gamescope-0 gamescope-0 --renderer=vulkan gamescope 2>&1)"
has "$output" 'ENABLE=1'

output="$(run_case off gamescope-0 gamescope-0 --renderer=vulkan gamescope 2>&1)"
has "$output" 'DISABLE=1'
has "$output" 'IMPLICIT_PATH=<unset>'

output="$(env -u ENABLE_GAMESCOPE_WSI -u DISABLE_GAMESCOPE_WSI \
  -u VK_IMPLICIT_LAYER_PATH KODI_BUILD_DIR="$KODI_BUILD_DIR" KODI_BIN="$FAKE_KODI" \
  KODI_GAMESCOPE_WSI=auto KODI_GAMESCOPE_WSI_PREFIX="$TEMP_DIR/not-staged" \
  WAYLAND_DISPLAY=gamescope-0 GAMESCOPE_WAYLAND_DISPLAY=gamescope-0 \
  "$TOOL_DIR/run-kodi.sh" --renderer=vulkan --marker=fallback 2>&1)"
has "$output" 'continuing with Kodi fallback'
has "$output" 'DISABLE=1'
has "$output" 'ARGS=--renderer=vulkan|--marker=fallback'

if run_case on wayland-0 '' --renderer=vulkan GNOME >/dev/null 2>&1; then
  fail "explicit enable unexpectedly accepted a non-Gamescope Wayland display"
fi
if run_case on gamescope-0 gamescope-0 --renderer=gl gamescope >/dev/null 2>&1; then
  fail "explicit enable unexpectedly accepted the OpenGL renderer"
fi
if env -u ENABLE_GAMESCOPE_WSI -u DISABLE_GAMESCOPE_WSI \
  KODI_BUILD_DIR="$KODI_BUILD_DIR" KODI_BIN="$FAKE_KODI" \
  KODI_GAMESCOPE_WSI=on KODI_GAMESCOPE_WSI_PREFIX="$TEMP_DIR/not-staged" \
  WAYLAND_DISPLAY=gamescope-0 GAMESCOPE_WAYLAND_DISPLAY=gamescope-0 \
  "$TOOL_DIR/run-kodi.sh" --renderer=vulkan >/dev/null 2>&1; then
  fail "explicit enable unexpectedly accepted a missing WSI stage"
fi

printf 'Launcher selection checks passed: KDE Wayland, GNOME Wayland, Gamescope Vulkan/OpenGL, on/off overrides, conflict suppression, implicit-layer preservation, and argument forwarding.\n'
