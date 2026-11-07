#!/usr/bin/env bash
set -Eeuo pipefail
umask 077

SCRIPT_DIR=$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")" && pwd)
ANALYZER=${KODI_FLIGHT_ANALYZER:-$SCRIPT_DIR/analyze.py}

# Analysis can be repeated independently from an extracted raw flight directory. It writes
# outside that directory, so the immutable capture archive is never changed or lost.
if [[ ${1:-} == --analyze-only ]]; then
  shift
  if (($# < 1 || $# > 2)); then
    printf 'Usage: %s --analyze-only FLIGHT_DIRECTORY [ANALYSIS_DIRECTORY]\n' "$0" >&2
    exit 2
  fi
  FLIGHT_DIR=$1
  if [[ ! -d "$FLIGHT_DIR" || ! -s "$FLIGHT_DIR/kodi/vulkan-flight.jsonl" ]]; then
    printf 'Analysis input must be an extracted flight directory with kodi/vulkan-flight.jsonl.\n' >&2
    exit 2
  fi
  ANALYSIS_OUT=${2:-"$FLIGHT_DIR.analysis-$(date -u +%Y%m%dT%H%M%SZ)"}
  ANALYSIS_STATUS_FILE="$ANALYSIS_OUT.status.txt"
  mkdir -p "$ANALYSIS_OUT"
  ANALYSIS_LOG="$ANALYSIS_OUT/analyze.log"
  ANALYSIS_COMMAND=(python3 "$ANALYZER" "$FLIGHT_DIR/kodi/vulkan-flight.jsonl" --out "$ANALYSIS_OUT")
  printf 'analysis_status=RUNNING\ncommand=' > "$ANALYSIS_STATUS_FILE"
  printf '%q ' "${ANALYSIS_COMMAND[@]}" >> "$ANALYSIS_STATUS_FILE"
  printf '\ninput=%s\noutput=%s\n' "$FLIGHT_DIR" "$ANALYSIS_OUT" >> "$ANALYSIS_STATUS_FILE"
  printf 'Starting independent flight analysis. Log: %s\n' "$ANALYSIS_LOG"
  printf 'command='; printf '%q ' "${ANALYSIS_COMMAND[@]}"; printf '\n'
  ANALYZER_PID=
  stop_analysis_only()
  {
    local signal_name=$1 exit_code=$2
    trap - INT TERM HUP
    if [[ -n "${ANALYZER_PID:-}" ]]; then
      kill -TERM "$ANALYZER_PID" 2>/dev/null || true
      wait "$ANALYZER_PID" 2>/dev/null || true
    fi
    printf 'analysis_status=INTERRUPTED\nsignal=%s\nexit_status=%s\n' \
      "$signal_name" "$exit_code" >> "$ANALYSIS_STATUS_FILE"
    exit "$exit_code"
  }
  trap 'stop_analysis_only INT 130' INT
  trap 'stop_analysis_only TERM 143' TERM
  trap 'stop_analysis_only HUP 129' HUP
  set +e
  "${ANALYSIS_COMMAND[@]}" > "$ANALYSIS_LOG" 2>&1 &
  ANALYZER_PID=$!
  wait "$ANALYZER_PID"
  ANALYSIS_STATUS=$?
  ANALYZER_PID=
  set -e
  trap - INT TERM HUP
  if (( ANALYSIS_STATUS == 0 )); then
    printf 'analysis_status=COMPLETED\nexit_status=0\n' >> "$ANALYSIS_STATUS_FILE"
  else
    printf 'analysis_status=FAILED\nexit_status=%s\n' "$ANALYSIS_STATUS" >> "$ANALYSIS_STATUS_FILE"
  fi
  tail -n 30 "$ANALYSIS_LOG"
  exit "$ANALYSIS_STATUS"
fi

SRC=${KODI_SOURCE:-/home/dana/kodi-wayland-hdr}
BUILD=${KODI_BUILD:-/home/dana/kodi-wayland-hdr-build}
KODI_BIN_EXPLICIT=${KODI_BIN+x}
BIN=${KODI_BIN:-$BUILD/kodi.bin}
DESKTOP=${XDG_DESKTOP_DIR:-$HOME/Desktop}
VIDEO_MODE=${KODI_VULKAN_VIDEO_MODE:-NORMAL}
FLIGHT_PROFILE=${KODI_VULKAN_FLIGHT_PROFILE:-FULL}
SCENARIO=${KODI_FLIGHT_SCENARIO:-unspecified}
CAPTURE_ONLY=${KODI_FLIGHT_CAPTURE_ONLY:-0}
RUN_ANALYSIS=${KODI_FLIGHT_ANALYZE:-0}
RECORDER_STORAGE=${KODI_FLIGHT_RECORDER_STORAGE:-tmpfs}
PERF_KERNEL=${KODI_FLIGHT_PERF_KERNEL:-0}
PERF_SECONDS=${KODI_FLIGHT_PERF_SECONDS:-30}
if [[ $CAPTURE_ONLY == 1 ]]; then RUN_ANALYSIS=0; fi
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
    --capture-only) CAPTURE_ONLY=1; RUN_ANALYSIS=0 ;;
    --analyze-after-capture) RUN_ANALYSIS=1 ;;
    --recorder-storage=tmpfs|--recorder-storage=disk)
      RECORDER_STORAGE=${argument#*=}
      ;;
    --perf-kernel)
      PERF_KERNEL=1
      ;;
    --perf-kernel=*)
      PERF_KERNEL=1
      PERF_SECONDS=${argument#*=}
      ;;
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
if [[ "$CAPTURE_ONLY" == 1 && "$RUN_ANALYSIS" == 1 ]]; then
  printf 'Capture-only mode cannot run post-capture analysis.\n' >&2
  exit 2
fi
if [[ "$CAPTURE_ONLY" != 0 && "$CAPTURE_ONLY" != 1 ]] ||
   [[ "$RUN_ANALYSIS" != 0 && "$RUN_ANALYSIS" != 1 ]]; then
  printf 'KODI_FLIGHT_CAPTURE_ONLY and KODI_FLIGHT_ANALYZE must be 0 or 1.\n' >&2
  exit 2
fi
if [[ "$RECORDER_STORAGE" != tmpfs && "$RECORDER_STORAGE" != disk ]]; then
  printf 'Recorder storage must be tmpfs or disk (disk is an explicit fallback).\n' >&2
  exit 2
fi
if [[ "$PERF_KERNEL" != 0 && "$PERF_KERNEL" != 1 ]] ||
   [[ ! "$PERF_SECONDS" =~ ^[0-9]+$ ]] || (( PERF_SECONDS < 1 || PERF_SECONDS > 60 )); then
  printf 'Perf trace setting is invalid; optional kernel trace duration must be 1..60 seconds.\n' >&2
  exit 2
fi
RECORDER_CAPACITY=${KODI_VULKAN_FLIGHT_RECORDER_EVENTS:-4000000}
if [[ ! "$RECORDER_CAPACITY" =~ ^[0-9]+$ ]] ||
   (( RECORDER_CAPACITY < 1 || RECORDER_CAPACITY > 4000000 )); then
  printf 'KODI_VULKAN_FLIGHT_RECORDER_EVENTS must be between 1 and 4000000.\n' >&2
  exit 2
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
  if [[ ! -r "$SRC/AGENTS.md" || ! -r "$ANALYZER" ]]; then
    printf 'Preflight failed: source or analyzer path is unavailable.\n' >&2
    exit 2
  fi
  if [[ ! -d "$DESKTOP" || ! -w "$DESKTOP" ]]; then
    printf 'Preflight failed: evidence destination is not writable: %s\n' "$DESKTOP" >&2
    exit 2
  fi
  if [[ "$RECORDER_STORAGE" == tmpfs ]]; then
    RESERVE_BYTES=$((128 * 1024 * 1024))
    if [[ "$PERF_KERNEL" == 1 ]]; then
      RESERVE_BYTES=$((RESERVE_BYTES + 256 * 1024 * 1024))
    fi
    python3 "$SCRIPT_DIR/flight_recorder_storage.py" check \
      --runtime-dir "${XDG_RUNTIME_DIR:-}" --capacity "$RECORDER_CAPACITY" \
      --reserve-bytes "$RESERVE_BYTES" --budget-bytes "$((1024 * 1024 * 1024))" || {
        printf 'Preflight failed: tmpfs recorder storage is unavailable; explicitly select --recorder-storage=disk to use the disk-backed fallback.\n' >&2
        exit 2
      }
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
  printf 'capture_only=%s\nanalysis=%s\n' "$CAPTURE_ONLY" "$RUN_ANALYSIS"
  printf 'recorder_storage=%s\nperf_kernel=%s perf_seconds=%s\n' \
    "$RECORDER_STORAGE" "$PERF_KERNEL" "$PERF_SECONDS"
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

KODI_PID=
DRM_SNAPSHOT_PID=
METRICS_PID=
PERF_PID=
RECORDER_RUNTIME_DIR=
RECORDER_SIDECAR_ACTIVE=
METRICS_ACTIVE=
PERF_ACTIVE=
STORAGE_COPY_OK=1
RAW_ARCHIVE_CREATED=0
stop_drm_snapshotter()
{
  if [[ -n "${DRM_SNAPSHOT_PID:-}" ]]; then
    kill "$DRM_SNAPSHOT_PID" 2>/dev/null || true
    wait "$DRM_SNAPSHOT_PID" 2>/dev/null || true
    DRM_SNAPSHOT_PID=
  fi
}
stop_capture_monitors()
{
  for monitor_pid in "${METRICS_PID:-}" "${PERF_PID:-}"; do
    if [[ -n "$monitor_pid" ]]; then
      kill -TERM "$monitor_pid" 2>/dev/null || true
      wait "$monitor_pid" 2>/dev/null || true
    fi
  done
  METRICS_PID=
  PERF_PID=
}
copy_recorder_artifacts()
{
  if [[ -z "${RECORDER_RUNTIME_DIR:-}" ]]; then
    STORAGE_COPY_OK=1
    local sidecar_bytes=0
    [[ -f "$RECORDER_SIDECAR_ACTIVE" ]] && sidecar_bytes=$(stat -c %s "$RECORDER_SIDECAR_ACTIVE")
    local expected_bytes=$((64 + RECORDER_CAPACITY * 136))
    local state=VALID
    (( sidecar_bytes == expected_bytes )) || state=INCOMPLETE_OR_INVALID
    {
      printf 'sidecar_state=%s\n' "$state"
      printf 'sidecar_active_path=%s\nsidecar_archived_path=%s\n' \
        "$RECORDER_SIDECAR_ACTIVE" "$OUT/kodi/vulkan-flight.jsonl.flightbin"
      printf 'sidecar_expected_bytes=%s\nsidecar_archived_bytes=%s\n' \
        "$expected_bytes" "$sidecar_bytes"
      printf 'copy_complete=true\ncopy_mode=already_in_evidence_directory\n'
    } > "$OUT/kodi/recorder-copy-status.txt"
    return 0
  fi
  local copy_source copy_destination
  for pair in \
    "$RECORDER_SIDECAR_ACTIVE|$OUT/kodi/vulkan-flight.jsonl.flightbin" \
    "$METRICS_ACTIVE|$OUT/system/recorder-metrics.jsonl" \
    "$PERF_ACTIVE|$OUT/system/perf.data" \
    "$RECORDER_RUNTIME_DIR/perf-tracepoint-schemas.txt|$OUT/system/perf-tracepoint-schemas.txt" \
    "$RECORDER_RUNTIME_DIR/perf-status.json|$OUT/system/perf-status.json" \
    "$RECORDER_RUNTIME_DIR/perf.data.log|$OUT/system/perf.data.log"; do
    copy_source=${pair%%|*}
    copy_destination=${pair#*|}
    if [[ -f "$copy_source" ]]; then
      if ! python3 "$SCRIPT_DIR/flight_recorder_storage.py" copy \
          --source "$copy_source" --destination "$copy_destination" \
          >> "$OUT/kodi/recorder-copy.log" 2>&1; then
        STORAGE_COPY_OK=0
        printf 'COPY_FAILED source=%s destination=%s\n' "$copy_source" "$copy_destination" \
          >> "$OUT/kodi/recorder-copy.log"
      fi
    elif [[ "$copy_source" == "$RECORDER_SIDECAR_ACTIVE" ]]; then
      STORAGE_COPY_OK=0
      printf 'SIDECAR_MISSING source=%s\n' "$copy_source" >> "$OUT/kodi/recorder-copy.log"
    fi
  done
  local expected_sidecar_bytes actual_sidecar_bytes sidecar_state
  expected_sidecar_bytes=$((64 + RECORDER_CAPACITY * 136))
  actual_sidecar_bytes=0
  if [[ -f "$OUT/kodi/vulkan-flight.jsonl.flightbin" ]]; then
    actual_sidecar_bytes=$(stat -c %s "$OUT/kodi/vulkan-flight.jsonl.flightbin")
  fi
  sidecar_state=VALID
  if (( actual_sidecar_bytes != expected_sidecar_bytes )); then
    sidecar_state=INCOMPLETE_OR_INVALID
  fi
  {
    printf 'sidecar_state=%s\n' "$sidecar_state"
    printf 'sidecar_active_path=%s\n' "$RECORDER_SIDECAR_ACTIVE"
    printf 'sidecar_archived_path=%s\n' "$OUT/kodi/vulkan-flight.jsonl.flightbin"
    printf 'sidecar_expected_bytes=%s\nsidecar_archived_bytes=%s\n' \
      "$expected_sidecar_bytes" "$actual_sidecar_bytes"
    printf 'copy_complete=%s\n' "$STORAGE_COPY_OK"
  } > "$OUT/kodi/recorder-copy-status.txt"
}
cleanup_recorder_tmpfs()
{
  if [[ -n "${RECORDER_RUNTIME_DIR:-}" && -d "$RECORDER_RUNTIME_DIR" ]] &&
     (( RAW_ARCHIVE_CREATED == 1 && STORAGE_COPY_OK == 1 )); then
    python3 "$SCRIPT_DIR/flight_recorder_storage.py" cleanup \
      --capture-dir "$RECORDER_RUNTIME_DIR" --runtime-dir "$XDG_RUNTIME_DIR" \
      >> "$OUT/kodi/recorder-copy.log" 2>&1 || {
        printf 'TMPFS_CLEANUP_FAILED path=%s\n' "$RECORDER_RUNTIME_DIR" \
          >> "$OUT/kodi/recorder-copy-status.txt"
      }
  fi
}
prepare_recorder_storage()
{
  export KODI_VULKAN_FLIGHT_RECORDER="$OUT/kodi/vulkan-flight.jsonl"
  export KODI_VULKAN_FLIGHT_RECORDER_EVENTS="$RECORDER_CAPACITY"
  if [[ "$RECORDER_STORAGE" == tmpfs ]]; then
    local reserve_bytes
    reserve_bytes=$((128 * 1024 * 1024))
    if [[ "$PERF_KERNEL" == 1 ]]; then
      reserve_bytes=$((reserve_bytes + 256 * 1024 * 1024))
    fi
    if ! python3 "$SCRIPT_DIR/flight_recorder_storage.py" prepare \
        --runtime-dir "${XDG_RUNTIME_DIR:-}" --capacity "$RECORDER_CAPACITY" \
        --reserve-bytes "$reserve_bytes" --budget-bytes "$((1024 * 1024 * 1024))" \
        > "$OUT/kodi/flight-recorder-storage.json" 2> "$OUT/kodi/storage-error.log"; then
      printf 'Recorder tmpfs preparation failed; no Kodi process will be launched. Explicit disk fallback: --recorder-storage=disk\n' >&2
      printf 'capture_status=FAILED\nreason=TMPFS_UNAVAILABLE_OR_INSUFFICIENT\n' \
        > "$OUT/capture-status.txt"
      tar --zstd -cf "$ARCHIVE" -C "$(dirname "$OUT")" "$(basename "$OUT")" || true
      [[ -s "$ARCHIVE" ]] && RAW_ARCHIVE_CREATED=1
      cat "$OUT/kodi/storage-error.log" >&2
      return 1
    fi
    RECORDER_RUNTIME_DIR=$(python3 -c 'import json,sys; print(json.load(open(sys.argv[1]))["capture_dir"])' \
      "$OUT/kodi/flight-recorder-storage.json")
    RECORDER_SIDECAR_ACTIVE=$(python3 -c 'import json,sys; print(json.load(open(sys.argv[1]))["sidecar_active_path"])' \
      "$OUT/kodi/flight-recorder-storage.json")
    METRICS_ACTIVE=$(python3 -c 'import json,sys; print(json.load(open(sys.argv[1]))["metrics_active_path"])' \
      "$OUT/kodi/flight-recorder-storage.json")
    PERF_ACTIVE="$RECORDER_RUNTIME_DIR/perf.data"
  else
    RECORDER_SIDECAR_ACTIVE="$OUT/kodi/vulkan-flight.jsonl.flightbin"
    METRICS_ACTIVE="$OUT/system/recorder-metrics.jsonl"
    PERF_ACTIVE="$OUT/system/perf.data"
    RECORDER_RUNTIME_DIR=
    cat > "$OUT/kodi/flight-recorder-storage.json" <<EOF
{"mode":"disk-explicit-fallback","jsonl_active_path":"$KODI_VULKAN_FLIGHT_RECORDER","sidecar_active_path":"$RECORDER_SIDECAR_ACTIVE","filesystem":"$(stat -f -c %T "$OUT")","evidence_directory":"$OUT"}
EOF
    chmod 600 "$OUT/kodi/flight-recorder-storage.json"
  fi
  export KODI_VULKAN_FLIGHT_RECORDER_SIDECAR="$RECORDER_SIDECAR_ACTIVE"
  export KODI_VULKAN_FLIGHT_RECORDER_REQUIRE_SIDECAR=1
  {
    printf 'storage_mode=%s\n' "$RECORDER_STORAGE"
    printf 'jsonl_active_path=%s\n' "$KODI_VULKAN_FLIGHT_RECORDER"
    printf 'sidecar_active_path=%s\n' "$RECORDER_SIDECAR_ACTIVE"
    printf 'metrics_active_path=%s\n' "$METRICS_ACTIVE"
    printf 'capacity=%s\n' "$RECORDER_CAPACITY"
    printf 'jsonl_filesystem=%s\n' "$(stat -f -c %T "$OUT")"
    printf 'jsonl_mount=%s\n' "$(findmnt -n -o TARGET -T "$OUT" 2>/dev/null || printf unavailable)"
    printf 'sidecar_bytes=%s\n' "$((64 + RECORDER_CAPACITY * 136))"
    printf 'perf_kernel=%s\nperf_max_seconds=%s\n' "$PERF_KERNEL" "$PERF_SECONDS"
    if [[ "$RECORDER_STORAGE" == tmpfs ]]; then
      python3 - "$OUT/kodi/flight-recorder-storage.json" <<'PY'
import json,sys
data=json.load(open(sys.argv[1]))
for key in ("filesystem", "mountpoint", "runtime_dir", "available_bytes_before", "reserve_bytes", "budget_bytes"):
    print(f"{key}={data[key]}")
PY
    else
      printf 'fallback=EXPLICIT_DISK_BACKED_NOT_TMPFS_ISOLATED\n'
    fi
  } >> "$OUT/kodi/flight-recorder-storage.txt"
  chmod 600 "$OUT/kodi/flight-recorder-storage.txt"
}
preserve_interrupted_capture()
{
  local signal_name=$1 exit_code=$2
  trap - INT TERM HUP
  stop_drm_snapshotter
  if [[ -n "${KODI_PID:-}" ]]; then
    kill -TERM "$KODI_PID" 2>/dev/null || true
    wait "$KODI_PID" 2>/dev/null || true
    KODI_PID=
  fi
  stop_capture_monitors
  copy_recorder_artifacts || true
  printf 'capture_status=INTERRUPTED\nsignal=%s\nexit_status=%s\n' \
    "$signal_name" "$exit_code" > "$OUT/capture-status.txt"
  date --iso-8601=ns > "$OUT/interrupt-time.txt"
  local profile_data=${KODI_DATA:-"$HOME/.kodi"}
  if [[ -f "$profile_data/temp/kodi.log" ]]; then
    cp "$profile_data/temp/kodi.log" "$OUT/kodi/kodi.log" || true
    printf 'COPIED_DURING_INTERRUPTION source=%s\n' \
      "$profile_data/temp/kodi.log" > "$OUT/kodi/kodi-log-status.txt"
  fi
  if (( RAW_ARCHIVE_CREATED == 0 )); then
    tar --zstd -cf "$ARCHIVE" -C "$(dirname "$OUT")" "$(basename "$OUT")" && \
      RAW_ARCHIVE_CREATED=1 || true
  fi
  cleanup_recorder_tmpfs
  printf 'Interrupted capture preserved at %s\n' "$ARCHIVE" >&2
  exit "$exit_code"
}
trap 'preserve_interrupted_capture INT 130' INT
trap 'preserve_interrupted_capture TERM 143' TERM
trap 'preserve_interrupted_capture HUP 129' HUP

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

if [[ "$CAPTURE_ONLY" == 1 ]]; then
  BUILD_STATUS=0
  printf 'SKIPPED (capture-only mode; no Kodi or helper compilation requested)\n' \
    > "$OUT/build/build.log"
elif [[ ${KODI_FLIGHT_SKIP_BUILD:-0} == 1 ]]; then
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
  if [[ " ${BUILD_TARGETS[*]} " == *" kodi "* ]]; then
    if [[ "${KODI_BIN_EXPLICIT:-}" == x && "$(readlink -m "$BIN")" != "$(readlink -m "$BUILD/kodi.bin")" ]]; then
      printf 'Refusing to build kodi in %s while KODI_BIN selects a different executable: %s\n' \
        "$BUILD" "$BIN" >&2
      exit 2
    fi
    if [[ -x "$BIN" && ${KODI_FLIGHT_ALLOW_BINARY_REBUILD:-0} != 1 ]]; then
      printf 'Refusing to overwrite existing runtime executable %s; use KODI_FLIGHT_SKIP_BUILD=1 or explicitly authorize with KODI_FLIGHT_ALLOW_BINARY_REBUILD=1.\n' \
        "$BIN" >&2
      exit 2
    fi
  fi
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
BIN_SHA256=$(awk '{print $1}' "$OUT/binary-sha256.txt")
if [[ -n ${KODI_FLIGHT_EXPECTED_BINARY_SHA256:-} &&
      "$BIN_SHA256" != "$KODI_FLIGHT_EXPECTED_BINARY_SHA256" ]]; then
  printf 'Executable SHA-256 does not match KODI_FLIGHT_EXPECTED_BINARY_SHA256.\n' >&2
  exit 2
fi
printf 'sha256=%s\npath=%s\n' "$BIN_SHA256" "$BIN" > "$OUT/binary-identity.txt"
if command -v readelf >/dev/null 2>&1; then
  BUILD_ID=$(readelf -n "$BIN" 2>/dev/null | sed -n 's/.*Build ID: //p' | head -n 1 || true)
  printf 'build_id=%s\n' "${BUILD_ID:-unavailable}" >> "$OUT/binary-identity.txt"
fi
ldd "$BIN" > "$OUT/system/binary-libraries.txt" 2>&1 || true
pkg-config --modversion libplacebo libavcodec libavutil > "$OUT/system/media-library-versions.txt" 2>&1 || true

printf '\nThe package is prepared. Review the build and source identity above.\n'
printf 'Press y then Enter to launch; any other answer stops before Kodi starts: '
read -r answer
if [[ "$answer" != y && "$answer" != Y ]]; then
  printf 'Launch skipped. Build/source evidence retained at %s\n' "$OUT"
  exit 0
fi

if ! prepare_recorder_storage; then
  exit 2
fi
export KODI_VULKAN_FLIGHT_RECORDER="$OUT/kodi/vulkan-flight.jsonl"
export KODI_VULKAN_FLIGHT_PROFILE="$FLIGHT_PROFILE"
if [[ "$(sha256sum "$BIN" | awk '{print $1}')" != "$BIN_SHA256" ]]; then
  printf 'Executable changed after identity capture; refusing to launch.\n' >&2
  exit 2
fi
{
  printf 'recorder_path=%s\n' "$KODI_VULKAN_FLIGHT_RECORDER"
  printf 'event_capacity=%s\n' "$KODI_VULKAN_FLIGHT_RECORDER_EVENTS"
  printf 'recorder_sidecar_path=%s\n' "$KODI_VULKAN_FLIGHT_RECORDER_SIDECAR"
  printf 'recorder_sidecar_required=%s\n' "$KODI_VULKAN_FLIGHT_RECORDER_REQUIRE_SIDECAR"
  printf 'profile=%s\n' "$FLIGHT_PROFILE"
  printf 'profile_data_root=%s\n' "${KODI_DATA:-$HOME/.kodi}"
  printf 'recording_window=KODI_PROCESS_LIFETIME\n'
  printf 'recording_activation=recorder_init_before_first_event;profile_filter_before_reservation\n'
  printf 'text_diagnostics=%s\n' "${DIAGNOSTIC_CATEGORIES:-disabled}"
  printf 'recording_deactivation=normal_process_exit_after_owner_shutdown\n'
  printf 'mid_session_arm=UNAVAILABLE;use_direct_media_launch_to_avoid_menu_preamble\n'
  printf 'storage_manifest=%s\n' "$OUT/kodi/flight-recorder-storage.txt"
  printf 'metrics=once-per-second monotonic vmstat io-pressure process-io recorder-counters runtime-available-space\n'
  printf 'optional_perf_kernel=%s max_seconds=%s\n' "$PERF_KERNEL" "$PERF_SECONDS"
  printf 'opt_in=KODI_VULKAN_FLIGHT_RECORDER absolute JSONL path; KODI_VULKAN_FLIGHT_RECORDER_SIDECAR exact sidecar path\n'
} > "$OUT/kodi/flight-recorder-config.txt"
printf 'KODI_VULKAN_VIDEO_MODE=%q ' "$VIDEO_MODE" > "$OUT/kodi/command.txt"
printf '%q ' "$BIN" "${KODI_ARGS[@]}" >> "$OUT/kodi/command.txt"
printf '\n' >> "$OUT/kodi/command.txt"
date --iso-8601=ns > "$OUT/kodi/launch-time.txt"
date +%s > "$OUT/kodi/launch-epoch.txt"
date +%s%N > "$OUT/kodi/launch-epoch-ns.txt"
if [[ ${KODI_FLIGHT_SKIP_DRM_SNAPSHOT:-0} != 1 ]]; then
  "$SCRIPT_DIR/capture-drm-link-snapshots.sh" "$OUT/system/drm-link-snapshots.txt" &
  DRM_SNAPSHOT_PID=$!
fi
set +e
"$BIN" "${KODI_ARGS[@]}" > "$OUT/kodi/console.log" 2>&1 &
KODI_PID=$!
python3 "$SCRIPT_DIR/record_capture_metrics.py" --pid "$KODI_PID" \
  --output "$METRICS_ACTIVE" --sidecar "$RECORDER_SIDECAR_ACTIVE" \
  --runtime-dir "${RECORDER_RUNTIME_DIR:-$OUT}" --interval 1 &
METRICS_PID=$!
if [[ "$PERF_KERNEL" == 1 ]]; then
  python3 "$SCRIPT_DIR/capture_optional_perf.py" --pid "$KODI_PID" \
    --output "$PERF_ACTIVE" --status "${RECORDER_RUNTIME_DIR:-$OUT}/perf-status.json" \
    --seconds "$PERF_SECONDS" &
  PERF_PID=$!
else
  printf '{"status":"NOT_REQUESTED"}\n' > "$OUT/system/perf-status.json"
fi
wait "$KODI_PID"
KODI_STATUS=$?
KODI_PID=
set -e
stop_drm_snapshotter
stop_capture_monitors
copy_recorder_artifacts
trap - INT TERM HUP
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

printf 'capture_status=CAPTURED\nkodi_exit_status=%s\n' "$KODI_STATUS" \
  > "$OUT/capture-status.txt"
printf 'operator_observation=NOT_RECORDED\nphysical_playback_qualification=NOT_ESTABLISHED\n' \
  > "$OUT/kodi/playback-observation.txt"
# Package the raw evidence before optional analysis. Analysis output can be very large and
# must never delay or prevent preservation of the original capture.
tar --zstd -cf "$ARCHIVE" -C "$(dirname "$OUT")" "$(basename "$OUT")"
RAW_ARCHIVE_CREATED=1
cleanup_recorder_tmpfs
printf 'Kodi exit=%s; raw evidence archive=%s\n' "$KODI_STATUS" "$ARCHIVE"
if (( KODI_STATUS != 0 )); then exit "$KODI_STATUS"; fi
if [[ ! -s "$OUT/kodi/kodi.log" ]] ||
   ! rg -q 'Starting Kodi \(' "$OUT/kodi/runtime-selection-evidence.txt" ||
   ! rg -q 'RENDERER-SELECTION .*result=ACCEPTED' "$OUT/kodi/runtime-selection-evidence.txt" ||
   ! rg -q 'VIDEO-DECODE .*selected=' "$OUT/kodi/runtime-selection-evidence.txt" ||
   ! rg -q 'GUI-OUTPUT .*result=ACCEPTED' "$OUT/kodi/runtime-selection-evidence.txt"; then
  printf 'Flight lacks current-run Kodi startup and renderer/decode/GUI selection evidence.\n' >&2
  printf 'capture_qualification=FAILED reason=STARTUP_SELECTION_EVIDENCE\n' \
    > "$OUT.qualification.txt"
  exit 1
fi
set +e
python3 - "$OUT/kodi/vulkan-flight.jsonl" "$OUT/kodi/vulkan-flight.jsonl.flightbin" \
  "$OUT/kodi/recorder-copy-status.txt" > "$OUT/kodi/recorder-integrity.txt" <<'PY'
import json, os, struct, sys
trace_path, sidecar_path, copy_status_path = sys.argv[1:]
try:
    with open(trace_path, encoding="utf-8") as stream:
        header = json.loads(next(stream))
        rows = 0
        video_events = 0
        for line in stream:
            if not line.strip():
                continue
            event = json.loads(line)
            rows += 1
            video_events += event.get("component") in (10, 15)
except (OSError, StopIteration, json.JSONDecodeError):
    print("capture_qualification=FAILED reason=TRACE_MISSING_OR_MALFORMED")
    raise SystemExit(1)
reasons=[]
if header.get("schema") != 2 or header.get("profile_valid") is not True:
    reasons.append("HEADER_SCHEMA_OR_PROFILE")
if not all(type(header.get(key)) is int for key in
           ("capacity", "recorded", "attempted", "overwritten", "write_failures", "dropped")):
    reasons.append("COUNTERS_MISSING_OR_INVALID")
else:
    if header["recorded"] != rows:
        reasons.append("ROW_COUNT_MISMATCH")
    for key in ("overwritten", "write_failures", "dropped"):
        if header[key] != 0:
            reasons.append(key.upper())
if video_events == 0:
    reasons.append("NO_VIDEO_PATH_EVENTS")
try:
    with open(sidecar_path, "rb") as sidecar:
        data=sidecar.read(64)
    magic, version, record_bytes, capacity, session, attempted, overwritten, failures, profile, valid = \
        struct.unpack("<8sIIQQQQQII", data)
    sidecar_bytes=os.path.getsize(sidecar_path)
    profile_codes={"FULL":0,"CLOCK_CADENCE":1,"VULKAN_PRESENTATION":2,
                   "SHUTDOWN_OWNERSHIP":3,"SLOT_ADMISSION":4,"OWNER_PROGRESS":5,
                   "RENDERER_COMPARISON":6}
    if magic != b"KODIFLT1" or version != 2 or record_bytes != 136 or \
       sidecar_bytes != 64 + capacity * record_bytes or capacity != header.get("capacity"):
        reasons.append("SIDECAR_LAYOUT_OR_CAPACITY")
    if valid != 1:
        reasons.append("SIDECAR_PROFILE_INVALID")
    if session != header.get("session"):
        reasons.append("SIDECAR_SESSION_MISMATCH")
    if profile != profile_codes.get(header.get("profile")):
        reasons.append("SIDECAR_PROFILE_MISMATCH")
    if failures != 0 or overwritten != header.get("overwritten") or attempted != header.get("attempted"):
        reasons.append("SIDECAR_COUNTER_MISMATCH")
except (OSError, struct.error):
    reasons.append("SIDECAR_MISSING_OR_MALFORMED")
try:
    copy_status=open(copy_status_path, encoding="utf-8").read()
    if "sidecar_state=VALID" not in copy_status or "copy_complete=true" not in copy_status:
        reasons.append("SIDECAR_COPY_INCOMPLETE")
except OSError:
    reasons.append("SIDECAR_COPY_STATUS_MISSING")
print(f"schema={header.get('schema')} capacity={header.get('capacity')} attempted={header.get('attempted')} recorded={header.get('recorded')} rows={rows} overwritten={header.get('overwritten')} write_failures={header.get('write_failures')} dropped={header.get('dropped')} video_path_events={video_events}")
if reasons:
    print("capture_qualification=FAILED reasons=" + ",".join(reasons))
    raise SystemExit(1)
print("capture_qualification=RECORDER_INTEGRITY_AND_VIDEO_TRACE_VALID")
PY
RECORDER_INTEGRITY_STATUS=$?
set -e
if (( RECORDER_INTEGRITY_STATUS != 0 )); then
  printf 'Recorder integrity or video-path evidence failed; raw evidence has already been archived. See %s/kodi/recorder-integrity.txt.\n' "$OUT" >&2
  exit 1
fi
printf 'capture_evidence=STARTUP_AND_VIDEO_TRACE_PRESENT\nphysical_playback=NOT_ASSESSED\n' \
  > "$OUT.qualification.txt"
if [[ "$RUN_ANALYSIS" == 1 ]]; then
  ANALYSIS_OUT="$OUT.analysis"
  ANALYSIS_STATUS_FILE="$OUT.analysis-status.txt"
  ANALYSIS_LOG="$ANALYSIS_OUT/analyze.log"
  mkdir -p "$ANALYSIS_OUT"
  ANALYSIS_COMMAND=(python3 "$ANALYZER" "$OUT/kodi/vulkan-flight.jsonl" --out "$ANALYSIS_OUT")
  printf 'analysis_status=RUNNING\ncommand=' > "$ANALYSIS_STATUS_FILE"
  printf '%q ' "${ANALYSIS_COMMAND[@]}" >> "$ANALYSIS_STATUS_FILE"
  printf '\ninput_archive=%s\noutput=%s\n' "$ARCHIVE" "$ANALYSIS_OUT" \
    >> "$ANALYSIS_STATUS_FILE"
  printf 'Starting optional analysis after raw archive is safe. Log: %s\n' "$ANALYSIS_LOG"
  ANALYZER_PID=
  preserve_interrupted_analysis()
  {
    local signal_name=$1 exit_code=$2
    trap - INT TERM HUP
    if [[ -n "${ANALYZER_PID:-}" ]]; then
      kill -TERM "$ANALYZER_PID" 2>/dev/null || true
      wait "$ANALYZER_PID" 2>/dev/null || true
      ANALYZER_PID=
    fi
    printf 'analysis_status=INTERRUPTED\nsignal=%s\nexit_status=%s\nraw_archive=%s\n' \
      "$signal_name" "$exit_code" "$ARCHIVE" > "$ANALYSIS_STATUS_FILE"
    printf 'Analysis interrupted; raw archive remains at %s\n' "$ARCHIVE" >&2
    exit "$exit_code"
  }
  trap 'preserve_interrupted_analysis INT 130' INT
  trap 'preserve_interrupted_analysis TERM 143' TERM
  trap 'preserve_interrupted_analysis HUP 129' HUP
  set +e
  "${ANALYSIS_COMMAND[@]}" > "$ANALYSIS_LOG" 2>&1 &
  ANALYZER_PID=$!
  wait "$ANALYZER_PID"
  ANALYSIS_STATUS=$?
  ANALYZER_PID=
  set -e
  trap - INT TERM HUP
  if (( ANALYSIS_STATUS == 0 )); then
    printf 'analysis_status=COMPLETED\nexit_status=0\n' >> "$ANALYSIS_STATUS_FILE"
  else
    printf 'analysis_status=FAILED\nexit_status=%s\n' "$ANALYSIS_STATUS" >> \
      "$ANALYSIS_STATUS_FILE"
    printf 'Analysis failed; the raw archive remains available.\n' >&2
    exit 1
  fi
else
  printf 'analysis_status=SKIPPED\nreason=OPT_IN_ONLY\nraw_archive=%s\n' \
    "$ARCHIVE" > "$OUT.analysis-status.txt"
fi
printf 'Capture integrity checks passed (startup selection and video-path trace events).\n'
printf 'Physical playback observation is not assessed by this wrapper.\n'
printf 'Raw evidence archive=%s\n' "$ARCHIVE"
exit 0
