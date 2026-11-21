#!/usr/bin/env bash

set +e

REPO="/home/dana/kodi-wayland-hdr"
BUILD="/home/dana/kodi-wayland-hdr-build"
ASAN="/home/dana/kodi-wayland-hdr-asan"
TSAN="/home/dana/kodi-wayland-hdr-tsan"
RUN_DIR="/home/dana/kodi-wayland-hdr/.codex-overnight"
FFMPEG_LIB="/home/dana/opt/ffmpeg-9.0.1-kodi-tls/lib"
MAX_PASSES="4"

WRITABLE_ROOTS_TOML='["/home/dana/kodi-wayland-hdr-build", "/home/dana/kodi-wayland-hdr-asan", "/home/dana/kodi-wayland-hdr-tsan"]'

export LD_LIBRARY_PATH="$FFMPEG_LIB${LD_LIBRARY_PATH:+:$LD_LIBRARY_PATH}"

SUPLOG="$RUN_DIR/logs/supervisor.log"

echo "============================================================" >> "$SUPLOG"
echo "Overnight supervisor start: $(date --iso-8601=seconds)" >> "$SUPLOG"
echo "============================================================" >> "$SUPLOG"

for PASS in $(seq 1 "$MAX_PASSES")
do
    if [[ -f "$RUN_DIR/FINAL.md" ]] &&
       grep -qx 'OVERNIGHT_COMPLETE=YES' "$RUN_DIR/FINAL.md"
    then
        echo "Already complete before pass $PASS." >> "$SUPLOG"
        exit 0
    fi

    PASSLOG="$RUN_DIR/logs/codex-pass-$PASS.log"
    LAST="$RUN_DIR/logs/codex-pass-$PASS-last.md"
    PASS_PROMPT="$RUN_DIR/logs/codex-pass-$PASS-prompt.md"

    if [[ "$PASS" -eq 1 ]]
    then
        cat "$RUN_DIR/MASTER_PROMPT.md" > "$PASS_PROMPT"
    else
        cat > "$PASS_PROMPT" <<'CONTINUE'
Continue the existing unattended Kodi audio overnight engineering job.

Read, in this order:

1. .codex-overnight/MASTER_PROMPT.md
2. .codex-overnight/OVERNIGHT_PLAN.md
3. all existing .codex-overnight/stages/*-report.md
4. .codex-overnight/FINAL.md if present
5. current git status and diff

Continue from the FIRST stage that has not been fully processed.

Do not redo stages already recorded as:
SOURCE_COMPLETE_RUNTIME_PENDING
COMPLETE_STATIC
BLOCKED_SOURCE
SKIPPED_RUNTIME
PLAN_ONLY

Preserve every safety rule in MASTER_PROMPT.md.

Do not ask the user questions.
Do not launch Kodi.
Do not stop at a runtime-only gate.
Process all remaining stages.

When every stage has been processed, write FINAL.md with:
OVERNIGHT_COMPLETE=YES
CONTINUE
    fi

    echo >> "$SUPLOG"
    echo "------------------------------------------------------------" >> "$SUPLOG"
    echo "Pass $PASS start: $(date --iso-8601=seconds)" >> "$SUPLOG"
    echo "------------------------------------------------------------" >> "$SUPLOG"

    CODEX_ARGS=(
        -c "sandbox_workspace_write.writable_roots=$WRITABLE_ROOTS_TOML"
        -c 'model_reasoning_effort="high"'
        --ask-for-approval never
        --sandbox workspace-write
        -C "$REPO"
        --add-dir "$BUILD"
    )

    [[ -d "$ASAN" ]] &&
        CODEX_ARGS+=(--add-dir "$ASAN")

    [[ -d "$TSAN" ]] &&
        CODEX_ARGS+=(--add-dir "$TSAN")

    CODEX_ARGS+=(
        exec
        --ephemeral
        --color never
        -o "$LAST"
        -
    )

    codex "${CODEX_ARGS[@]}"         < "$PASS_PROMPT"         > "$PASSLOG"         2>&1

    RC=$?

    echo "Pass $PASS rc: $RC" >> "$SUPLOG"
    echo "Pass $PASS end: $(date --iso-8601=seconds)" >> "$SUPLOG"

    if [[ -f "$RUN_DIR/FINAL.md" ]] &&
       grep -qx 'OVERNIGHT_COMPLETE=YES' "$RUN_DIR/FINAL.md"
    then
        echo "OVERNIGHT_COMPLETE=YES after pass $PASS" >> "$SUPLOG"
        exit 0
    fi

    # Fresh ephemeral pass using persistent on-disk state.
    # This also lets the run recover from a transient Codex failure.
    sleep 60
done

echo >> "$SUPLOG"
echo "Maximum Codex passes reached." >> "$SUPLOG"

if [[ ! -f "$RUN_DIR/FINAL.md" ]]
then
    cat > "$RUN_DIR/FINAL.md" <<'EOF_FINAL'
OVERNIGHT_COMPLETE=NO

Codex supervisor reached its maximum number of passes before a final ledger
was produced.

Inspect:
  .codex-overnight/logs/
  .codex-overnight/OVERNIGHT_PLAN.md
EOF_FINAL
fi

exit 0
