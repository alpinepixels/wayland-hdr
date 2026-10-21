#!/usr/bin/env bash
set -Eeuo pipefail

SRC=${KODI_SOURCE:-/home/dana/kodi-wayland-hdr}
BUILD=${KODI_BUILD:-/home/dana/kodi-wayland-hdr-build}
BIN=${KODI_BIN:-$BUILD/kodi.bin}
DESKTOP=${XDG_DESKTOP_DIR:-$HOME/Desktop}
VIDEO_MODE=${KODI_VULKAN_VIDEO_MODE:-NORMAL}
FLIGHT_PROFILE=${KODI_VULKAN_FLIGHT_PROFILE:-FULL}
case "$FLIGHT_PROFILE" in
  FULL|CLOCK_CADENCE|VULKAN_PRESENTATION|SHUTDOWN_OWNERSHIP) ;;
  *)
    printf 'Unsupported KODI_VULKAN_FLIGHT_PROFILE: %s\n' "$FLIGHT_PROFILE" >&2
    exit 2
    ;;
esac
if [[ "$VIDEO_MODE" != NORMAL && "$VIDEO_MODE" != VIDEO_ONLY ]]; then
  # The production parser fails closed to NORMAL for any other value. Record that resolved
  # selection explicitly so an archive never mislabels a flight from its requested string.
  VIDEO_MODE=NORMAL
fi
export KODI_VULKAN_VIDEO_MODE="$VIDEO_MODE"
mkdir -p "$DESKTOP"
STAMP=$(date -u +%Y%m%dT%H%M%SZ)
OUT=$(mktemp -d "$DESKTOP/kodi-vulkan-flight-$STAMP-XXXXXX")
ARCHIVE="$OUT.tar.zst"
mkdir "$OUT/build" "$OUT/system" "$OUT/kodi"

printf 'Evidence directory: %s\n' "$OUT"
printf 'Source: %s\nBuild: %s\nBinary: %s\n' "$SRC" "$BUILD" "$BIN"
date --iso-8601=ns > "$OUT/start-wallclock.txt"
date -u --iso-8601=ns > "$OUT/start-utc.txt"
git -C "$SRC" rev-parse HEAD > "$OUT/source-head.txt"
git -C "$SRC" branch --show-current > "$OUT/source-branch.txt"
git -C "$SRC" status --porcelain=v2 --branch > "$OUT/source-status.txt"
git -C "$SRC" diff --binary HEAD > "$OUT/source-diff.patch"
git -C "$SRC" ls-files --others --exclude-standard > "$OUT/untracked-paths.txt"
git -C "$SRC" ls-files -z --others --exclude-standard |
  tar --create --file="$OUT/source-untracked.tar" --directory="$SRC" --null --files-from=-
{
  printf 'head=%s\n' "$(cat "$OUT/source-head.txt")"
  printf 'branch=%s\n' "$(cat "$OUT/source-branch.txt")"
  sha256sum "$OUT/source-diff.patch" "$OUT/source-untracked.tar"
} > "$OUT/source-tree-provenance.txt"
printf 'selected_mode=%s\nselector=KODI_VULKAN_VIDEO_MODE\n' "$VIDEO_MODE" \
  > "$OUT/kodi/video-diagnostic-config.txt"
printf 'flight_profile=%s\n' "$FLIGHT_PROFILE" >> "$OUT/kodi/video-diagnostic-config.txt"
uname -a > "$OUT/system/uname.txt"
cat /etc/fedora-release > "$OUT/system/fedora-release.txt" 2>&1 || true
env | sort | rg '^(WAYLAND|XDG_SESSION|DISPLAY|VK_|AMD|DRI|KODI_)' > "$OUT/system/runtime-env.txt" || true
loginctl show-session "${XDG_SESSION_ID:-}" -a > "$OUT/system/login-session.txt" 2>&1 || true
wayland-info > "$OUT/system/wayland-info.txt" 2>&1 || true
kscreen-doctor -o > "$OUT/system/kscreen-output.txt" 2>&1 || true
vulkaninfo --summary > "$OUT/system/vulkan-summary.txt" 2>&1 || true
pw-cli info 0 > "$OUT/system/pipewire-info.txt" 2>&1 || true

if [[ ${KODI_FLIGHT_SKIP_BUILD:-0} == 1 ]]; then
  if [[ ! -x "$BIN" ]]; then
    printf 'Requested existing binary is not executable: %s\n' "$BIN" >&2
    exit 2
  fi
  printf 'Using existing binary without rebuilding: %s\n' "$BIN"
  BUILD_STATUS=0
  printf 'SKIPPED (KODI_FLIGHT_SKIP_BUILD=1; existing executable verified)\n' \
    > "$OUT/build/build.log"
else
  DEFAULT_TARGETS='rendering_vulkan_test rendering_vulkan kodi-test kodi'
  read -r -a BUILD_TARGETS <<< "${KODI_FLIGHT_BUILD_TARGETS:-$DEFAULT_TARGETS}"
  if ((${#BUILD_TARGETS[@]} == 0)); then
    printf 'KODI_FLIGHT_BUILD_TARGETS must name at least one target\n' >&2
    exit 2
  fi
  for target in "${BUILD_TARGETS[@]}"; do
    case "$target" in
      rendering_vulkan_test|rendering_vulkan|kodi-test|kodi) ;;
      *) printf 'Unsupported flight build target: %s\n' "$target" >&2; exit 2 ;;
    esac
  done
  printf '\nBuilding targets: %s (live output and full log: %s/build/build.log).\n' \
    "${BUILD_TARGETS[*]}" "$OUT"
  set +e
  CCACHE_DISABLE=1 cmake --build "$BUILD" --target "${BUILD_TARGETS[@]}" -j2 2>&1 |
    tee "$OUT/build/build.log"
  BUILD_STATUS=$?
  set -e
fi
printf '%s\n' "$BUILD_STATUS" > "$OUT/build/exit-status.txt"
if (( BUILD_STATUS != 0 )); then
  printf 'Build failed; no application was launched. See %s\n' "$OUT/build/build.log" >&2
  exit "$BUILD_STATUS"
fi
sha256sum "$BIN" > "$OUT/binary-sha256.txt"
ldd "$BIN" > "$OUT/system/binary-libraries.txt" 2>&1 || true
pkg-config --modversion libplacebo libavcodec libavutil > "$OUT/system/media-library-versions.txt" 2>&1 || true

printf '\nThe package is prepared. Review the build and source identity above.\n'
printf 'Press y then Enter to launch; any other answer stops before Kodi starts: '
read -r answer
if [[ "$answer" != y && "$answer" != Y ]]; then
  printf 'Launch skipped. Build/source evidence retained at %s\n' "$OUT"
  exit 0
fi

export KODI_VULKAN_FLIGHT_RECORDER="$OUT/kodi/vulkan-flight.jsonl"
# The latest comparable flight attempted about 1.62m events. Use the recorder's existing
# bounded maximum to leave headroom for a zero-loss capture; callers may lower/override it.
export KODI_VULKAN_FLIGHT_RECORDER_EVENTS=${KODI_VULKAN_FLIGHT_RECORDER_EVENTS:-4000000}
export KODI_VULKAN_FLIGHT_PROFILE="$FLIGHT_PROFILE"
{
  printf 'recorder_path=%s\n' "$KODI_VULKAN_FLIGHT_RECORDER"
  printf 'event_capacity=%s\n' "$KODI_VULKAN_FLIGHT_RECORDER_EVENTS"
  printf 'profile=%s\n' "$FLIGHT_PROFILE"
  printf 'opt_in=KODI_VULKAN_FLIGHT_RECORDER absolute JSONL path\n'
  printf 'durable_sidecar=%s.flightbin\n' "$KODI_VULKAN_FLIGHT_RECORDER"
} > "$OUT/kodi/flight-recorder-config.txt"
printf 'KODI_VULKAN_VIDEO_MODE=%q ' "$VIDEO_MODE" > "$OUT/kodi/command.txt"
printf '%q ' "$BIN" "$@" >> "$OUT/kodi/command.txt"
printf '\n' >> "$OUT/kodi/command.txt"
date --iso-8601=ns > "$OUT/kodi/launch-time.txt"
date +%s > "$OUT/kodi/launch-epoch.txt"
"$(dirname "$0")/capture-drm-link-snapshots.sh" "$OUT/system/drm-link-snapshots.txt" &
DRM_SNAPSHOT_PID=$!
stop_drm_snapshotter()
{
  if [[ -n "${DRM_SNAPSHOT_PID:-}" ]]; then
    kill "$DRM_SNAPSHOT_PID" 2>/dev/null || true
    wait "$DRM_SNAPSHOT_PID" 2>/dev/null || true
    DRM_SNAPSHOT_PID=
  fi
}
trap stop_drm_snapshotter EXIT INT TERM
set +e
"$BIN" "$@" > "$OUT/kodi/console.log" 2>&1
KODI_STATUS=$?
set -e
stop_drm_snapshotter
trap - EXIT INT TERM
printf '%s\n' "$KODI_STATUS" > "$OUT/kodi/exit-status.txt"
date --iso-8601=ns > "$OUT/kodi/exit-time.txt"
cp "$HOME/.kodi/temp/kodi.log" "$OUT/kodi/kodi.log" 2>/dev/null || true
{
  printf 'Requested command: '
  cat "$OUT/kodi/command.txt"
  printf '\nSelected runtime evidence (verbatim Kodi log lines; not inferred):\n'
  rg -n -i 'RENDERER-SELECTION .*selected=.*result=ACCEPTED|VIDEO-DECODE .*selected=|GUI-OUTPUT .*resolved=|WAYLAND-VULKAN render-system active|AV_PIX_FMT_(VULKAN|.*)' \
    "$OUT/kodi/kodi.log" "$OUT/kodi/console.log" 2>/dev/null || true
} > "$OUT/kodi/runtime-selection-evidence.txt"
SINCE="@$(cat "$OUT/kodi/launch-epoch.txt")"
journalctl -k --since "$SINCE" > "$OUT/system/kernel-journal.txt" 2>&1 || true
journalctl --user -u pipewire --since "$SINCE" \
  > "$OUT/system/pipewire-journal.txt" 2>&1 || true
coredumpctl info --since "$SINCE" > "$OUT/system/coredumps.txt" 2>&1 || true

python3 "$(dirname "$0")/analyze.py" "$OUT/kodi/vulkan-flight.jsonl" \
  --out "$OUT/analysis" > "$OUT/analysis-summary.txt" 2>&1 || true
tar --zstd -cf "$ARCHIVE" -C "$(dirname "$OUT")" "$(basename "$OUT")"
printf 'Kodi exit=%s; evidence archive=%s\n' "$KODI_STATUS" "$ARCHIVE"
exit "$KODI_STATUS"
