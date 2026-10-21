#!/usr/bin/env bash
set -Eeuo pipefail

OUT=${1:?usage: capture-drm-link-snapshots.sh OUTPUT_FILE}
INTERVAL=${KODI_DRM_SNAPSHOT_INTERVAL:-0.20}
TMP="${OUT}.sample"
PREVIOUS_HASH=

snapshot_connectors() {
  local connector
  for connector in /sys/class/drm/card*-*; do
    [[ -d "$connector" ]] || continue
    [[ -r "$connector/status" || -r "$connector/modes" ]] || continue
    printf '\n[connector] %s\n' "$connector"
    for property in status enabled modes dpms link_status; do
      if [[ -r "$connector/$property" ]]; then
        printf '%s=' "$property"
        tr '\n' ';' < "$connector/$property"
        printf '\n'
      else
        printf '%s=unavailable\n' "$property"
      fi
    done
    if [[ -r "$connector/edid" ]]; then
      printf 'edid_sha256='
      sha256sum "$connector/edid" | awk '{print $1}'
    else
      printf 'edid_sha256=unavailable\n'
    fi
  done
}

snapshot_debugfs() {
  local state
  for state in /sys/kernel/debug/dri/*/state; do
    [[ -r "$state" ]] || continue
    printf '\n[drm_atomic_state] %s\n' "$state"
    # Avoid per-frame plane/framebuffer churn. Retain only connector, mode and link/HDR
    # properties that can help identify a physical output transition.
    rg -i 'connector|link-status|max bpc|colorspace|hdr|dsc|frl|tmds|bpc|crtc|mode|clock|pixel' \
      "$state" || true
  done
}

while :; do
  {
    printf '[sampled_drm_link_state]\n'
    snapshot_connectors
    snapshot_debugfs
  } > "$TMP" 2>&1 || true

  CURRENT_HASH=$(sha256sum "$TMP" | awk '{print $1}')
  if [[ "$CURRENT_HASH" != "$PREVIOUS_HASH" ]]; then
    MONOTONIC_NS=$(python3 -c 'import time; print(time.monotonic_ns())' 2>/dev/null || printf 'unavailable')
    {
      printf '\n===== drm_snapshot monotonic_ns=%s hash=%s =====\n' "$MONOTONIC_NS" "$CURRENT_HASH"
      cat "$TMP"
      if command -v drm_info >/dev/null 2>&1; then
        printf '\n[drm_info]\n'
        drm_info 2>&1 || true
      else
        printf '\n[drm_info] unavailable\n'
      fi
      if command -v modetest >/dev/null 2>&1; then
        printf '\n[modetest_connectors]\n'
        modetest -c 2>&1 || true
      else
        printf '\n[modetest_connectors] unavailable\n'
      fi
    } >> "$OUT"
    PREVIOUS_HASH=$CURRENT_HASH
  fi
  [[ ${KODI_DRM_SNAPSHOT_ONCE:-0} == 1 ]] && break
  sleep "$INTERVAL"
done
