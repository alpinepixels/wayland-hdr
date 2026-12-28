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

KODI_SOURCE_DEFAULT=$(cd -- "$SCRIPT_DIR/../.." && pwd -P)
SRC=${KODI_SOURCE:-$KODI_SOURCE_DEFAULT}
BUILD=${KODI_BUILD:-$SRC/build}
KODI_BIN_EXPLICIT=${KODI_BIN+x}
# A build for several platforms makes kodi.bin; a Wayland-only build makes kodi-wayland.
DEFAULT_BIN=$BUILD/kodi.bin
if [[ ! -e "$DEFAULT_BIN" && -e "$BUILD/kodi-wayland" ]]; then
  DEFAULT_BIN=$BUILD/kodi-wayland
fi
BIN=${KODI_BIN:-$DEFAULT_BIN}
DESKTOP=${XDG_DESKTOP_DIR:-$HOME/Desktop}
VIDEO_MODE=${KODI_VULKAN_VIDEO_MODE:-NORMAL}
FLIGHT_PROFILE=${KODI_VULKAN_FLIGHT_PROFILE:-FULL}
NON_QUALIFICATION=${KODI_FLIGHT_NON_QUALIFICATION:-0}
SCENARIO=${KODI_FLIGHT_SCENARIO:-unspecified}
CAPTURE_ONLY=${KODI_FLIGHT_CAPTURE_ONLY:-0}
RUN_ANALYSIS=${KODI_FLIGHT_ANALYZE:-0}
RECORDER_STORAGE=${KODI_FLIGHT_RECORDER_STORAGE:-tmpfs}
PERF_KERNEL=${KODI_FLIGHT_PERF_KERNEL:-0}
PERF_SECONDS=${KODI_FLIGHT_PERF_SECONDS:-30}
if [[ $CAPTURE_ONLY == 1 ]]; then RUN_ANALYSIS=0; fi
case "$FLIGHT_PROFILE" in
  FULL|CLOCK_CADENCE|VULKAN_PRESENTATION|SHUTDOWN_OWNERSHIP|SLOT_ADMISSION|OWNER_PROGRESS|RENDERER_COMPARISON|GUI_NAVIGATION|VIDEO_QUALIFICATION|AV_STARTUP_QUALIFICATION|GUI_CAUSALITY|APPLICATION_LATENCY|DATABASE_PERFORMANCE|MEMORY_PERFORMANCE) ;;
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
if [[ "$NON_QUALIFICATION" != 0 && "$NON_QUALIFICATION" != 1 ]]; then
  printf 'KODI_FLIGHT_NON_QUALIFICATION must be 0 or 1.\n' >&2
  exit 2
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
        video|ownership|completion|composition|output|presentation|gui|color|runtime|subtitle) ;;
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
if [[ -n ${KODI_FLIGHT_GUI_NAVIGATION_PERFORMED:-} &&
      ${KODI_FLIGHT_GUI_NAVIGATION_PERFORMED} != 0 &&
      ${KODI_FLIGHT_GUI_NAVIGATION_PERFORMED} != 1 ]]; then
  printf 'KODI_FLIGHT_GUI_NAVIGATION_PERFORMED must be 0 or 1 when supplied.\n' >&2
  exit 2
fi
if [[ "$FLIGHT_PROFILE" == GUI_NAVIGATION || "$FLIGHT_PROFILE" == VIDEO_QUALIFICATION || "$FLIGHT_PROFILE" == AV_STARTUP_QUALIFICATION || "$FLIGHT_PROFILE" == DATABASE_PERFORMANCE || "$FLIGHT_PROFILE" == MEMORY_PERFORMANCE ]]; then
  if ! command -v strings >/dev/null 2>&1 || ! strings -a "$BIN" | grep -F "$FLIGHT_PROFILE" >/dev/null; then
    printf 'Preflight failed: this Kodi binary does not contain the %s recorder profile. Rebuild from the current source before capture.\n' "$FLIGHT_PROFILE" >&2
    exit 2
  fi
fi
BUILD_PROVENANCE_PATH="$BIN.build-provenance.json"
SOURCE_PROVENANCE_PREFLIGHT=
SOURCE_PROVENANCE_PREFLIGHT_STATUS=SOURCE_UNVERIFIED
SOURCE_PROVENANCE_PREFLIGHT_ERRORS=BUILD_PROVENANCE_NOT_CHECKED
if [[ ${KODI_FLIGHT_DRY_RUN:-0} == 1 || ${KODI_FLIGHT_CAPTURE_ONLY:-0} == 1 ||
      ${KODI_FLIGHT_SKIP_BUILD:-0} == 1 ]]; then
  if [[ -f "$BUILD_PROVENANCE_PATH" ]]; then
    set +e
    SOURCE_PROVENANCE_PREFLIGHT=$(python3 "$SCRIPT_DIR/source_provenance.py" verify \
      --source "$SRC" --binary "$BIN" --sidecar "$BUILD_PROVENANCE_PATH" 2> "$BUILD_PROVENANCE_PATH.verify.stderr")
    SOURCE_PROVENANCE_PREFLIGHT_EXIT=$?
    set -e
    if (( SOURCE_PROVENANCE_PREFLIGHT_EXIT == 0 )); then
      SOURCE_PROVENANCE_PREFLIGHT_STATUS=VERIFIED
      SOURCE_PROVENANCE_PREFLIGHT_ERRORS=none
    else
      SOURCE_PROVENANCE_PREFLIGHT_ERRORS=$(python3 -c 'import json,sys; d=json.loads(sys.stdin.read()); print(",".join(d.get("verification_errors", [])) or "VERIFY_FAILED")' \
        <<<"$SOURCE_PROVENANCE_PREFLIGHT" 2>/dev/null || cat "$BUILD_PROVENANCE_PATH.verify.stderr")
      if [[ ("$FLIGHT_PROFILE" == VIDEO_QUALIFICATION || "$FLIGHT_PROFILE" == AV_STARTUP_QUALIFICATION) && "$NON_QUALIFICATION" != 1 ]]; then
        printf 'Preflight failed: executable/source provenance mismatch (%s). Rebuild from this exact source tree, or use KODI_FLIGHT_NON_QUALIFICATION=1 for a diagnostic-only capture.\n' \
          "$SOURCE_PROVENANCE_PREFLIGHT_ERRORS" >&2
        rm -f "$BUILD_PROVENANCE_PATH.verify.stderr"
        exit 2
      fi
    fi
    rm -f "$BUILD_PROVENANCE_PATH.verify.stderr"
  elif [[ "$FLIGHT_PROFILE" == VIDEO_QUALIFICATION || "$FLIGHT_PROFILE" == AV_STARTUP_QUALIFICATION ]]; then
    SOURCE_PROVENANCE_PREFLIGHT_ERRORS=BUILD_PROVENANCE_SIDECAR_MISSING
    if [[ "$NON_QUALIFICATION" != 1 ]]; then
      printf 'Preflight failed: executable has no build-time source provenance sidecar: %s. Rebuild for qualification, or set KODI_FLIGHT_NON_QUALIFICATION=1 for a diagnostic-only capture.\n' \
        "$BUILD_PROVENANCE_PATH" >&2
      exit 2
    fi
  fi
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
if [[ "$FLIGHT_PROFILE" == VIDEO_QUALIFICATION && "$requested_renderer" == gl &&
      "$NON_QUALIFICATION" != 1 ]]; then
  printf 'VIDEO_QUALIFICATION strict validation is not available for GL: the current GL path has no structured FQ operation, contributor/RPU, libplacebo-submit or qualified output-submission recorder producers. Use KODI_FLIGHT_NON_QUALIFICATION=1 to capture existing GL logs/events without claiming qualification.\n' >&2
  exit 2
fi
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
  if [[ ! -r "$SRC/CMakeLists.txt" || ! -r "$ANALYZER" ]]; then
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
  printf 'binary_sha256=%s\n' "$(sha256sum "$BIN" | awk '{print $1}')"
  if command -v readelf >/dev/null 2>&1; then
    printf 'binary_build_id=%s\n' "$(readelf -n "$BIN" 2>/dev/null | sed -n 's/.*Build ID: //p' | head -n 1)"
  fi
  printf 'profile_selector=KODI_VULKAN_FLIGHT_PROFILE\nprofile_environment_value=%s\n' \
    "${KODI_VULKAN_FLIGHT_PROFILE:-unset; default=FULL}"
  printf 'capture_mode=%s\nsource_provenance=%s\nsource_provenance_errors=%s\n' \
    "$([[ "$NON_QUALIFICATION" == 1 ]] && printf NON_QUALIFICATION_DIAGNOSTIC || printf STRICT)" \
    "$SOURCE_PROVENANCE_PREFLIGHT_STATUS" "$SOURCE_PROVENANCE_PREFLIGHT_ERRORS"
  printf 'recorder_capacity=%s\ntext_diagnostics=%s\n' \
    "$RECORDER_CAPACITY" "${DIAGNOSTIC_CATEGORIES:-disabled}"
  printf 'source_diff_sha256=%s\n' "$(git -C "$SRC" diff --binary HEAD | sha256sum | awk '{print $1}')"
  printf 'source_untracked_tar_sha256=%s\n' \
    "$(git -C "$SRC" ls-files -z --others --exclude-standard | \
       tar --create --file=- --directory="$SRC" --null --files-from=- | sha256sum | awk '{print $1}')"
  if [[ -n "$SOURCE_PROVENANCE_PREFLIGHT" ]]; then
    printf 'source_provenance=%s\n' "$SOURCE_PROVENANCE_PREFLIGHT_STATUS"
    printf 'build_embedded_identity=%s\n' \
      "$(python3 -c 'import json,sys; print(json.loads(sys.stdin.read()).get("embedded_build_identity",""))' <<<"$SOURCE_PROVENANCE_PREFLIGHT")"
  else
    printf 'source_provenance=SOURCE_UNVERIFIED\n'
  fi
  if [[ "$FLIGHT_PROFILE" == VIDEO_QUALIFICATION && "$requested_renderer" == gl ]]; then
    printf 'renderer_profile_support=DIAGNOSTIC_ONLY_GL_REQUIRED_FAMILIES_UNAVAILABLE\n'
    printf 'renderer_profile_limitation=FQ_AUTHORIZED_OPERATION,VIDEO_CONTRIBUTOR,LIBPLACEBO_SUBMISSION,VULKAN_PQ_OUTPUT_SUBMISSION\n'
  fi
  if [[ "$FLIGHT_PROFILE" == GUI_NAVIGATION ]]; then
    for family in GUI_ACTION_DISPATCH GUI_NAVIGATION_KEY_ACTION GUI_NAVIGATION_CONTENT \
      GUI_NAVIGATION_COMPOSITION GUI_NAVIGATION_GPU_SUBMIT GUI_NAVIGATION_GPU_COMPLETE \
      GUI_NAVIGATION_OUTPUT_SUBMIT GUI_NAVIGATION_OUTPUT_COMPLETE \
      GUI_NAVIGATION_WSI_PRESENT WAYLAND_PRESENTED_OR_DISCARDED; do
      printf 'event_family=%s enabled=yes\n' "$family"
    done
    printf 'event_budget_estimate=under_20000_records_for_100_navigation_watermarks_plus_40s_at_144Hz_feedback\n'
  elif [[ "$FLIGHT_PROFILE" == VIDEO_QUALIFICATION ]]; then
    while IFS= read -r family; do
      printf 'event_family=%s enabled=yes\n' "$family"
    done < <(python3 "$SCRIPT_DIR/qualification_contract.py" VIDEO_QUALIFICATION)
  elif [[ "$FLIGHT_PROFILE" == AV_STARTUP_QUALIFICATION ]]; then
    while IFS= read -r family; do
      printf 'event_family=%s enabled=yes\n' "$family"
    done < <(python3 "$SCRIPT_DIR/qualification_contract.py" AV_STARTUP_QUALIFICATION)
    printf 'event_budget_estimate=bounded_video_lineage_plus_packet_scoped_audio_and_state_transitions\n'
  elif [[ "$FLIGHT_PROFILE" == DATABASE_PERFORMANCE || "$FLIGHT_PROFILE" == MEMORY_PERFORMANCE ]]; then
    printf 'event_family=BOUNDED_PERFORMANCE_AGGREGATES enabled=yes capacity=1024\n'
    printf 'event_family=AGGREGATION_HEALTH enabled=yes overflow_and_saturation_must_be_zero\n'
    printf 'performance_scope=SQLite/Kodi database boundaries and object/texture lifecycle; no raw SQL or paths\n'
  fi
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
GPU_TELEMETRY_PID=
RECORDER_RUNTIME_DIR=
RECORDER_SIDECAR_ACTIVE=
METRICS_ACTIVE=
PERF_ACTIVE=
GPU_TELEMETRY_ACTIVE=
GPU_TELEMETRY_STATUS_ACTIVE=
GPU_TELEMETRY_ERROR_ACTIVE=
STORAGE_COPY_OK=1
RAW_ARCHIVE_CREATED=0
RECORDER_STORAGE_PREPARED=0
RECORDER_INITIALIZATION_FAILED=0
COLLECTOR_STAGE=OUTPUT_DIRECTORY_CREATED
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
  local telemetry_exit_status=0 telemetry_state=STOPPED telemetry_samples=0
  if [[ -n "${GPU_TELEMETRY_PID:-}" ]]; then
    kill -TERM "$GPU_TELEMETRY_PID" 2>/dev/null || true
    wait "$GPU_TELEMETRY_PID" 2>/dev/null || telemetry_exit_status=$?
    GPU_TELEMETRY_PID=
  fi
  if (( telemetry_exit_status != 0 && telemetry_exit_status != 143 )); then
    telemetry_state=FAILED
  fi
  if [[ -n "${GPU_TELEMETRY_ACTIVE:-}" && -f "$GPU_TELEMETRY_ACTIVE" ]]; then
    telemetry_samples=$(wc -l < "$GPU_TELEMETRY_ACTIVE")
  fi
  if [[ -n "${GPU_TELEMETRY_STATUS_ACTIVE:-}" ]]; then
    printf '{"provider":"sample-gpu.py","status":"%s","exit_status":%s,"sample_count":%s,"pci_identity":"BDF_VENDOR_DEVICE","sample_interval_ns":250000000,"process_sample_interval_ns":1000000000}\n' \
      "$telemetry_state" "$telemetry_exit_status" "$telemetry_samples" \
      > "$GPU_TELEMETRY_STATUS_ACTIVE"
  fi
}
copy_recorder_artifacts()
{
  if [[ -z "${RECORDER_RUNTIME_DIR:-}" ]]; then
    STORAGE_COPY_OK=1
    local sidecar_bytes=0
    [[ -f "$RECORDER_SIDECAR_ACTIVE" ]] && sidecar_bytes=$(stat -c %s "$RECORDER_SIDECAR_ACTIVE")
    local expected_bytes=$((80 + RECORDER_CAPACITY * 136))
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
    "$GPU_TELEMETRY_ACTIVE|$OUT/system/gpu-telemetry.jsonl" \
    "$GPU_TELEMETRY_STATUS_ACTIVE|$OUT/system/gpu-telemetry-status.json" \
    "$GPU_TELEMETRY_ERROR_ACTIVE|$OUT/system/gpu-telemetry-error.log" \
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
  expected_sidecar_bytes=$((80 + RECORDER_CAPACITY * 136))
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
    GPU_TELEMETRY_ACTIVE="$RECORDER_RUNTIME_DIR/gpu-telemetry.jsonl"
    GPU_TELEMETRY_STATUS_ACTIVE="$RECORDER_RUNTIME_DIR/gpu-telemetry-status.json"
    GPU_TELEMETRY_ERROR_ACTIVE="$RECORDER_RUNTIME_DIR/gpu-telemetry-error.log"
    PERF_ACTIVE="$RECORDER_RUNTIME_DIR/perf.data"
  else
    RECORDER_SIDECAR_ACTIVE="$OUT/kodi/vulkan-flight.jsonl.flightbin"
    METRICS_ACTIVE="$OUT/system/recorder-metrics.jsonl"
    GPU_TELEMETRY_ACTIVE="$OUT/system/gpu-telemetry.jsonl"
    GPU_TELEMETRY_STATUS_ACTIVE="$OUT/system/gpu-telemetry-status.json"
    GPU_TELEMETRY_ERROR_ACTIVE="$OUT/system/gpu-telemetry-error.log"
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
    printf 'gpu_telemetry_active_path=%s\n' "$GPU_TELEMETRY_ACTIVE"
    printf 'gpu_telemetry_interval_seconds=0.25\nprocess_sample_interval_seconds=1.0\n'
    printf 'capacity=%s\n' "$RECORDER_CAPACITY"
    printf 'jsonl_filesystem=%s\n' "$(stat -f -c %T "$OUT")"
    printf 'jsonl_mount=%s\n' "$(findmnt -n -o TARGET -T "$OUT" 2>/dev/null || printf unavailable)"
    printf 'sidecar_bytes=%s\n' "$((80 + RECORDER_CAPACITY * 136))"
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
  RECORDER_STORAGE_PREPARED=1
}
record_capture_stage()
{
  COLLECTOR_STAGE=$1
  printf 'stage=%s\nupdated_utc=%s\n' "$COLLECTOR_STAGE" "$(date -u --iso-8601=ns)" \
    > "$OUT/capture-stage.txt"
}
preserve_unexpected_exit()
{
  local exit_status=$1
  trap - EXIT
  if (( RAW_ARCHIVE_CREATED == 0 )); then
    stop_drm_snapshotter
    if [[ -n "${KODI_PID:-}" ]]; then
      kill -TERM "$KODI_PID" 2>/dev/null || true
      wait "$KODI_PID" 2>/dev/null || true
      KODI_PID=
    fi
    stop_capture_monitors
    if (( RECORDER_STORAGE_PREPARED == 1 )); then
      copy_recorder_artifacts || true
    fi
    if [[ ! -s "$OUT/capture-status.txt" ]]; then
      local outcome=FAILED_BEFORE_RUNTIME
      [[ -s "$OUT/kodi/launch-time.txt" ]] && outcome=FAILED_AFTER_LAUNCH
      {
        printf 'capture_status=%s\n' "$outcome"
        printf 'exit_status=%s\ncollector_stage=%s\n' "$exit_status" "$COLLECTOR_STAGE"
        printf 'capture_mode=%s\n' \
          "$([[ "$NON_QUALIFICATION" == 1 ]] && printf NON_QUALIFICATION_DIAGNOSTIC || printf STRICT)"
        printf 'qualification_status=NOT_ESTABLISHED\n'
        printf 'source_provenance=%s\nsource_provenance_errors=%s\n' \
          "$SOURCE_PROVENANCE_PREFLIGHT_STATUS" "$SOURCE_PROVENANCE_PREFLIGHT_ERRORS"
      } > "$OUT/capture-status.txt"
    fi
    printf 'stage=%s\nexit_status=%s\n' "$COLLECTOR_STAGE" "$exit_status" \
      > "$OUT/collector-exit.txt"
    if [[ -s "$OUT/kodi/launch-epoch-ns.txt" ]]; then
      local profile_data=${KODI_DATA:-"$HOME/.kodi"}
      local profile_log="$profile_data/temp/kodi.log"
      if [[ -f "$profile_log" ]] && python3 - "$profile_log" \
         "$(cat "$OUT/kodi/launch-epoch-ns.txt")" <<'PY'
import os,sys
try:
    current=os.stat(sys.argv[1]).st_mtime_ns >= int(sys.argv[2])
except (OSError,ValueError):
    current=False
raise SystemExit(0 if current else 1)
PY
      then
        cp "$profile_log" "$OUT/kodi/kodi.log" || true
        printf 'CURRENT_RUN copied=%s\n' "$profile_log" > "$OUT/kodi/kodi-log-status.txt"
      else
        printf 'STALE_OR_MISSING_PROFILE_LOG excluded=%s\n' "$profile_log" \
          > "$OUT/kodi/kodi-log-status.txt"
      fi
    fi
    if tar --zstd -cf "$ARCHIVE" -C "$(dirname "$OUT")" "$(basename "$OUT")"; then
      RAW_ARCHIVE_CREATED=1
      printf 'Partial flight evidence preserved at %s\n' "$ARCHIVE" >&2
    else
      printf 'Could not package partial evidence; files remain at %s\n' "$OUT" >&2
    fi
    cleanup_recorder_tmpfs
  fi
}
trap 'preserve_unexpected_exit "$?"' EXIT
record_capture_stage INITIAL_SNAPSHOTS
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
printf 'capture_mode=%s\n' \
  "$([[ "$NON_QUALIFICATION" == 1 ]] && printf NON_QUALIFICATION_DIAGNOSTIC || printf STRICT)" \
  >> "$OUT/kodi/video-diagnostic-config.txt"
printf 'renderer=%s\n' "$requested_renderer" >> "$OUT/kodi/video-diagnostic-config.txt"
printf 'scenario=%s\n' "$SCENARIO" >> "$OUT/kodi/video-diagnostic-config.txt"
uname -a > "$OUT/system/uname.txt"
cat /etc/fedora-release > "$OUT/system/fedora-release.txt" 2>&1 || true
env | sort | rg '^(WAYLAND|XDG_SESSION|DISPLAY|VK_|AMD|DRI|KODI_)' > "$OUT/system/runtime-env.txt" || true
loginctl show-session "${XDG_SESSION_ID:-}" -a > "$OUT/system/login-session.txt" 2>&1 || true
wayland-info > "$OUT/system/wayland-info.txt" 2>&1 || true
kscreen-doctor -o > "$OUT/system/kscreen-output.txt" 2>&1 || true
vulkaninfo --summary > "$OUT/system/vulkan-summary.txt" 2>&1 || true
pw-cli info 0 > "$OUT/system/pipewire-info.txt" 2>&1 || true
record_capture_stage SYSTEM_SNAPSHOT_COMPLETE

if [[ "$CAPTURE_ONLY" == 1 ]]; then
  BUILD_STATUS=0
  printf 'SKIPPED (capture-only mode; no Kodi or helper compilation requested)\n' \
    > "$OUT/build/build.log"
elif [[ ${KODI_FLIGHT_SKIP_BUILD:-0} == 1 ]]; then
  record_capture_stage EXISTING_BINARY_SELECTED
  if [[ ! -x "$BIN" ]]; then
    printf 'Requested existing binary is not executable: %s\n' "$BIN" >&2
    exit 2
  fi
  printf 'Using existing binary without rebuilding: %s\n' "$BIN"
  BUILD_STATUS=0
  printf 'SKIPPED (KODI_FLIGHT_SKIP_BUILD=1; existing executable verified)\n' \
    > "$OUT/build/build.log"
else
  record_capture_stage BUILD_STARTED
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
    if [[ "${KODI_BIN_EXPLICIT:-}" == x && "$(readlink -m "$BIN")" != "$(readlink -m "$DEFAULT_BIN")" ]]; then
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
  record_capture_stage BUILD_FAILED
  printf 'Build failed; no application was launched. See %s\n' "$OUT/build/build.log" >&2
  exit "$BUILD_STATUS"
fi
record_capture_stage BUILD_COMPLETE
sha256sum "$BIN" > "$OUT/binary-sha256.txt"
BIN_SHA256=$(awk '{print $1}' "$OUT/binary-sha256.txt")
if [[ -n ${KODI_FLIGHT_EXPECTED_BINARY_SHA256:-} &&
      "$BIN_SHA256" != "$KODI_FLIGHT_EXPECTED_BINARY_SHA256" ]]; then
  printf 'Executable SHA-256 mismatch: expected=%s observed=%s path=%s\n' \
    "$KODI_FLIGHT_EXPECTED_BINARY_SHA256" "$BIN_SHA256" "$BIN" >&2
  exit 2
fi
printf 'sha256=%s\npath=%s\n' "$BIN_SHA256" "$BIN" > "$OUT/binary-identity.txt"
printf 'launched_path=%s\nresolved_path=%s\n' "$BIN" "$(readlink -f "$BIN")" \
  >> "$OUT/binary-identity.txt"
if command -v readelf >/dev/null 2>&1; then
  BUILD_ID=$(readelf -n "$BIN" 2>/dev/null | sed -n 's/.*Build ID: //p' | head -n 1 || true)
  printf 'build_id=%s\n' "${BUILD_ID:-unavailable}" >> "$OUT/binary-identity.txt"
fi
if [[ -f "$BUILD_PROVENANCE_PATH" ]]; then
  cp "$BUILD_PROVENANCE_PATH" "$OUT/build/binary-build-provenance.json"
  set +e
  python3 "$SCRIPT_DIR/source_provenance.py" verify --source "$SRC" --binary "$BIN" \
    --sidecar "$BUILD_PROVENANCE_PATH" > "$OUT/build/source-provenance-verification.json"
  PROVENANCE_STATUS=$?
  set -e
  if (( PROVENANCE_STATUS == 0 )); then
    SOURCE_PROVENANCE_PREFLIGHT_STATUS=VERIFIED
    SOURCE_PROVENANCE_PREFLIGHT_ERRORS=none
    printf 'source_provenance=VERIFIED\n' >> "$OUT/binary-identity.txt"
  else
    SOURCE_PROVENANCE_PREFLIGHT_STATUS=SOURCE_UNVERIFIED
    SOURCE_PROVENANCE_PREFLIGHT_ERRORS=$(python3 -c 'import json,sys; d=json.load(open(sys.argv[1])); print(",".join(d.get("verification_errors", [])) or "VERIFY_FAILED")' \
      "$OUT/build/source-provenance-verification.json" 2>/dev/null || printf VERIFY_FAILED)
    printf 'source_provenance=SOURCE_UNVERIFIED\n' >> "$OUT/binary-identity.txt"
    if [[ ("$FLIGHT_PROFILE" == VIDEO_QUALIFICATION || "$FLIGHT_PROFILE" == AV_STARTUP_QUALIFICATION) && "$NON_QUALIFICATION" != 1 ]]; then
      printf 'Qualification capture refused: binary/source provenance mismatch (%s).\n' \
        "$SOURCE_PROVENANCE_PREFLIGHT_ERRORS" >&2
      exit 2
    fi
  fi
else
  SOURCE_PROVENANCE_PREFLIGHT_STATUS=SOURCE_UNVERIFIED
  SOURCE_PROVENANCE_PREFLIGHT_ERRORS=BUILD_PROVENANCE_SIDECAR_MISSING
  printf 'source_provenance=SOURCE_UNVERIFIED\n' >> "$OUT/binary-identity.txt"
  if [[ ("$FLIGHT_PROFILE" == VIDEO_QUALIFICATION || "$FLIGHT_PROFILE" == AV_STARTUP_QUALIFICATION) && "$NON_QUALIFICATION" != 1 ]]; then
    printf 'Qualification capture refused: no build-time binary provenance sidecar (%s).\n' \
      "$BUILD_PROVENANCE_PATH" >&2
    exit 2
  fi
fi
record_capture_stage BINARY_AND_SOURCE_IDENTITY_RECORDED
ldd "$BIN" > "$OUT/system/binary-libraries.txt" 2>&1 || true
pkg-config --modversion libplacebo libavcodec libavutil > "$OUT/system/media-library-versions.txt" 2>&1 || true

printf '\nThe package is prepared. Review the build and source identity above.\n'
printf 'Press y then Enter to launch; any other answer stops before Kodi starts: '
read -r answer
if [[ "$answer" != y && "$answer" != Y ]]; then
  record_capture_stage OPERATOR_DECLINED_LAUNCH
  printf 'capture_status=NOT_LAUNCHED\nreason=OPERATOR_DECLINED\ncollector_stage=%s\n' \
    "$COLLECTOR_STAGE" > "$OUT/capture-status.txt"
  tar --zstd -cf "$ARCHIVE" -C "$(dirname "$OUT")" "$(basename "$OUT")"
  RAW_ARCHIVE_CREATED=1
  printf 'Launch skipped. Partial evidence preserved at %s\n' "$ARCHIVE"
  exit 0
fi

record_capture_stage RECORDER_STORAGE_PREPARATION
if ! prepare_recorder_storage; then
  exit 2
fi
export KODI_VULKAN_FLIGHT_RECORDER="$OUT/kodi/vulkan-flight.jsonl"
export KODI_VULKAN_FLIGHT_PROFILE="$FLIGHT_PROFILE"
if [[ "${KODI_PYTHON_FLIGHT:-0}" == 1 ]]; then
  export KODI_PYTHON_FLIGHT_PATH="$OUT/kodi/python-flight.bin"
fi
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
  printf 'capture_mode=%s\n' \
    "$([[ "$NON_QUALIFICATION" == 1 ]] && printf NON_QUALIFICATION_DIAGNOSTIC || printf STRICT)"
  printf 'requested_renderer=%s\nrequested_windowing=%s\n' \
    "$requested_renderer" "${requested_windowing:-auto}"
  printf 'profile_selector=KODI_VULKAN_FLIGHT_PROFILE\n'
  if [[ "$FLIGHT_PROFILE" == GUI_NAVIGATION ]]; then
    printf 'required_event_families=GUI_ACTION_DISPATCH,GUI_NAVIGATION_KEY_ACTION,GUI_NAVIGATION_CONTENT,GUI_NAVIGATION_COMPOSITION,GUI_NAVIGATION_GPU_SUBMIT,GUI_NAVIGATION_GPU_COMPLETE,GUI_NAVIGATION_OUTPUT_SUBMIT,GUI_NAVIGATION_OUTPUT_COMPLETE,GUI_NAVIGATION_WSI_PRESENT,WAYLAND_PRESENTED_OR_DISCARDED\n'
  fi
  if [[ "$FLIGHT_PROFILE" == VIDEO_QUALIFICATION ]]; then
    printf 'required_event_families=%s;all REJECT/REVOKE retained\n' \
      "$(python3 "$SCRIPT_DIR/qualification_contract.py" VIDEO_QUALIFICATION --manifest | paste -sd, -)"
  fi
  if [[ "$FLIGHT_PROFILE" == AV_STARTUP_QUALIFICATION ]]; then
    printf 'required_event_families=%s\n' \
      "$(python3 "$SCRIPT_DIR/qualification_contract.py" AV_STARTUP_QUALIFICATION --manifest)"
  fi
  if [[ "$FLIGHT_PROFILE" == DATABASE_PERFORMANCE || "$FLIGHT_PROFILE" == MEMORY_PERFORMANCE ]]; then
    printf 'required_event_families=profile-specific aggregate rows, one aggregation-health row, zero overflow/saturation\n'
    printf 'aggregate_capacity=1024\nraw_sql_paths_and_labels=not_recorded\n'
  fi
  printf 'profile_data_root=%s\n' "${KODI_DATA:-$HOME/.kodi}"
  printf 'recording_window=KODI_PROCESS_LIFETIME\n'
  printf 'recording_activation=recorder_init_before_first_event;profile_filter_before_reservation\n'
  printf 'text_diagnostics=%s\n' "${DIAGNOSTIC_CATEGORIES:-disabled}"
  printf 'source_provenance_status=%s\nsource_provenance_errors=%s\n' \
    "$SOURCE_PROVENANCE_PREFLIGHT_STATUS" "$SOURCE_PROVENANCE_PREFLIGHT_ERRORS"
  if [[ "$NON_QUALIFICATION" == 1 ]]; then
    printf 'qualification_claim=DISABLED_BY_OPERATOR_NON_QUALIFICATION_MODE\n'
  fi
  if [[ "$requested_renderer" == gl && "$FLIGHT_PROFILE" == VIDEO_QUALIFICATION ]]; then
    printf 'backend_evidence_limit=GL_HAS_NO_STRUCTURED_FQ_CONTRIBUTOR_LIBPLACEBO_SUBMIT_OR_VULKAN_OUTPUT_FAMILIES\n'
    printf 'backend_log_evidence=enable --diagnostics=video,color,ownership,output,presentation\n'
  fi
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
record_capture_stage KODI_LAUNCHING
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
python3 "$SCRIPT_DIR/sample-gpu.py" --interval 0.25 \
  > "$GPU_TELEMETRY_ACTIVE" 2> "$GPU_TELEMETRY_ERROR_ACTIVE" &
GPU_TELEMETRY_PID=$!
printf '{"provider":"sample-gpu.py","status":"STARTED","pci_identity":"BDF_VENDOR_DEVICE","sample_interval_ns":250000000,"process_sample_interval_ns":1000000000}\n' \
  > "$GPU_TELEMETRY_STATUS_ACTIVE"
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
record_capture_stage KODI_EXITED
if [[ "${KODI_PYTHON_FLIGHT:-0}" == 1 ]]; then
  python3 "$SCRIPT_DIR/python_flight_analyze.py" "$OUT/kodi/python-flight.bin" \
    --output "$OUT/kodi/python-flight-analysis" --trim \
    > "$OUT/kodi/python-flight-analysis.log" 2>&1 || true
fi
stop_drm_snapshotter
stop_capture_monitors
copy_recorder_artifacts
trap - INT TERM HUP
printf '%s\n' "$KODI_STATUS" > "$OUT/kodi/exit-status.txt"
date --iso-8601=ns > "$OUT/kodi/exit-time.txt"
if [[ ! -s "$OUT/kodi/vulkan-flight.jsonl" ||
      ! -s "$OUT/kodi/vulkan-flight.jsonl.flightbin" ]]; then
  RECORDER_INITIALIZATION_STATUS=FAILED
  RECORDER_INITIALIZATION_FAILED=1
  printf 'recorder_initialization=FAILED\nmissing_jsonl=%s\nmissing_sidecar=%s\n' \
    "$([[ -s "$OUT/kodi/vulkan-flight.jsonl" ]] && printf no || printf yes)" \
    "$([[ -s "$OUT/kodi/vulkan-flight.jsonl.flightbin" ]] && printf no || printf yes)" \
    > "$OUT/kodi/recorder-initialization-status.txt"
  printf 'capture_qualification=FAILED reason=RECORDER_INITIALIZATION_FAILED; missing JSONL or required sidecar\n' \
    > "$OUT/kodi/recorder-integrity.txt"
  STARTUP_EVIDENCE_STATUS=1
else
  RECORDER_INITIALIZATION_STATUS=INITIALIZED
  printf 'recorder_initialization=INITIALIZED\n' \
    > "$OUT/kodi/recorder-initialization-status.txt"
fi
GUI_NAVIGATION_PERFORMED=${KODI_FLIGHT_GUI_NAVIGATION_PERFORMED:-}
if [[ "$FLIGHT_PROFILE" == GUI_NAVIGATION && -z "$GUI_NAVIGATION_PERFORMED" ]]; then
  if [[ -t 0 ]]; then
    read -r -p 'Did you perform Home-menu navigation during this capture? [y/N] ' answer || true
    case "${answer:-}" in y|Y|yes|YES) GUI_NAVIGATION_PERFORMED=1 ;; *) GUI_NAVIGATION_PERFORMED=0 ;; esac
  else
    GUI_NAVIGATION_PERFORMED=unknown
  fi
fi
printf 'profile=%s\noperator_performed_home_navigation=%s\n' \
  "$FLIGHT_PROFILE" "${GUI_NAVIGATION_PERFORMED:-not_applicable}" \
  > "$OUT/kodi/gui-navigation-observation.txt"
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
  rg -n -i 'Starting Kodi \(|RENDERER-SELECTION .*(result=ACTIVE|selected=.*result=ACCEPTED)|VIDEO-DECODE .*(formatSelected|selected)=|GUI-OUTPUT .*resolved=|WAYLAND-VULKAN render-system active|AV_PIX_FMT_(VULKAN|.*)' \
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
STARTUP_EVIDENCE_STATUS=0
if (( RECORDER_INITIALIZATION_FAILED == 1 )); then
  STARTUP_EVIDENCE_STATUS=1
  printf 'recorder_initialization=FAILED\n' >> "$OUT/capture-status.txt"
fi
if (( KODI_STATUS != 0 )); then
  printf 'capture_qualification=FAILED reason=KODI_EXIT_STATUS_%s\n' "$KODI_STATUS" \
    > "$OUT/kodi/recorder-integrity.txt"
  STARTUP_EVIDENCE_STATUS=1
elif [[ ! -s "$OUT/kodi/kodi.log" ]] ||
   ! rg -q 'Starting Kodi \(' "$OUT/kodi/runtime-selection-evidence.txt" ||
   ! PYTHONPATH="$SCRIPT_DIR${PYTHONPATH:+:$PYTHONPATH}" python3 -c '
import sys
from pathlib import Path
from qualification_contract import renderer_selection_present, decoder_selection_present
text = Path(sys.argv[1]).read_text(errors="replace")
raise SystemExit(0 if renderer_selection_present(text, sys.argv[2]) and
                 decoder_selection_present(text) else 1)
' "$OUT/kodi/runtime-selection-evidence.txt" "$requested_renderer" ||
   ! rg -q 'GUI-OUTPUT .*result=ACCEPTED' "$OUT/kodi/runtime-selection-evidence.txt"; then
  printf 'Flight lacks current-run Kodi startup and renderer/decode/GUI selection evidence.\n' >&2
  printf 'capture_qualification=FAILED reason=STARTUP_SELECTION_EVIDENCE\n' \
    > "$OUT/kodi/recorder-integrity.txt"
  STARTUP_EVIDENCE_STATUS=1
fi
RECORDER_INTEGRITY_STATUS=1
if (( STARTUP_EVIDENCE_STATUS == 0 )); then
set +e
PYTHONPATH="$SCRIPT_DIR${PYTHONPATH:+:$PYTHONPATH}" python3 - "$OUT/kodi/vulkan-flight.jsonl" "$OUT/kodi/vulkan-flight.jsonl.flightbin" \
  "$OUT/kodi/recorder-copy-status.txt" "$FLIGHT_PROFILE" \
  "${GUI_NAVIGATION_PERFORMED:-not_applicable}" \
  "$OUT/build/binary-build-provenance.json" \
  "$OUT/build/source-provenance-verification.json" "$NON_QUALIFICATION" \
  > "$OUT/kodi/recorder-integrity.txt" <<'PY'
import json, os, struct, sys
from qualification_contract import (AV_FAMILIES, AV_REQUIRED_FAMILIES,
                                    AV_REQUIRED_WHEN_EXERCISED, VIDEO_FAMILIES,
                                    barrier_status, missing_families,
                                    sidecar_copy_is_complete)
trace_path, sidecar_path, copy_status_path, requested_profile, navigation_performed = sys.argv[1:6]
provenance_path, provenance_verification_path = sys.argv[6:8]
non_qualification = len(sys.argv) > 8 and sys.argv[8] == "1"
families = {
    "GUI_ACTION_DISPATCH": (21, 12, 23),
    "GUI_NAVIGATION_KEY_ACTION": (21, 12, 42),
    "GUI_NAVIGATION_CONTENT": (21, 12, 43),
    "GUI_NAVIGATION_COMPOSITION": (13, 12, 44),
    "GUI_NAVIGATION_GPU_SUBMIT": (13, 3, 45),
    "GUI_NAVIGATION_GPU_COMPLETE": (13, 4, 46),
    "GUI_NAVIGATION_OUTPUT_SUBMIT": (5, 3, 47),
    "GUI_NAVIGATION_OUTPUT_COMPLETE": (5, 4, 48),
    "GUI_NAVIGATION_WSI_PRESENT": (6, None, 49),
    "WAYLAND_PRESENTED_OR_DISCARDED": (6, None, 0),
}
video_families = VIDEO_FAMILIES
av_families = AV_REQUIRED_FAMILIES
performance_aggregates = 0
performance_health = []
try:
    barrier_seen = False
    barrier_admission = False
    with open(trace_path, encoding="utf-8") as stream:
        header = json.loads(next(stream))
        rows = 0
        video_events = 0
        counts = {name: 0 for name in families}
        video_counts = {name: 0 for name in video_families}
        av_counts = {name: 0 for name in av_families}
        performance_aggregates = 0
        performance_health = []
        for line in stream:
            if not line.strip():
                continue
            event = json.loads(line)
            rows += 1
            if event.get("component") == 8 and event.get("reason") == 610:
                barrier_seen = True
                barrier_admission |= event.get("event") == 1
            video_events += event.get("component") in (10, 15)
            for name, (component, event_id, reason) in families.items():
                if (event.get("component") == component and event.get("reason") == reason and
                    (event_id is None or event.get("event") == event_id) and
                    (name != "WAYLAND_PRESENTED_OR_DISCARDED" or
                     event.get("event") in (4, 5))):
                    counts[name] += 1
            for name, predicate in video_families.items():
                video_counts[name] += bool(predicate(event))
            for name, predicate in av_families.items():
                av_counts[name] += bool(predicate(event))
            if requested_profile in ("DATABASE_PERFORMANCE", "MEMORY_PERFORMANCE"):
                perf_component = 29 if requested_profile == "DATABASE_PERFORMANCE" else 30
                if event.get("component") == perf_component and event.get("event") == 12:
                    if event.get("reason") == 65535:
                        performance_health.append(event)
                    elif event.get("reason") in (range(1, 6) if perf_component == 29 else range(1, 7)):
                        performance_aggregates += 1
except (OSError, StopIteration, json.JSONDecodeError):
    print("capture_qualification=FAILED reason=TRACE_MISSING_OR_MALFORMED")
    raise SystemExit(1)
reasons=[]
if header.get("schema") != 4 or header.get("profile_valid") is not True:
    reasons.append("HEADER_SCHEMA_OR_PROFILE")
if header.get("profile") != requested_profile:
    reasons.append("REQUESTED_PROFILE_MISMATCH")
if not all(type(header.get(key)) is int for key in
           ("capacity", "recorded", "attempted", "selected", "overwritten", "write_failures", "filtered", "highest_occupancy", "dropped")):
    reasons.append("COUNTERS_MISSING_OR_INVALID")
else:
    if header["recorded"] != rows:
        reasons.append("ROW_COUNT_MISMATCH")
    for key in ("overwritten", "write_failures", "dropped"):
        if header[key] != 0:
            reasons.append(key.upper())
    if header["attempted"] != header["selected"] + header["filtered"]:
        reasons.append("ATTEMPTED_SELECTED_FILTERED_MISMATCH")
    if header["selected"] != header["recorded"] + header["overwritten"] + header["dropped"]:
        reasons.append("SELECTED_RECORDED_OVERWRITTEN_DROPPED_MISMATCH")
if video_events == 0 and not non_qualification and requested_profile not in (
        "DATABASE_PERFORMANCE", "MEMORY_PERFORMANCE"):
    reasons.append("NO_VIDEO_PATH_EVENTS")
try:
    with open(sidecar_path, "rb") as sidecar:
        data=sidecar.read(80)
    magic, version, record_bytes, capacity, session, selected, overwritten, failures, filtered, highest_occupancy, profile_code, valid = \
        struct.unpack("<8sIIQQQQQQQII", data)
    attempted = selected + filtered
    sidecar_bytes=os.path.getsize(sidecar_path)
    profile_codes={"FULL":0,"CLOCK_CADENCE":1,"VULKAN_PRESENTATION":2,
                   "SHUTDOWN_OWNERSHIP":3,"SLOT_ADMISSION":4,"OWNER_PROGRESS":5,
                   "RENDERER_COMPARISON":6,"GUI_NAVIGATION":7,"VIDEO_QUALIFICATION":8,
                   "AV_STARTUP_QUALIFICATION":9,"GUI_CAUSALITY":10,
                   "APPLICATION_LATENCY":11,"DATABASE_PERFORMANCE":12,
                   "MEMORY_PERFORMANCE":13}
    if magic != b"KODIFLT1" or version != 4 or record_bytes != 136 or \
       sidecar_bytes != 80 + capacity * record_bytes or capacity != header.get("capacity"):
        reasons.append("SIDECAR_LAYOUT_OR_CAPACITY")
    if valid != 1:
        reasons.append("SIDECAR_PROFILE_INVALID")
    if session != header.get("session"):
        reasons.append("SIDECAR_SESSION_MISMATCH")
    if profile_code != profile_codes.get(header.get("profile")):
        reasons.append("SIDECAR_PROFILE_MISMATCH")
    if (failures != 0 or overwritten != header.get("overwritten") or
        attempted != header.get("attempted") or selected != header.get("selected") or
        filtered != header.get("filtered") or highest_occupancy != header.get("highest_occupancy")):
        reasons.append("SIDECAR_COUNTER_MISMATCH")
except (OSError, struct.error):
    reasons.append("SIDECAR_MISSING_OR_MALFORMED")
try:
    copy_status=open(copy_status_path, encoding="utf-8").read()
    if not sidecar_copy_is_complete(copy_status):
        reasons.append("SIDECAR_COPY_INCOMPLETE")
except OSError:
    reasons.append("SIDECAR_COPY_STATUS_MISSING")
if requested_profile == "GUI_NAVIGATION":
    if navigation_performed == "1":
        missing = [name for name, count in counts.items() if count == 0]
        if missing:
            reasons.append("GUI_NAVIGATION_FAMILIES_MISSING:" + ",".join(missing))
    elif navigation_performed == "unknown":
        reasons.append("GUI_NAVIGATION_OPERATOR_OBSERVATION_MISSING")
    elif navigation_performed != "0":
        reasons.append("GUI_NAVIGATION_NOT_RECORDED_AS_EXERCISED")
        print("gui_navigation_qualification=NOT_EXERCISED")
    else:
        print("gui_navigation_qualification=NOT_EXERCISED")
    for name, count in counts.items():
        print(f"gui_navigation_family={name} count={count}")
if requested_profile == "VIDEO_QUALIFICATION":
    missing = [name for name, count in video_counts.items() if count == 0]
    if missing and not non_qualification:
        reasons.append("VIDEO_QUALIFICATION_FAMILIES_MISSING:" + ",".join(missing))
    elif missing:
        print("diagnostic_only_family_gap=" + ",".join(missing))
    for name, count in video_counts.items():
        print(f"video_qualification_family={name} count={count}")
if requested_profile == "AV_STARTUP_QUALIFICATION":
    missing = [name for name in video_families if video_counts[name] == 0]
    required_av = [name for name in AV_FAMILIES if name not in AV_REQUIRED_WHEN_EXERCISED]
    missing += [name for name in required_av
                if av_counts[name] == 0]
    if missing and not non_qualification:
        reasons.append("AV_STARTUP_FAMILIES_MISSING:" + ",".join(missing))
    elif missing:
        print("diagnostic_only_family_gap=" + ",".join(missing))
    try:
        build_provenance = json.load(open(provenance_path, encoding="utf-8"))
        provenance_verification = json.load(open(provenance_verification_path, encoding="utf-8"))
    except (OSError, json.JSONDecodeError):
        build_provenance = {}
        provenance_verification = {}
    barrier_state = barrier_status(
        ({"component": 8, "reason": 610} for _ in range(1 if barrier_seen else 0)),
        bool(build_provenance.get("barrier_instrumentation_available")) and
        provenance_verification.get("source_verified") is True)
    if barrier_state == "SOURCE_UNVERIFIED" and not non_qualification:
        reasons.append("AUDIO_SYNC_BARRIER_SOURCE_UNVERIFIED")
    elif barrier_state == "EXERCISED":
        if not barrier_admission:
            reasons.append("AUDIO_SYNC_BARRIER_ADMISSION_MISSING")
        print(f"av_startup_family=AUDIO_SYNC_BARRIER status=EXERCISED count={av_counts['AUDIO_SYNC_BARRIER']}")
    else:
        print("av_startup_family=AUDIO_SYNC_BARRIER status=NOT_EXERCISED count=0")
    for name, count in av_counts.items():
        print(f"av_startup_family={name} count={count}")
if requested_profile in ("DATABASE_PERFORMANCE", "MEMORY_PERFORMANCE"):
    health = performance_health[0] if len(performance_health) == 1 else {}
    facts = health.get("facts", [])
    performance_complete = (
        health.get("result") == 0 and len(facts) == 12 and facts[0] == performance_aggregates and
        facts[1] == 0 and facts[2] == 0 and facts[3] == 1024 and performance_aggregates > 0)
    if not performance_complete:
        reasons.append("PERFORMANCE_AGGREGATION_INCOMPLETE")
    print(f"performance_aggregate_rows={performance_aggregates} "
          f"health_records={len(performance_health)} "
          f"status={'COMPLETE' if performance_complete else 'INCOMPLETE'}")
print(f"schema={header.get('schema')} capacity={header.get('capacity')} attempted={header.get('attempted')} selected={header.get('selected')} recorded={header.get('recorded')} rows={rows} filtered={header.get('filtered')} overwritten={header.get('overwritten')} write_failures={header.get('write_failures')} dropped={header.get('dropped')} highest_occupancy={header.get('highest_occupancy')} video_path_events={video_events}")
if reasons:
    print("capture_qualification=FAILED reasons=" + ",".join(reasons))
    raise SystemExit(1)
if non_qualification:
    print("capture_qualification=NOT_QUALIFIED_DIAGNOSTIC_ONLY")
    print("diagnostic_capture_integrity=VALID; renderer-family completeness and source qualification are not claimed")
elif requested_profile == "AV_STARTUP_QUALIFICATION":
    print("capture_qualification=RECORDER_INTEGRITY_AND_AV_STARTUP_TRACE_VALID")
elif requested_profile in ("DATABASE_PERFORMANCE", "MEMORY_PERFORMANCE"):
    print("capture_qualification=PERFORMANCE_TRACE_INTEGRITY_VALID; playback qualification is not claimed")
else:
    print("capture_qualification=RECORDER_INTEGRITY_AND_VIDEO_TRACE_VALID")
PY
RECORDER_INTEGRITY_STATUS=$?
set -e
if (( RECORDER_INTEGRITY_STATUS != 0 )); then
  printf 'Recorder integrity or required %s evidence failed; preserving capture as invalid. See %s/kodi/recorder-integrity.txt.\n' "$FLIGHT_PROFILE" "$OUT" >&2
fi
cat "$OUT/kodi/recorder-integrity.txt"
fi
[[ -s "$OUT/build/source-provenance-verification.json" ]] || \
  printf '{"source_verified":false,"verification_errors":["BUILD_PROVENANCE_SIDECAR_MISSING"]}\n' \
    > "$OUT/build/source-provenance-verification.json"
[[ -s "$OUT/build/binary-build-provenance.json" ]] || \
  printf '{"provenance_available":false,"reason":"BUILD_PROVENANCE_SIDECAR_MISSING"}\n' \
    > "$OUT/build/binary-build-provenance.json"
set +e
PYTHONPATH="$SCRIPT_DIR${PYTHONPATH:+:$PYTHONPATH}" python3 \
  "$SCRIPT_DIR/write_qualification_summary.py" \
  --trace "$OUT/kodi/vulkan-flight.jsonl" \
  --sidecar "$OUT/kodi/vulkan-flight.jsonl.flightbin" \
  --binary-identity "$OUT/binary-identity.txt" \
  --build-provenance "$OUT/build/binary-build-provenance.json" \
  --source-verification "$OUT/build/source-provenance-verification.json" \
  --integrity "$OUT/kodi/recorder-integrity.txt" \
  --kodi-log "$OUT/kodi/kodi.log" \
  --capture-status "$OUT/capture-status.txt" \
  --output "$OUT/qualification-summary.json" \
  --profile "$FLIGHT_PROFILE" --kodi-exit-status "$KODI_STATUS" \
  --capture-mode "$([[ "$NON_QUALIFICATION" == 1 ]] && printf diagnostic-only || printf strict)" \
  --renderer "$requested_renderer" \
  > "$OUT/kodi/qualification-summary.log"
SUMMARY_STATUS=$?
set -e
cat "$OUT/kodi/qualification-summary.log"
if (( STARTUP_EVIDENCE_STATUS == 0 && RECORDER_INTEGRITY_STATUS == 0 &&
      SUMMARY_STATUS == 0 )); then
  printf 'capture_evidence=%s\nphysical_playback=NOT_ASSESSED\n' \
    "$([[ "$FLIGHT_PROFILE" == AV_STARTUP_QUALIFICATION ]] && printf STARTUP_AV_AND_VIDEO_TRACE_PRESENT || printf STARTUP_AND_VIDEO_TRACE_PRESENT)" \
    > "$OUT/qualification.txt"
fi
# Replace the initial recovery archive atomically with a package containing final validity.
FINAL_ARCHIVE="$ARCHIVE.partial"
tar --zstd -cf "$FINAL_ARCHIVE" -C "$(dirname "$OUT")" "$(basename "$OUT")"
mv -f "$FINAL_ARCHIVE" "$ARCHIVE"
ARCHIVE_VALIDATION_STATUS=0
if [[ "$FLIGHT_PROFILE" == VIDEO_QUALIFICATION || "$FLIGHT_PROFILE" == AV_STARTUP_QUALIFICATION || "$FLIGHT_PROFILE" == DATABASE_PERFORMANCE || "$FLIGHT_PROFILE" == MEMORY_PERFORMANCE ]]; then
  set +e
  python3 "$SCRIPT_DIR/validate_capture.py" "$ARCHIVE" \
    --expected-sha "$BIN_SHA256" --expected-head "$(cat "$OUT/source-head.txt")" \
    --capture-mode "$([[ "$NON_QUALIFICATION" == 1 ]] && printf diagnostic-only || printf strict)" \
    > "$OUT/archive-validation.txt" 2>&1
  ARCHIVE_VALIDATION_STATUS=$?
  set -e
  if (( ARCHIVE_VALIDATION_STATUS != 0 )); then
    if [[ "$NON_QUALIFICATION" == 1 ]]; then
      sed -i 's/diagnostic_status=VALID_DIAGNOSTIC_CAPTURE/diagnostic_status=INCOMPLETE_DIAGNOSTIC_CAPTURE/' \
        "$OUT/capture-status.txt"
      printf 'archive_validation=FAILED_DIAGNOSTIC_INTEGRITY\n' >> "$OUT/capture-status.txt"
    else
      sed -i 's/qualification_status=VALID_FOR_QUALIFICATION/qualification_status=INVALID_FOR_QUALIFICATION/' \
        "$OUT/capture-status.txt"
      printf 'archive_validation=FAILED\n' >> "$OUT/capture-status.txt"
    fi
    python3 - "$OUT/qualification-summary.json" "$OUT/archive-validation.txt" <<'PY'
import json,sys
summary_path, errors_path = sys.argv[1:]
try:
    with open(summary_path, encoding="utf-8") as stream:
        summary = json.load(stream)
except (OSError, json.JSONDecodeError):
    summary = {"schema": 2}
    if summary.get("capture_mode") == "NON_QUALIFICATION_DIAGNOSTIC":
        summary["qualification_status"] = "NOT_QUALIFIED_DIAGNOSTIC"
        summary["diagnostic_status"] = "INCOMPLETE_DIAGNOSTIC_CAPTURE"
    else:
        summary["qualification_status"] = "INVALID_FOR_QUALIFICATION"
summary["standalone_validation_errors"] = open(errors_path, encoding="utf-8").read().splitlines()
with open(summary_path, "w", encoding="utf-8") as stream:
    json.dump(summary, stream, sort_keys=True, indent=2)
    stream.write("\n")
PY
    FINAL_ARCHIVE="$ARCHIVE.partial"
    tar --zstd -cf "$FINAL_ARCHIVE" -C "$(dirname "$OUT")" "$(basename "$OUT")"
    mv -f "$FINAL_ARCHIVE" "$ARCHIVE"
  fi
  cat "$OUT/archive-validation.txt"
fi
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
if (( STARTUP_EVIDENCE_STATUS == 0 && RECORDER_INTEGRITY_STATUS == 0 &&
      SUMMARY_STATUS == 0 && ARCHIVE_VALIDATION_STATUS == 0 )); then
  printf 'Capture integrity checks passed; capture_status distinguishes capture from qualification.\n'
else
  printf 'Capture preserved, but one or more integrity/qualification checks failed.\n' >&2
fi
printf 'Physical playback observation is not assessed by this wrapper.\n'
printf 'Raw evidence archive=%s\n' "$ARCHIVE"
if (( KODI_STATUS != 0 )); then exit "$KODI_STATUS"; fi
if (( STARTUP_EVIDENCE_STATUS != 0 || RECORDER_INTEGRITY_STATUS != 0 ||
      SUMMARY_STATUS != 0 || ARCHIVE_VALIDATION_STATUS != 0 )); then
  exit 1
fi
exit 0
