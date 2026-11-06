#!/usr/bin/env bash
set -Eeuo pipefail

SRC=${KODI_SOURCE:-/home/dana/kodi-wayland-hdr}
BUILD=${KODI_BUILD:-/home/dana/kodi-wayland-hdr-build}
BIN=${KODI_BIN:-$BUILD/kodi.bin}
DESKTOP=${XDG_DESKTOP_DIR:-$HOME/Desktop}
VIDEO_MODE=${KODI_VULKAN_VIDEO_MODE:-NORMAL}
FLIGHT_PROFILE=${KODI_VULKAN_FLIGHT_PROFILE:-FULL}
SCENARIO=${KODI_FLIGHT_SCENARIO:-unspecified}
case "$FLIGHT_PROFILE" in
  FULL|CLOCK_CADENCE|VULKAN_PRESENTATION|SHUTDOWN_OWNERSHIP|SLOT_ADMISSION|OWNER_PROGRESS|RENDERER_COMPARISON) ;;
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
if [[ ! "$SCENARIO" =~ ^[A-Za-z0-9_-]+$ ]]; then
  printf 'KODI_FLIGHT_SCENARIO must contain only letters, digits, _ or -\n' >&2
  exit 2
fi
export KODI_VULKAN_VIDEO_MODE="$VIDEO_MODE"
DIAGNOSTIC_CATEGORIES=${KODI_VULKAN_DIAGNOSTICS:-}
KODI_ARGS=()
diagnostics_argument_seen=0
for argument in "$@"; do
  case "$argument" in
    --diagnostics=*)
      if (( diagnostics_argument_seen )); then
        printf 'Specify --diagnostics only once.\n' >&2
        exit 2
      fi
      if [[ -n ${KODI_VULKAN_DIAGNOSTICS:-} ]]; then
        printf 'Use either --diagnostics=... or KODI_VULKAN_DIAGNOSTICS, not both.\n' >&2
        exit 2
      fi
      diagnostics_argument_seen=1
      DIAGNOSTIC_CATEGORIES=${argument#--diagnostics=}
      ;;
    *) KODI_ARGS+=("$argument") ;;
  esac
done
if [[ -n "$DIAGNOSTIC_CATEGORIES" ]]; then
  normalized_categories=$(tr -d '[:space:]' <<<"$DIAGNOSTIC_CATEGORIES" | tr '[:upper:]' '[:lower:]')
  if [[ "$normalized_categories" != all ]]; then
    IFS=',' read -r -a diagnostic_category_list <<<"$normalized_categories"
    for category in "${diagnostic_category_list[@]}"; do
      case "$category" in
        video|ownership|completion|composition|output|presentation|gui|color|runtime) ;;
        *) printf 'Unsupported Vulkan diagnostic category: %s\n' "$category" >&2; exit 2 ;;
      esac
    done
  fi
  export KODI_VULKAN_DIAGNOSTICS="$DIAGNOSTIC_CATEGORIES"
else
  unset KODI_VULKAN_DIAGNOSTICS || true
fi
if [[ ! -x "$BIN" ]]; then
  printf 'Preflight failed: Kodi binary is not executable: %s\n' "$BIN" >&2
  exit 2
fi
KODI_HELP=$("$BIN" --help 2>&1) || {
  printf 'Preflight failed: installed Kodi --help probe failed.\n' >&2
  exit 2
}
AVAILABLE_WINDOW_SYSTEMS=$(sed -n 's/.*Available window systems are: //p' <<<"$KODI_HELP" | head -n 1)
if [[ -z "$AVAILABLE_WINDOW_SYSTEMS" ]]; then
  printf 'Preflight failed: executable does not advertise its available window systems.\n' >&2
  exit 2
fi
requested_windowing=
requested_renderer=auto
for argument in "${KODI_ARGS[@]}"; do
  case "$argument" in
    --windowing=*) requested_windowing=${argument#--windowing=} ;;
    --renderer=*) requested_renderer=${argument#--renderer=} ;;
  esac
done
if [[ -n "$requested_windowing" ]] &&
   ! tr ', ' '\n\n' <<<"$AVAILABLE_WINDOW_SYSTEMS" | grep -Fxq -- "$requested_windowing"; then
  printf 'Preflight failed: installed Kodi does not expose requested window system %s (available: %s).\n' \
    "$requested_windowing" "$AVAILABLE_WINDOW_SYSTEMS" >&2
  exit 2
fi
if [[ -n "$requested_windowing" ]]; then
  case "$requested_renderer:$requested_windowing" in
    vulkan:wayland-vulkan|gl:wayland|auto:*) ;;
    *)
      printf 'Preflight failed: renderer/window-system combination is incompatible: renderer=%s windowing=%s.\n' \
        "$requested_renderer" "$requested_windowing" >&2
      exit 2
      ;;
  esac
fi
if [[ ${KODI_FLIGHT_DRY_RUN:-0} == 1 ]]; then
  if [[ ! -r "$SRC/AGENTS.md" || ! -r "$(dirname "$0")/analyze.py" ]]; then
    printf 'Preflight failed: source or analyzer path is unavailable.\n' >&2
    exit 2
  fi
  if [[ ! -d "$DESKTOP" || ! -w "$DESKTOP" ]]; then
    printf 'Preflight failed: evidence destination is not writable: %s\n' "$DESKTOP" >&2
    exit 2
  fi
  for argument in "${KODI_ARGS[@]}"; do
    if [[ "$argument" != -* ]]; then
      if [[ ! -f "$argument" || ! -r "$argument" ]]; then
        printf 'Preflight failed: media argument is missing or unreadable: %s\n' \
          "$argument" >&2
        exit 2
      fi
    fi
  done
  printf 'Preflight OK (no capture files created; Kodi not launched)\n'
  printf 'source=%s\nhead=%s\nprofile=%s\nscenario=%s\nbinary=%s\n' \
    "$SRC" "$(git -C "$SRC" rev-parse HEAD)" "$FLIGHT_PROFILE" "$SCENARIO" "$BIN"
  printf 'command='
  printf '%q ' "$BIN" "${KODI_ARGS[@]}"
  printf '\n'
  printf 'diagnostic_categories=%s\n' "${DIAGNOSTIC_CATEGORIES:-disabled}"
  exit 0
fi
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
printf 'diagnostic_categories=%s\n' "${DIAGNOSTIC_CATEGORIES:-disabled}" \
  >> "$OUT/kodi/video-diagnostic-config.txt"
printf 'flight_profile=%s\n' "$FLIGHT_PROFILE" >> "$OUT/kodi/video-diagnostic-config.txt"
printf 'scenario=%s\n' "$SCENARIO" >> "$OUT/kodi/video-diagnostic-config.txt"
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
  printf 'profile_data_root=%s\n' "${KODI_DATA:-$HOME/.kodi}"
  printf 'recording_window=KODI_PROCESS_LIFETIME\n'
  printf 'recording_activation=recorder_init_before_first_event;profile_filter_before_reservation\n'
printf 'text_diagnostics=%s\n' "${DIAGNOSTIC_CATEGORIES:-disabled}"
  printf 'recording_deactivation=normal_process_exit_after_owner_shutdown\n'
  printf 'mid_session_arm=UNAVAILABLE;use_direct_media_launch_to_avoid_menu_preamble\n'
  printf 'opt_in=KODI_VULKAN_FLIGHT_RECORDER absolute JSONL path\n'
  printf 'durable_sidecar=%s.flightbin\n' "$KODI_VULKAN_FLIGHT_RECORDER"
} > "$OUT/kodi/flight-recorder-config.txt"
printf 'KODI_VULKAN_VIDEO_MODE=%q ' "$VIDEO_MODE" > "$OUT/kodi/command.txt"
printf '%q ' "$BIN" "${KODI_ARGS[@]}" >> "$OUT/kodi/command.txt"
printf '\n' >> "$OUT/kodi/command.txt"
date --iso-8601=ns > "$OUT/kodi/launch-time.txt"
date +%s > "$OUT/kodi/launch-epoch.txt"
date +%s%N > "$OUT/kodi/launch-epoch-ns.txt"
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
"$BIN" "${KODI_ARGS[@]}" > "$OUT/kodi/console.log" 2>&1
KODI_STATUS=$?
set -e
stop_drm_snapshotter
trap - EXIT INT TERM
printf '%s\n' "$KODI_STATUS" > "$OUT/kodi/exit-status.txt"
date --iso-8601=ns > "$OUT/kodi/exit-time.txt"
KODI_PROFILE_DATA=${KODI_DATA:-"$HOME/.kodi"}
PROFILE_LOG="$KODI_PROFILE_DATA/temp/kodi.log"
if [[ -f "$PROFILE_LOG" ]] && python3 - "$PROFILE_LOG" \
   "$(cat "$OUT/kodi/launch-epoch-ns.txt")" <<'PY'
import os, sys
try:
    current = os.stat(sys.argv[1]).st_mtime_ns >= int(sys.argv[2])
except (OSError, ValueError):
    current = False
raise SystemExit(0 if current else 1)
PY
then
  cp "$PROFILE_LOG" "$OUT/kodi/kodi.log"
  printf 'CURRENT_RUN copied=%s mtime=%s launch_epoch=%s\n' "$PROFILE_LOG" \
    "$(stat -c %Y "$PROFILE_LOG")" "$(cat "$OUT/kodi/launch-epoch.txt")" \
    > "$OUT/kodi/kodi-log-status.txt"
else
  printf 'STALE_OR_MISSING_PROFILE_LOG excluded=%s launch_epoch=%s\n' "$PROFILE_LOG" \
    "$(cat "$OUT/kodi/launch-epoch.txt")" > "$OUT/kodi/kodi-log-status.txt"
fi
{
  printf 'Requested command: '
  cat "$OUT/kodi/command.txt"
  printf '\nSelected runtime evidence (verbatim Kodi log lines; not inferred):\n'
  rg -n -i 'Starting Kodi \(|RENDERER-SELECTION .*selected=.*result=ACCEPTED|VIDEO-DECODE .*selected=|GUI-OUTPUT .*resolved=|WAYLAND-VULKAN render-system active|AV_PIX_FMT_(VULKAN|.*)' \
    "$OUT/kodi/kodi.log" "$OUT/kodi/console.log" 2>/dev/null || true
} > "$OUT/kodi/runtime-selection-evidence.txt"
SINCE="@$(cat "$OUT/kodi/launch-epoch.txt")"
journalctl -k --since "$SINCE" > "$OUT/system/kernel-journal.txt" 2>&1 || true
journalctl --user -u pipewire --since "$SINCE" \
  > "$OUT/system/pipewire-journal.txt" 2>&1 || true
coredumpctl info --since "$SINCE" > "$OUT/system/coredumps.txt" 2>&1 || true

mkdir -p "$OUT/analysis"
set +e
python3 "$(dirname "$0")/analyze.py" "$OUT/kodi/vulkan-flight.jsonl" \
  --out "$OUT/analysis" > "$OUT/analysis-summary.txt" 2>&1
ANALYSIS_STATUS=$?
set -e
printf '%s\n' "$ANALYSIS_STATUS" > "$OUT/analysis/exit-status.txt"
tar --zstd -cf "$ARCHIVE" -C "$(dirname "$OUT")" "$(basename "$OUT")"
printf 'Kodi exit=%s; evidence archive=%s\n' "$KODI_STATUS" "$ARCHIVE"
if (( KODI_STATUS != 0 )); then exit "$KODI_STATUS"; fi
if (( ANALYSIS_STATUS != 0 )); then
  printf 'Flight analysis failed; normal Kodi process exit is not qualified startup/playback.\n' >&2
  exit 1
fi
if [[ ! -s "$OUT/kodi/kodi.log" ]] ||
   ! rg -q 'Starting Kodi \(' "$OUT/kodi/runtime-selection-evidence.txt" ||
   ! rg -q 'RENDERER-SELECTION .*result=ACCEPTED' "$OUT/kodi/runtime-selection-evidence.txt" ||
   ! rg -q 'VIDEO-DECODE .*selected=' "$OUT/kodi/runtime-selection-evidence.txt" ||
   ! rg -q 'GUI-OUTPUT .*result=ACCEPTED' "$OUT/kodi/runtime-selection-evidence.txt"; then
  printf 'Flight lacks current-run Kodi startup and renderer/decode/GUI selection evidence.\n' >&2
  exit 1
fi
if ! python3 - "$OUT/kodi/vulkan-flight.jsonl" <<'PY'
import json, sys
try:
    with open(sys.argv[1], encoding="utf-8") as stream:
        header = json.loads(next(stream))
        events = [json.loads(line) for line in stream if line.strip()]
except (OSError, StopIteration, json.JSONDecodeError):
    raise SystemExit(1)
# Decoder and video-producer events are emitted only by real video-path work.
if header.get("schema") not in (1, 2) or not any(
        event.get("component") in (10, 15) for event in events):
    raise SystemExit(1)
PY
then
  printf 'No valid flight trace containing actual decoder/video-producer events; process exit alone is not success.\n' >&2
  exit 1
fi
printf 'Qualified startup and video trace; evidence archive=%s\n' "$ARCHIVE"
exit 0
