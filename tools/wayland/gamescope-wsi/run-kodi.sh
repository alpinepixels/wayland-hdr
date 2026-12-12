#!/usr/bin/env bash
set -euo pipefail

TOOL_DIR="$(cd -- "$(dirname -- "$0")" && pwd -P)"
KODI_SOURCE="$(cd -- "$TOOL_DIR/../../.." && pwd -P)"
KODI_BUILD_DIR=${KODI_BUILD_DIR:-$KODI_SOURCE/build}
KODI_BIN=${KODI_BIN:-$KODI_BUILD_DIR/kodi.bin}
PATCH_SHA="$(sha256sum "$TOOL_DIR/gamescope-3.17.0-native-wayland-hdr-wsi.patch" | awk '{print $1}')"
PATCH_ID="${PATCH_SHA:0:12}"
WSI_PREFIX=${KODI_GAMESCOPE_WSI_PREFIX:-$KODI_BUILD_DIR/gamescope-wsi-native-wayland-3.17.0-$PATCH_ID/app}
MODE=${KODI_GAMESCOPE_WSI:-auto}
GAMESCOPE_DISPLAY="$(printenv GAMESCOPE_WAYLAND_DISPLAY || true)"
WAYLAND_DISPLAY_VALUE="$(printenv WAYLAND_DISPLAY || true)"
RENDERER=

fail() {
  printf 'ERROR: %s\n' "$*" >&2
  exit 1
}

[[ -x "$KODI_BIN" ]] || fail "Kodi executable is missing or not executable: $KODI_BIN"
[[ -d "$KODI_BUILD_DIR" ]] || fail "Kodi build directory is missing: $KODI_BUILD_DIR"

for argument in "$@"; do
  case "$argument" in
    --renderer=*) RENDERER="${argument#--renderer=}" ;;
  esac
done

IN_GAMESCOPE=0
if [[ -n "$GAMESCOPE_DISPLAY" && "$WAYLAND_DISPLAY_VALUE" == "$GAMESCOPE_DISPLAY" ]]; then
  IN_GAMESCOPE=1
fi

case "$MODE" in
  auto)
    if [[ "$IN_GAMESCOPE" == 1 && "$RENDERER" == vulkan ]]; then
      ACTIVATE=1
    else
      ACTIVATE=0
    fi
    ;;
  on)
    [[ "$IN_GAMESCOPE" == 1 ]] || fail "KODI_GAMESCOPE_WSI=on requires the Gamescope-provided Wayland display identity"
    [[ "$RENDERER" == vulkan ]] || fail "FROG WSI activation requires an explicit --renderer=vulkan argument"
    ACTIVATE=1
    ;;
  off)
    ACTIVATE=0
    ;;
  *)
    fail "KODI_GAMESCOPE_WSI must be auto, on or off"
    ;;
esac

if [[ "$ACTIVATE" == 1 ]]; then
  missing_reason=
  if [[ ! -d "$WSI_PREFIX" ]]; then
    missing_reason="private WSI app directory is missing: $WSI_PREFIX"
  else
    candidate_manifest="$(find "$WSI_PREFIX" -type f -path '*/vulkan/implicit_layer.d/VkLayer_FROG_gamescope_wsi.*.json' -print -quit)"
    if [[ -z "$candidate_manifest" ]]; then
      missing_reason="private FROG manifest is missing under $WSI_PREFIX"
    else
      candidate_library="$(python3 -c 'import json,sys; print(json.load(open(sys.argv[1]))["layer"]["library_path"])' "$candidate_manifest")"
      [[ -f "$candidate_library" ]] || missing_reason="private FROG library is missing: $candidate_library"
    fi
  fi
  if [[ -n "$missing_reason" ]]; then
    if [[ "$MODE" == auto ]]; then
      printf 'Gamescope Vulkan WSI unavailable; continuing with Kodi fallback: %s\n' "$missing_reason" >&2
      ACTIVATE=0
    else
      fail "$missing_reason"
    fi
  fi
fi

cd "$KODI_BUILD_DIR"

if [[ "$ACTIVATE" == 1 ]]; then
  manifest="$(find "$WSI_PREFIX" -type f -path '*/vulkan/implicit_layer.d/VkLayer_FROG_gamescope_wsi.*.json' -print -quit)"
  library="$(python3 -c 'import json,sys; print(json.load(open(sys.argv[1]))["layer"]["library_path"])' "$manifest")"

  if [[ -v VK_IMPLICIT_LAYER_PATH ]]; then
    ORIGINAL_IMPLICIT_DIRS="$VK_IMPLICIT_LAYER_PATH"
  else
    CONFIG_HOME="$(printenv XDG_CONFIG_HOME || printf '%s/.config' "$HOME")"
    CONFIG_DIRS="$(printenv XDG_CONFIG_DIRS || printf '/etc/xdg')"
    DATA_HOME="$(printenv XDG_DATA_HOME || printf '%s/.local/share' "$HOME")"
    DATA_DIRS="$(printenv XDG_DATA_DIRS || printf '/usr/local/share:/usr/share')"
    ORIGINAL_IMPLICIT_DIRS="$CONFIG_HOME/vulkan/implicit_layer.d:/etc/vulkan/implicit_layer.d:$DATA_HOME/vulkan/implicit_layer.d"
    IFS=: read -r -a config_array <<< "$CONFIG_DIRS"
    IFS=: read -r -a data_array <<< "$DATA_DIRS"
    for directory in "${config_array[@]}"; do
      ORIGINAL_IMPLICIT_DIRS="$ORIGINAL_IMPLICIT_DIRS:$directory/vulkan/implicit_layer.d"
    done
    for directory in "${data_array[@]}"; do
      ORIGINAL_IMPLICIT_DIRS="$ORIGINAL_IMPLICIT_DIRS:$directory/vulkan/implicit_layer.d"
    done
  fi

  overlay="$(mktemp -d "${TMPDIR:-/tmp}/kodi-vk-implicit-layers.XXXXXX")"
  cleanup() {
    rm -rf -- "$overlay"
  }
  trap cleanup EXIT
  python3 "$TOOL_DIR/prepare-implicit-layers.py" "$overlay" "$manifest" "$ORIGINAL_IMPLICIT_DIRS"
  export VK_IMPLICIT_LAYER_PATH="$overlay"
  unset DISABLE_GAMESCOPE_WSI
  export ENABLE_GAMESCOPE_WSI=1
  printf 'Gamescope Vulkan WSI enabled for the Vulkan-renderer launch.\n' >&2
else
  unset ENABLE_GAMESCOPE_WSI
  export DISABLE_GAMESCOPE_WSI=1
  printf 'Gamescope Vulkan WSI disabled (Gamescope=%s, renderer=%s, mode=%s).\n' \
    "$IN_GAMESCOPE" "${RENDERER:-build-default-gl}" "$MODE" >&2
fi

if [[ -n "${KODI_EXIT_STATUS_FILE:-}" ]]; then
  kodi_pid_file=${KODI_PID_FILE:-}
  "$KODI_BIN" "$@" &
  kodi_pid=$!
  if [[ -n "$kodi_pid_file" ]]; then
    printf '%s\n' "$kodi_pid" > "$kodi_pid_file"
  fi
  if [[ -n "${KODI_PID_START_TIME_FILE:-}" ]]; then
    pid_start_time=not-recorded
    if [[ -r "/proc/$kodi_pid/stat" ]]; then
      pid_stat=$(</proc/"$kodi_pid"/stat)
      pid_stat="${pid_stat##*) }"
      read -r -a pid_stat_fields <<< "$pid_stat"
      pid_start_time=${pid_stat_fields[19]:-not-recorded}
    fi
    pid_start_tmp="${KODI_PID_START_TIME_FILE}.tmp.$$"
    printf '%s\n' "$pid_start_time" > "$pid_start_tmp"
    mv -f -- "$pid_start_tmp" "$KODI_PID_START_TIME_FILE"
  fi

  forward_kodi_signal()
  {
    local signal="$1"
    if kill -0 "$kodi_pid" 2>/dev/null; then
      kill -s "$signal" "$kodi_pid" 2>/dev/null || true
    fi
  }
  trap 'forward_kodi_signal HUP' HUP
  trap 'forward_kodi_signal INT' INT
  trap 'forward_kodi_signal TERM' TERM

  while true; do
    if wait "$kodi_pid"; then
      status=0
    else
      status=$?
    fi
    # Bash may return from wait when this supervisor receives a signal even while Kodi is still
    # running. Keep waiting until the child itself has exited so the recorded status belongs to
    # Kodi rather than to an interrupted wait.
    if ! kill -0 "$kodi_pid" 2>/dev/null; then
      break
    fi
  done

  trap - HUP INT TERM
  if [[ -n "${KODI_EXIT_TIMESTAMP_FILE:-}" ]]; then
    timestamp_tmp="${KODI_EXIT_TIMESTAMP_FILE}.tmp.$$"
    printf '%s\n' "$EPOCHREALTIME" > "$timestamp_tmp"
    mv -f -- "$timestamp_tmp" "$KODI_EXIT_TIMESTAMP_FILE"
  fi
  status_tmp="${KODI_EXIT_STATUS_FILE}.tmp.$$"
  printf '%s\n' "$status" > "$status_tmp"
  mv -f -- "$status_tmp" "$KODI_EXIT_STATUS_FILE"
  if [[ -n "${KODI_STATUS_NOTIFY_FIFO:-}" ]]; then
    printf 'kodi-status-recorded\n' > "$KODI_STATUS_NOTIFY_FIFO"
  fi
  exit "$status"
fi

if "$KODI_BIN" "$@"; then
  exit 0
else
  status=$?
  exit "$status"
fi
