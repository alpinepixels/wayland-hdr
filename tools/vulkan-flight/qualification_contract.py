#!/usr/bin/env python3
"""Canonical event-family contract shared by the flight collector and archive validator."""

from __future__ import annotations

import re
from collections.abc import Iterable


# Current startup emits a committed renderer identity, not candidate acceptance.
# Retain the exact legacy form for validation of historical captures.
_ACTIVE_RENDERER = re.compile(
    r"\bRENDERER-SELECTION requested=\S+ source=\S+ result=ACTIVE "
    r"backend=(VULKAN|OPENGL) windowing=\S+ windowSystemName=\S+ "
    r"identitySource=GetRenderSystem-after-full-initialization(?:\s|$)"
)
_LEGACY_RENDERER = re.compile(
    r"\bRENDERER-SELECTION [^\r\n]*?\bselected=(VULKAN|OPENGL) "
    r"result=ACCEPTED(?:\s|$)"
)
_CURRENT_DECODER = re.compile(
    r"\bVIDEO-DECODE [^\r\n]*?\bformatSelected=(VULKAN_VIDEO|VAAPI|SOFTWARE)(?:\s|$)"
)
_LEGACY_DECODER = re.compile(
    r"\bVIDEO-DECODE [^\r\n]*?\bselected=([A-Za-z0-9_-]+)(?:\s|$)"
)


def renderer_selection_present(text: str, requested: str = "auto") -> bool:
    """Require a committed backend; a provisional candidate is not selection evidence."""
    active = _ACTIVE_RENDERER.findall(text)
    # Do not let a historical marker override a current committed identity.
    backends = active or _LEGACY_RENDERER.findall(text)
    if not isinstance(requested, str):
        return False
    requested = requested.lower()
    if requested not in {"auto", "vulkan", "gl", "opengl"}:
        return False
    expected = {"vulkan": "VULKAN", "gl": "OPENGL", "opengl": "OPENGL"}.get(requested)
    return bool(backends) and len(set(backends)) == 1 and (
        expected is None or backends[0] == expected)


def decoder_selection_present(text: str) -> bool:
    """Recognize negotiated formats, never a rejected or unavailable candidate."""
    return bool(_CURRENT_DECODER.search(text)) or any(
        value.upper() not in {"UNAVAILABLE", "UNKNOWN", "NONE"}
        for value in _LEGACY_DECODER.findall(text))


VIDEO_FAMILIES = {
    "FQ_AUTHORIZED_OPERATION": lambda e: e.get("component") == 2 and e.get("event") == 12 and e.get("reason") == 500,
    "VIDEO_CONTRIBUTOR": lambda e: e.get("component") == 2 and e.get("event") == 12 and e.get("reason") == 501,
    "FQ_SIGNAL_ENVELOPE": lambda e: e.get("component") == 2 and e.get("event") == 12 and e.get("reason") == 502,
    "VIDEO_PRODUCER_WORK": lambda e: e.get("component") == 15 and e.get("event") in (13, 14),
    "VIDEO_COMPOSITION_START": lambda e: e.get("component") == 16 and e.get("event") == 12 and e.get("reason") == 245,
    "VIDEO_FRAME_INPUT_RESOLUTION": lambda e: e.get("component") == 16 and e.get("event") == 12 and e.get("reason") == 246,
    "VIDEO_FRAME_INPUT_TRANSFER": lambda e: e.get("component") == 16 and e.get("event") == 12 and e.get("reason") == 247,
    "VIDEO_FRAME_INPUT_STATE": lambda e: e.get("component") == 16 and e.get("event") == 12 and e.get("reason") == 248,
    "LIBPLACEBO_SUBMISSION": lambda e: e.get("component") == 18,
    "PQ_OUTPUT_SUBMISSION": lambda e: e.get("component") == 5 and e.get("event") in (3, 4),
    "WSI_SUBMISSION": lambda e: _has_exact_wsi_submission_identity(e),
    "WSI_FEEDBACK": lambda e: e.get("component") == 6 and e.get("reason") == 0 and e.get("event") in (4, 5),
}


def _has_exact_wsi_submission_identity(event: dict) -> bool:
    """Require a source, feedback ID and exact enqueued WSI operation tuple.

    Generic SDR publications do not carry work tickets, so facts[3:5] may be zero. A source
    identity and the feedback/WSI operation identities must still be present to qualify.
    """
    if (event.get("component") != 6 or event.get("reason") != 112 or
            event.get("event") != 3):
        return False
    facts = event.get("facts")
    return (isinstance(facts, list) and len(facts) >= 11 and
            all(type(facts[index]) is int and facts[index] > 0
                for index in (0, 1, 2, 5, 6, 7, 8, 10)))


def sidecar_copy_is_complete(status: str) -> bool:
    """Accept the collector's boolean spellings for a validated complete sidecar copy."""
    fields = dict(line.split("=", 1) for line in status.splitlines() if "=" in line)
    return fields.get("sidecar_state") == "VALID" and fields.get("copy_complete", "").lower() in {
        "1", "true"
    }

AV_FAMILIES = {
    "AV_TIMELINE": lambda e: e.get("component") == 14 and e.get("reason") == 600,
    "AV_CLOCK_FRONTIER": lambda e: e.get("component") == 14 and e.get("reason") == 601,
    "AV_CLOCK_RESYNC_SENT": lambda e: e.get("component") == 14 and e.get("reason") == 602,
    "AV_RESYNC_DECISION": lambda e: e.get("component") == 8 and e.get("reason") == 603,
    "AUDIO_DEMUX": lambda e: e.get("component") == 8 and e.get("reason") == 604,
    "AUDIO_CODEC_INPUT": lambda e: e.get("component") == 8 and e.get("reason") == 605,
    "AUDIO_CODEC_OUTPUT": lambda e: e.get("component") == 8 and e.get("reason") == 606,
    "AUDIO_ACTIVEAE": lambda e: e.get("component") == 8 and e.get("reason") in (19, 607),
    "AUDIO_STARTED": lambda e: e.get("component") == 8 and e.get("reason") == 608,
    "AUDIO_SINK_HANDOFF": lambda e: e.get("component") == 8 and e.get("reason") == 20,
    "AUDIO_BACKEND": lambda e: e.get("component") == 8 and e.get("reason") == 22,
    "AUDIO_SINK_OPEN": lambda e: e.get("component") == 8 and e.get("reason") == 609,
    "AUDIO_SYNC_BARRIER": lambda e: e.get("component") == 8 and e.get("reason") == 610,
    "AUDIO_TRANSPORT_TERMINAL": lambda e: e.get("component") == 8 and e.get("reason") in (10, 11, 12),
    "AUDIO_PHYSICAL_RECEIPT": lambda e: e.get("component") == 8 and e.get("reason") == 611,
    "AUDIO_BACKEND_UNDERRUN": lambda e: e.get("component") == 8 and e.get("reason") == 612,
    "AUDIO_SYNC_CORRECTION": lambda e: e.get("component") == 8 and e.get("reason") == 613,
}

AV_REQUIRED_FAMILIES = {**VIDEO_FAMILIES, **AV_FAMILIES}
AV_REQUIRED_WHEN_EXERCISED = {"AUDIO_SYNC_BARRIER"}


def count_families(events: Iterable[dict], families: dict[str, object]) -> dict[str, int]:
    counts = {name: 0 for name in families}
    for event in events:
        for name, predicate in families.items():
            counts[name] += bool(predicate(event))
    return counts


def missing_families(counts: dict[str, int], required: Iterable[str]) -> list[str]:
    return [name for name in required if counts.get(name, 0) == 0]


def barrier_status(events: Iterable[dict], instrumentation_available: bool) -> str:
    """Classify the barrier only after recorder integrity and binary provenance are checked."""
    observed = False
    for event in events:
        if event.get("component") == 8 and event.get("reason") == 610:
            observed = True
            break
    if observed:
        return "EXERCISED"
    return "NOT_EXERCISED" if instrumentation_available else "SOURCE_UNVERIFIED"


if __name__ == "__main__":
    import argparse

    parser = argparse.ArgumentParser()
    parser.add_argument("profile", choices=("VIDEO_QUALIFICATION", "AV_STARTUP_QUALIFICATION"))
    parser.add_argument("--manifest", action="store_true")
    args = parser.parse_args()
    names = list(VIDEO_FAMILIES if args.profile == "VIDEO_QUALIFICATION"
                 else AV_REQUIRED_FAMILIES)
    if args.profile == "AV_STARTUP_QUALIFICATION" and args.manifest:
        print(",".join(name for name in names if name not in AV_REQUIRED_WHEN_EXERCISED) +
              ",AUDIO_SYNC_BARRIER(if exercised)")
    else:
        for name in names:
            print(name)
