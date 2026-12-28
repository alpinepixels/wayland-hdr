#!/usr/bin/env bash
set -euo pipefail

TOOL_DIR="$(cd -- "$(dirname -- "$0")" && pwd -P)"
KODI_SOURCE="$(cd -- "$TOOL_DIR/../../.." && pwd -P)"
KODI_BUILD_DIR=${KODI_BUILD_DIR:-$KODI_SOURCE/build}
GAMESCOPE=${GAMESCOPE_BIN:-$(command -v gamescope || true)}
# A build for several platforms makes kodi.bin; a Wayland-only build makes kodi-wayland.
DEFAULT_KODI_BIN=$KODI_BUILD_DIR/kodi.bin
if [[ ! -e "$DEFAULT_KODI_BIN" && -e "$KODI_BUILD_DIR/kodi-wayland" ]]; then
  DEFAULT_KODI_BIN=$KODI_BUILD_DIR/kodi-wayland
fi
KODI_BIN=${KODI_BIN:-$DEFAULT_KODI_BIN}
KODI_LAUNCHER="$TOOL_DIR/run-kodi.sh"
PATCH_SHA="$(sha256sum "$TOOL_DIR/gamescope-3.17.0-native-wayland-hdr-wsi.patch" | awk '{print $1}')"
PATCH_ID="${PATCH_SHA:0:12}"
WSI_PREFIX="$KODI_BUILD_DIR/gamescope-wsi-native-wayland-3.17.0-$PATCH_ID/app"
DESKTOP_DIR=${QUALIFICATION_LOG_DIR:-${XDG_DESKTOP_DIR:-}}
if [[ -z "$DESKTOP_DIR" ]]; then
  if command -v xdg-user-dir >/dev/null 2>&1; then
    DESKTOP_DIR=$(xdg-user-dir DESKTOP)
  else
    DESKTOP_DIR="$HOME/Desktop"
  fi
fi
STAMP="$(date +%Y%m%d-%H%M%S)"
PREFIX="$DESKTOP_DIR/kodi-native-wayland-frog-$STAMP"
GAMESCOPE_LOG="$PREFIX-gamescope.log"
KODI_LOG="$PREFIX-kodi.log"
KODI_STATUS="$PREFIX-kodi-exit.txt"
SUMMARY="$PREFIX-summary.txt"

fail() {
  printf 'ERROR: %s\n' "$*" >&2
  exit 1
}

[[ -n "$GAMESCOPE" && -x "$GAMESCOPE" ]] ||
  fail "stock Gamescope binary not found; set GAMESCOPE_BIN or add gamescope to PATH"
[[ -x "$KODI_BIN" ]] || fail "Kodi binary not found: $KODI_BIN"
[[ -x "$KODI_LAUNCHER" ]] || fail "Kodi WSI launcher is not executable: $KODI_LAUNCHER"
[[ -d "$KODI_BUILD_DIR" ]] || fail "Kodi build directory is missing"
[[ -d "$WSI_PREFIX" ]] ||
  fail "private WSI layer has not been built and staged"
[[ -d "$DESKTOP_DIR" ]] || fail "qualification log directory is missing: $DESKTOP_DIR"
if pgrep -x kodi.bin >/dev/null 2>&1 || pgrep -x kodi-wayland >/dev/null 2>&1 || pgrep -x kodi >/dev/null 2>&1; then
  fail "a Kodi process is already running; close it before starting this qualification"
fi

# Native Wayland cursor support (needed for Kodi to hide the pointer) arrived in 3.17.2.
GAMESCOPE_MIN_VERSION=3.17.2
GAMESCOPE_VERSION="$("$GAMESCOPE" --version 2>&1 | grep -oE 'version [0-9]+(\.[0-9]+)+' | head -n1 | cut -d' ' -f2 || true)"
if [[ -z "$GAMESCOPE_VERSION" ]]; then
  printf 'WARNING: could not read the Gamescope version from %s\n' "$GAMESCOPE" >&2
elif [[ "$(printf '%s\n%s\n' "$GAMESCOPE_MIN_VERSION" "$GAMESCOPE_VERSION" | sort -V | head -n1)" != \
        "$GAMESCOPE_MIN_VERSION" ]]; then
  printf 'WARNING: Gamescope %s is older than %s; Kodi will not be able to hide the cursor\n' \
    "$GAMESCOPE_VERSION" "$GAMESCOPE_MIN_VERSION" >&2
fi

cd "$KODI_BUILD_DIR"
export KODI_BUILD_DIR KODI_BIN
export KODI_GAMESCOPE_WSI=auto

cat <<EOF
Starting Kodi inside Gamescope ${GAMESCOPE_VERSION:-(unknown version)}.
Play the Sony HDR10 sample manually, then stop playback and exit Kodi normally.
Gamescope log: $GAMESCOPE_LOG
Kodi log:      $KODI_LOG
Kodi status:   $KODI_STATUS
EOF

if env -u DISPLAY DISABLE_GAMESCOPE_WSI=1 "$GAMESCOPE" \
  --backend wayland \
  --expose-wayland \
  --hdr-enabled \
  -f \
  -W 3840 -H 2160 \
  -w 3840 -h 2160 \
  -r 144 \
  -- \
  bash -c '
    launcher=$1
    kodi_log=$2
    kodi_status=$3
    if env -u DISPLAY "$launcher" --windowing=wayland-vulkan \
      --renderer=vulkan --decode=vulkan >>"$kodi_log" 2>&1; then
      kodi_rc=0
    else
      kodi_rc=$?
    fi
    printf "%s\n" "$kodi_rc" >"$kodi_status"
    exit "$kodi_rc"
  ' _ "$KODI_LAUNCHER" "$KODI_LOG" "$KODI_STATUS" \
  > "$GAMESCOPE_LOG" 2>&1
then
  GAMESCOPE_RC=0
else
  GAMESCOPE_RC=$?
fi

if [[ -f "$KODI_STATUS" ]]; then
  KODI_RC="$(cat "$KODI_STATUS")"
else
  KODI_RC=not-recorded
fi

{
  printf 'Physical HDR qualification: NOT TESTED by the launcher itself\n'
  printf 'Gamescope exit status: %s\n' "$GAMESCOPE_RC"
  printf 'Kodi child exit status: %s\n' "$KODI_RC"
  printf 'Gamescope binary: %s\n' "$GAMESCOPE"
  printf 'Gamescope version: %s\n' "${GAMESCOPE_VERSION:-unknown}"
  printf 'Kodi binary: %s\n' "$KODI_BIN"
  sha256sum "$GAMESCOPE" "$KODI_BIN"
  printf 'Gamescope log: %s\nKodi log: %s\n' "$GAMESCOPE_LOG" "$KODI_LOG"
} > "$SUMMARY"

cat "$SUMMARY"
printf 'Summary: %s\n' "$SUMMARY"

if [[ "$KODI_RC" != 0 && "$KODI_RC" != not-recorded ]]; then
  exit "$KODI_RC"
fi
exit "$GAMESCOPE_RC"
