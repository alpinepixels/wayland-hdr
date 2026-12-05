#!/usr/bin/env python3
"""Reconstruct Kodi's opt-in numeric Vulkan flight-recorder stream (stdlib only)."""
import argparse
import csv
import json
import math
import statistics
import struct
from collections import defaultdict, deque
from pathlib import Path

import native_causality

COMPONENTS = {1: "render_manager", 2: "video_renderer", 3: "libplacebo",
              4: "vulkan_command", 5: "vulkan_output", 6: "wayland_present",
              7: "video_output_authority", 8: "audio_clock", 9: "runtime", 10: "decoder",
              11: "output_slot", 12: "output_environment", 13: "composition",
              14: "playback_control", 15: "video_producer", 16: "video_diagnostic",
               17: "vulkan_submission", 18: "libplacebo_submission",
              19: "presentation_ownership", 20: "shutdown_owner_admission",
              21: "gui_application", 22: "gui_output_lifecycle",
              23: "pq_gui_coordinator", 24: "sdr_output_lifecycle",
              25: "gui_only_pq_handoff", 26: "resource_admission",
              27: "vulkan_resource"}
VIDEO_SOURCE_CLASSES = {0: "UNKNOWN", 1: "CONTRADICTORY", 2: "SDR", 3: "HDR10",
                        4: "HLG", 5: "HDR10_PLUS", 6: "DOLBY_VISION_PROFILE_5",
                        7: "DOLBY_VISION_PROFILE_7", 8: "DOLBY_VISION_PROFILE_8_1",
                        9: "DOLBY_VISION_PROFILE_8_4", 10: "DOLBY_VISION_PROFILE_10",
                        11: "DOLBY_VISION_UNSUPPORTED"}
HDR_OUTPUT_PREFERENCES = {0: "AUTO", 1: "FORCE_HDR", 2: "FORCE_SDR"}
VIDEO_TONE_MAP_METHODS = {0: "OFF", 1: "REINHARD", 2: "ACES", 3: "HABLE"}
POLICY_DISPOSITIONS = {0: "SUPPORTED", 1: "SAFE_FALLBACK", 2: "UNSUPPORTED",
                       3: "INVALID_INPUT"}
COLOR_EXECUTION_DISPOSITIONS = {0: "DIRECT", 1: "QUALIFIED", 2: "SAFE_FALLBACK", 3: "REJECT"}
SAFE_FALLBACK_EXECUTIONS = {0: "NONE", 1: "DIRECT_PRESENTATION", 2: "QUALIFIED_PROCESSING"}
POLICY_REASONS = {
    0: "NONE", 1: "INVALID_SOURCE", 2: "INVALID_CAPABILITY_GENERATION",
    3: "INVALID_SETTINGS_GENERATION", 4: "UNKNOWN_SOURCE", 5: "CONTRADICTORY_SOURCE",
    6: "SOURCE_IMPORT_UNAVAILABLE", 7: "MANDATORY_DV_RESHAPE_UNAVAILABLE", 8: "DV_RPU_ABSENT",
    9: "DV_RPU_UNVALIDATED", 10: "DV_RPU_MALFORMED", 11: "DV_RPU_UNSUPPORTED",
    12: "DV_RESIDUAL_REQUIRED", 13: "DV_BASE_LAYER_NOT_PROVEN", 14: "DV_BASE_LAYER_FALLBACK",
    15: "DV_OPTIONAL_RESHAPE_SKIPPED", 16: "INVALID_DV81_ROUTE_OVERRIDE",
    17: "DISPLAY_CAPABILITY_UNKNOWN", 18: "HDR_DISPLAY_UNAVAILABLE",
    19: "HDR_TARGET_LUMINANCE_UNAVAILABLE", 20: "TONE_MAPPING_UNAVAILABLE",
    21: "HLG_NATIVE_OUTPUT_UNAVAILABLE", 22: "HDR10_PLUS_PROCESSING_UNAVAILABLE",
    23: "HDR10_PLUS_OUTPUT_UNAVAILABLE", 24: "NATIVE_PLATFORM_REQUIRED",
    25: "INTERLACED_PROCESSING_UNAVAILABLE", 26: "TONE_MAPPING_METHOD_UNSUPPORTED"}
PQ_GUI_RECONCILE_REASONS = {
    1: "ENTRY", 2: "COMPOSITION_RECONCILE", 3: "EXECUTION_CAPACITY",
    4: "EXECUTE_PENDING_COMPOSITION", 5: "WAITING_FOR_SUBMISSION",
    6: "PUBLICATION_MATCH", 7: "SOURCE_RELEASE", 8: "EXECUTOR_REARM",
    9: "TERMINAL", 10: "ENTRY_EXECUTOR_STATE",
    11: "PUBLICATION_IDENTITY_DETAILS", 12: "PUBLICATION_SOURCE_DETAILS",
    13: "CAPACITY_LIFETIME_DETAILS", 14: "PENDING_SOURCE_DETAILS",
}
SDR_OUTPUT_REASONS = {
    6: "EXECUTOR_RECONCILE", 7: "EXECUTOR_TAKE_COMPLETED",
    8: "OUTPUT_PUBLICATION", 9: "PRESENT_DECISION",
    10: "OWNER_RETURN", 11: "EXECUTOR_SUBMIT",
    14: "SAME_OWNER_PRESENT_CONTINUATION",
    15: "NO_TARGET_AVAILABLE",
    16: "VIDEO_SOURCE_BINDING",
    17: "OUTPUT_TRANSACTION_CONTEXT",
}
COMPOSITION_START_DECISIONS = {
    0: "EXACT_VIDEO_PUBLICATION",
    1: "VIDEO_NOT_EXPECTED", 2: "NO_VIDEO_FRAME", 3: "INVALID_SOURCE_IDENTITY",
    4: "CANONICAL_GEOMETRY_CONTRACT_INVALID", 5: "INVALID_PLACEMENT",
    6: "MISSING_RENDERER_EXECUTION_GENERATION", 7: "MISSING_RUNTIME_GENERATION",
    8: "VIDEO_GRAPH_UNAVAILABLE", 9: "PUBLICATION_SOURCE_MISMATCH",
    10: "PUBLICATION_CURRENT_ABSENT", 11: "PUBLICATION_CURRENT_INVALID",
    12: "PUBLICATION_CONTEXT_MISMATCH", 13: "COMPOSITION_RESOURCE_EXTENT_MISMATCH",
    14: "COMPOSITION_RESOURCE_IDENTITY_MISMATCH",
    15: "EXECUTION_TARGET_EXTENT_MISMATCH", 16: "PUBLICATION_NOT_CURRENT",
    17: "WORK_TICKET_MISMATCH", 18: "EXPLICIT_GUI_ONLY",
}
VIDEO_FRAME_RESOLUTION_REASONS = {
    0: "RESOLVED", 1: "PRESENTATION_INVALID", 2: "RETAINED_WORK_NOT_ELIGIBLE",
    3: "GEOMETRY_PUBLICATION_ABSENT", 4: "GEOMETRY_PUBLICATION_INVALID",
    5: "PUBLICATION_FRAME_IDENTITY_MISMATCH",
    6: "RENDERER_EXECUTION_GENERATION_ABSENT", 7: "COMPOSITION_GRAPH_ABSENT",
    8: "EXACT_COMPLETED_VIDEO_TARGET_ABSENT",
    9: "EXACT_COMPLETED_VIDEO_TARGET_INVALID", 10: "RUNTIME_TARGET_IDENTITY_INVALID",
    11: "RUNTIME_TARGET_GENERATION_ABSENT", 12: "RENDER_MANAGER_WORK_TICKET_REVOKED",
    13: "CANONICAL_GEOMETRY_OR_PLACEMENT_REJECTED",
}
GUI_ONLY_PQ_HANDOFF_REASONS = {
    1: "PENDING_PRODUCER", 2: "DEPENDENT_READ_RESERVED",
    3: "OUTPUT_SUBMITTED", 4: "HOST_COMPOSITION_COMPLETE",
    5: "OUTPUT_PUBLISHED", 6: "DEPENDENT_READ_RELEASED",
    7: "TARGET_RETIRED", 8: "REJECTED",
    9: "SAME_OWNER_PRESENT_REEVALUATION", 10: "SAME_OWNER_PRESENT_RESULT",
    11: "PUBLICATION_OWNER_TRANSITION", 12: "PUBLICATION_TARGET_PRESENTER_RESULT",
    13: "READYOUTPUT_PRESENTER_OBSERVATION", 14: "READYOUTPUT_PRESENTER_WSI_STATE",
    15: "READYOUTPUT_RUNTIME_PROGRESS_STATE",
}
NATIVE_PROGRESS_ORIGINS = {
    0: "UNSPECIFIED", 1: "RENDERER_BEGIN", 2: "WAYLAND_PRESENT_LATE_T",
    3: "WAYLAND_PRESENT_OUTPUT_DISPOSITION", 4: "VIDEO_GRAPH_DETACH",
    5: "CANDIDATE_EXECUTION", 6: "QUIESCE_DRAIN", 7: "WAYLAND_PRESENT_GUI_ONLY_PQ",
    8: "WAYLAND_PRESENT_LATE_NORMAL_VIDEO_GUI",
}
NORMAL_VIDEO_GUI_CONTINUATION_RESULTS = {
    0: "ADMITTED", 1: "STEADY_STATE_RUNTIME_UNAVAILABLE", 2: "CURRENT_UNAVAILABLE",
    3: "EXACT_T_UNAVAILABLE", 4: "TICKET_REVOKED", 5: "GEOMETRY_INVALID",
    6: "PRESENTED_SOURCE_MISMATCH", 7: "FIRST_CANDIDATE",
    8: "COORDINATOR_NOT_COMPLETE", 9: "GUI_CONTENT_UNAVAILABLE",
    10: "COMPOSITION_TARGET_UNAVAILABLE", 11: "OUTPUT_TARGET_UNAVAILABLE",
    12: "CURRENT_CHANGED_BEFORE_ADMISSION", 13: "RUNTIME_REPLACED",
}
PQ_CAPACITY_BLOCKERS = {
    0: "NONE", 1: "GRAPH_UNAVAILABLE", 2: "EXECUTOR_NOT_COMPLETE",
    3: "OUTPUT_LEASE_HELD", 4: "COMPLETED_RESULT_HELD",
    5: "PUBLICATION_OCCUPIED", 6: "NO_FREE_TARGET",
}
PQ_PUBLICATION_FAILURES = {
    0: "MATCH", 1: "PUBLICATION_ABSENT", 2: "CANDIDATE_MISMATCH",
    3: "RUNTIME_GENERATION_MISMATCH", 4: "EXECUTION_CONTEXT_MISMATCH",
    5: "COMPOSITION_TARGET_MISMATCH", 6: "VIDEO_SOURCE_MISMATCH",
    7: "WORK_TICKET_MISMATCH",
}
PQ_RECONCILE_BLOCKERS = {
    1: "PENDING_COMPOSITION_ABSENT", 2: "PENDING_TARGET_INVALID",
    3: "PQ_OUTPUT_GRAPH_ABSENT", 4: "COMPOSITION_GRAPH_ABSENT",
    5: "VIDEO_FRAME_ABSENT", 6: "WORK_TICKET_ABSENT",
    7: "COMPOSITION_RECONCILE_REJECTED", 8: "OUTPUT_TRANSFORM_BINDING_REJECTED",
    9: "PQ_EXECUTION_REJECTED", 10: "PQ_EXECUTION_CAPACITY_UNAVAILABLE",
    11: "PQ_PUBLICATION_MISMATCH",
}
GUI_PATH_REASONS = {
    1: "APPLICATION_LOOP", 2: "APPLICATION_FRAME_MOVE", 3: "APPLICATION_RENDER",
    4: "GUI_WINDOW_PROCESS", 5: "GUI_WINDOW_FRAME_MOVE", 6: "GUI_WINDOW_RENDER",
    7: "GUI_REDRAW_DECISION", 8: "WAYLAND_INPUT_QUEUED",
    9: "WAYLAND_INPUT_DELIVERED", 10: "APP_INPUT_QUEUED", 11: "APP_INPUT_CONSUMED",
    12: "INPUT_MANAGER_EVENT", 13: "WAYLAND_POLL", 14: "WAYLAND_DISPATCH",
    15: "WAYLAND_OWNER_TASK_BATCH", 16: "GUI_DIRTY_INVALIDATION",
    17: "BEGIN_RENDER", 18: "PRESENT_RENDER", 19: "PROGRESS_NATIVE_FRAME_WORK",
    20: "APPLICATION_PROCESS", 21: "BLOCKED_WORK", 22: "CANDIDATE_BUILD",
    23: "GUI_ACTION_DISPATCH", 24: "WAYLAND_KEY_REPEAT_CONFIG",
    25: "GUI_CONTENT_GENERATION_COMPLETED", 26: "GUI_NAVIGATION_MUTATION",
    27: "GUI_TARGET_WORK_SUBMITTED", 28: "GUI_TARGET_WORK_COMPLETED",
    29: "INPUT_MANAGER_KEYBOARD_STAGE", 30: "INPUT_MANAGER_MOUSE_HANDLER",
    31: "INPUT_MANAGER_MOUSE_FALLBACK", 32: "INPUT_MANAGER_PROCESS_MOUSE",
    33: "INPUT_MANAGER_TOUCH_TRANSLATION", 34: "APPLICATION_WAIT_FOR_RENDER_PERMIT",
    35: "GUI_TARGET_NAVIGATION_SNAPSHOT_BOUND",
    36: "GUI_CONTENT_NAVIGATION_MATERIALIZED",
    37: "INPUT_MANAGER_KEY_EVENT_STAGE",
    38: "INPUT_MANAGER_KEY_HANDLER_REGISTRATION", 39: "OWNER_WAIT_BOUNDARY",
    40: "OWNER_WAKE_NOTIFICATION", 41: "APPLICATION_PROCESS_OPERATION",
    77: "GUI_DIALOG_AFTER_RENDER_PROPAGATION", 78: "GUI_UNRENDERED_CHECK",
    79: "GUI_INACTIVE_DIALOG_PROCESS_SUMMARY",
    80: "APPLICATION_VIDEO_SELECTION_WAIT",
    105: "GUI_MAINTENANCE_DEPENDENCY",
}
APPLICATION_PROCESS_OPERATIONS = {
    1: "WINDOW_MANAGER_THREAD_MESSAGES", 2: "MESSENGER_WINDOW_MESSAGES",
    3: "SCRIPT_INVOCATION_PROCESS", 4: "MESSENGER_MESSAGES",
    5: "SKIN_PENDING_RELOAD", 6: "PROCESS_SLOW", 7: "MESSENGER_APP_MESSAGE",
    8: "MESSENGER_WINDOW_MESSAGE", 9: "PYTHON_INVOKER_STOP",
    10: "SCRIPT_INVOCATION_STOP", 11: "SERVICE_ADDON_STOP",
    12: "SCRIPT_PROCESS_CONTEXT_HANDOFF", 13: "FRAME_MOVE_GUARD_REACQUIRE",
    14: "SERVICE_ADDON_STOP_ALL", 15: "SERVICE_ADDON_STOP_ONE",
}
GUI_OUTPUT_REASONS = {
    1: "PREPARATION_REQUEST", 2: "PREPARATION_INTENT",
    3: "PREPARATION_VALIDATION", 4: "CANDIDATE_BUILD",
    5: "CANDIDATE_ARM", 6: "BLOCKED_WORK",
}
PREPARATION_PREDICATES = {
    0: "NONE", 1: "OWNER_THREAD", 2: "INVALID_INTENT", 3: "WAYLAND_TARGET_ABSENT",
    4: "PQ_CONTRACT_ABSENT", 5: "PQ_CONTRACT_INVALID",
    6: "IMAGE_DESCRIPTION_OWNER_ABSENT", 7: "COMPOSITION_GRAPH_ABSENT",
    8: "COMPOSITION_PREPARATION_ABSENT", 9: "COMPOSITION_PREPARATION_INVALID",
    10: "OUTPUT_ENVIRONMENT_ABSENT", 11: "GUI_ENVIRONMENT_FACTS_NOT_AUTHORITATIVE",
    12: "OUTPUT_RANGE_ABSENT", 13: "GUI_REFERENCE_WHITE_ABSENT",
    14: "PREPARED_PQ_REPRESENTATION_ABSENT", 15: "SURFACE_ENCODING_NOT_PQ",
    16: "PRIMARIES_NOT_BT2020", 17: "TRANSFER_NOT_PQ", 18: "OUTPUT_RANGE_MISMATCH",
    19: "CHANNEL_DEPTH_MISMATCH", 20: "PREPARATION_MODE_NOT_HDR_LINEAR_BT2020",
    21: "OUTPUT_POLICY_ABSENT", 22: "OUTPUT_POLICY_AUTHORITY_MISMATCH",
    23: "OUTPUT_POLICY_GENERATION_MISMATCH",
    24: "PRESENTATION_TARGET_GENERATION_MISMATCH",
    25: "PRESENTATION_TARGET_IDENTITY_MISMATCH", 26: "RESOURCE_PENDING",
    27: "RESOURCE_NOT_READY", 28: "READY_RESOURCE_FACTS_ABSENT",
    29: "RUNTIME_OWNER_MISMATCH", 30: "OUTPUT_POLICY_MISMATCH",
    31: "SURFACE_OR_DRAWABLE_MISMATCH", 32: "OUTPUT_DESCRIPTION_CONTRACT_MISMATCH",
    33: "WORKING_DOMAIN_OR_EXECUTION_CONTEXT_MISMATCH",
    34: "CANDIDATE_SCOPE_REJECTED", 65535: "UNMAPPED_REASON",
}
VULKAN_SUBMIT_REASONS = {
    1: "SUBMISSION_HEADER", 2: "WAIT_BINARY", 3: "WAIT_TIMELINE",
    4: "SIGNAL_BINARY", 5: "SIGNAL_TIMELINE", 6: "COMPLETION_MARKER",
    7: "SOURCE_BINDING", 8: "GPU_TIMESTAMPS", 9: "GPU_TIMESTAMP_CAPABILITY",
    10: "COMMAND_MARKER_BINDING", 11: "COMPLETION_FIRST_POLL",
    12: "COMPLETION_FIRST_PENDING", 13: "COMPLETION_POLL_SUMMARY",
    14: "COMMAND_STAGE_ASSOCIATION",
}
VULKAN_RESOURCE_REASONS = {
    1: "IMAGE_ALLOCATED", 2: "IMAGE_RELEASED", 3: "IMAGE_ABANDONED",
    4: "COMPOSITION_TARGET", 5: "OUTPUT_TARGET", 6: "COMPOSITION_DEPENDENT_READ",
    7: "LAYOUT_BARRIER", 8: "SWAPCHAIN_COPY", 9: "COMMAND_RECORDING",
    10: "PRESENTATION_BARRIERS",
}
OWNER_NATIVE_WORK = {
    0: "NONE", 1: "EXECUTION", 2: "RENDERER_RETIREMENT",
    3: "PRESENTATION_FEEDBACK", 4: "WSI_FENCE_READINESS",
    5: "VIDEO_PREPARATION", 6: "VIDEO_SELECTION", 7: "PRESENTATION_RELEASE",
}
APPLICATION_WAKE_REASONS = {
    0: "UNSPECIFIED", 1: "APP_INPUT", 2: "GUI_STATE", 3: "MESSAGE",
    4: "WAYLAND_INPUT", 5: "FRAME_CALLBACK", 6: "CALLBACK_INVALIDATED",
    7: "OUTPUT_ENVIRONMENT", 8: "CLOSE", 9: "PRESENTATION_FEEDBACK",
    10: "VIDEO_ADMISSION", 11: "VIDEO_QUEUE_REPLENISHMENT", 12: "GPU_COMPLETION",
    13: "SCRIPT_WORK", 14: "PRESENTATION_CANDIDATE", 15: "RENDER_MANAGER_MAINTENANCE",
    16: "RENDER_MANAGER_RETIREMENT", 17: "OUTPUT_SHADOW_MAILBOX", 18: "PLAYER_CACHE_LEVEL",
}
VULKAN_FORMAT_BYTES_PER_PIXEL = {
    9: 1,   # R8_UNORM
    16: 2,  # R8G8_UNORM
    37: 4,  # R8G8B8A8_UNORM
    44: 4,  # B8G8R8A8_UNORM
    64: 4,  # A2B10G10R10_UNORM_PACK32
    70: 2,  # R16_UNORM
    77: 4,  # R16G16_UNORM
    83: 4,  # R16G16_SFLOAT
    91: 8,  # R16G16B16A16_UNORM
    97: 8,  # R16G16B16A16_SFLOAT
    109: 16, # R32G32B32A32_SFLOAT
    122: 4, # B10G11R11_UFLOAT_PACK32
}
EVENTS = {1: "admit", 2: "select", 3: "submit", 4: "complete", 5: "reject",
          6: "defer", 7: "supersede", 8: "revoke", 9: "transfer", 10: "retire",
          11: "free", 12: "state", 13: "span_begin", 14: "span_end"}
WAYLAND_PRESENTER_DECISIONS = {
    1: "ACTIVE_RUNTIME_MISSING", 2: "FIRST_FEEDBACK_MISSING",
    3: "FIRST_FEEDBACK_ASSOCIATION_REJECTED", 4: "PQ_READINESS_WAITING",
    5: "PQ_READINESS_FAILED_CLOSED", 6: "ACTIVATION_COMMIT_BARRIER",
    7: "RUNTIME_PRESENTATION_DEFERRED", 8: "RUNTIME_PRESENTATION_FAILED",
    9: "NATIVE_SUBMITTED", 10: "OTHER",
    11: "WSI_ACQUIRE_NO_IMAGE_CALLBACK_RETRY",
    12: "FIRST_CANDIDATE_OUTPUT_CALLBACK_RETRY",
    13: "FIRST_CANDIDATE_CALLBACK_BOOTSTRAP",
}
GENERIC_SDR_RUNTIME_GATES = {
    1: "PRESENTATION_GRAPH_MISSING", 2: "OUTPUT_GRAPH_MISSING",
    3: "WAYLAND_GRAPH_MISSING", 4: "NO_CURRENT_OUTPUT_PUBLICATION",
    5: "PRESENTATION_COORDINATOR_MISSING", 6: "COORDINATOR_ALREADY_PENDING",
    7: "DRAIN_DOES_NOT_START_PRESENTATION", 8: "CURRENT_OUTPUT_ALREADY_PRESENTED",
    9: "DISPATCHED_TO_SDR_COORDINATOR", 10: "FOUNDATION_ABSENT",
    11: "PRESENTATION_REVOKED_BEFORE_OWNER_PROGRESS",
    12: "RUNTIME_STATE_REJECTED_OWNER_PROGRESS",
    13: "REQUIRED_PQ_WSI_GRAPH_ABSENT",
    14: "DRAIN_HAS_NO_ACCEPTED_PRESENTATION_OWNERSHIP",
}
GENERIC_SDR_OWNER_GATES = {
    1: "PRESENTATION_REVOKED_BEFORE_OWNER_PROGRESS",
    2: "RUNTIME_STATE_REJECTED_OWNER_PROGRESS",
    3: "REQUIRED_PQ_WSI_GRAPH_ABSENT",
    4: "DRAIN_HAS_NO_ACCEPTED_PRESENTATION_OWNERSHIP",
}
GENERIC_SDR_PRESENT_ROUTES = {
    1: "NO_RUNTIME_SELECTED", 2: "NO_PRESENTATION_TARGET_SELECTED",
    3: "PQ_RUNTIME_SELECTED_NOT_GENERIC_SDR", 4: "SDR_OUTPUT_GRAPH_MISSING",
    5: "SDR_OUTPUT_PUBLICATION_EMPTY", 6: "SDR_OUTPUT_PUBLICATION_CURRENT",
}
GENERIC_SDR_TARGET_GATES = {
    1: "LOGICAL_TARGET_GENERATION_INVALID",
    2: "LOGICAL_TARGET_IDENTITY_INVALID",
    3: "BUNDLE_TARGET_IDENTITY_MISMATCH",
    4: "WAYLAND_GRAPH_MISSING",
    5: "WAYLAND_TARGET_NOT_READY",
    6: "NATIVE_PRESENTATION_GENERATION_MISMATCH",
    7: "NATIVE_SURFACE_IDENTITY_MISMATCH",
    8: "NATIVE_DRAWABLE_IDENTITY_MISMATCH",
    9: "TARGET_PREFLIGHT_PASSED",
}
GUI_COMPOSITION_ADMISSION_REASONS = {
    0: "ADMITTED", 1: "EXECUTOR_NOT_SUCCESS", 2: "RECORDING_ALREADY_ACTIVE",
    3: "COMPLETED_RESULT_STILL_HELD", 4: "EXECUTION_DEPENDENCY_MISSING",
    5: "HDR_GUI_REFERENCE_WHITE_INVALID", 6: "GUI_ONLY_PIPELINE_MISSING",
    7: "EXECUTION_CONTEXT_INVALID", 8: "AUTHORITY_MISMATCH",
    9: "VIDEO_SOURCE_NOT_ADMISSIBLE", 10: "GUI_READ_LEASE_INVALID",
    11: "GUI_POOL_GENERATION_MISMATCH", 12: "DESCRIPTOR_CONTRACT_INVALID",
    13: "BEGIN_RENDERING_CALLBACK_MISSING", 14: "END_RENDERING_CALLBACK_MISSING",
    15: "WORK_TICKET_INVALID_OR_SOURCE_MISMATCH",
    16: "PREPARATION_TICKET_OR_GEOMETRY_MISMATCH",
    17: "PREPARATION_EXECUTION_CONTEXT_MISMATCH", 18: "VIDEO_ONLY_PIPELINE_MISSING",
}
GENERIC_SDR_BLOCKERS = {
    0: "NONE", 1: "NO_PUBLICATION", 2: "REQUEST_INVALID",
    3: "TARGET_OR_RUNTIME_MISMATCH", 4: "EXECUTOR_PENDING",
    5: "EXECUTOR_NOT_WAITING_FOR_RELEASE", 6: "ACQUIRE_NOT_READY",
    7: "ACQUIRE_PENDING", 8: "ACQUIRE_RELEASE_PENDING",
    9: "ACQUIRE_RELEASE_READY", 10: "ACQUIRE_CANCEL_PENDING",
    11: "ACQUIRE_CANCEL_BLOCKED", 12: "ACQUIRE_FAILED",
    13: "COMMAND_BEGIN_OR_END_FAILED", 14: "SUBMIT_FAILED",
    15: "PRESENT_FAILED", 16: "INVALID_INPUT", 17: "AUTHORIZATION_REJECTED",
    18: "COMPLETION_PENDING", 19: "COMPLETION_FAILED", 20: "STALE_REQUEST",
    21: "TARGET_NOT_READY", 22: "EXECUTION_CONTEXT_MISMATCH",
    23: "SURFACE_OR_DRAWABLE_MISMATCH", 24: "SWAPCHAIN_GENERATION_MISMATCH",
    25: "GEOMETRY_MISMATCH", 26: "REALIZATION_MISMATCH",
    27: "PUBLICATION_CONTRACT_MISMATCH", 28: "TARGET_IDENTITY_INVALID",
    29: "TARGET_GENERATION_INVALID", 30: "GEOMETRY_INVALID",
    31: "SURFACE_IDENTITY_INVALID", 32: "DRAWABLE_GENERATION_INVALID",
    33: "REALIZATION_FORMAT_INVALID", 34: "REALIZATION_DEPTH_INVALID",
    35: "REALIZATION_CONTEXT_MISMATCH", 36: "REALIZATION_GENERATION_INVALID",
    37: "COMPLETION_CONTEXT_MISMATCH", 38: "QUEUE_CONTEXT_MISMATCH",
    39: "NATIVE_SURFACE_MISMATCH", 40: "NATIVE_DRAWABLE_MISMATCH",
    41: "PRESENTATION_GENERATION_MISMATCH", 42: "EXTENT_MISMATCH",
    43: "OUTPUT_EXECUTION_MISMATCH", 44: "OUTPUT_REALIZATION_GENERATION_MISMATCH",
    45: "OUTPUT_INVALID", 46: "SDR_COMPATIBILITY_MISMATCH",
    47: "ACQUIRE_TIMEOUT", 48: "ACQUIRE_RELEASE_UNSUPPORTED",
    49: "ACQUIRE_RELEASE_FAILED", 50: "COMMAND_BEGIN_FAILED",
    51: "COMMAND_END_FAILED", 52: "ACQUIRE_OUT_OF_DATE",
    53: "ACQUIRE_SURFACE_LOST", 54: "ACQUIRE_DEVICE_LOST",
    55: "ACQUIRE_AUTHORIZATION_REJECTED", 56: "PUBLICATION_POINTER_MISSING",
    57: "TARGET_OBJECT_MISSING", 58: "COMMAND_POOL_MISSING",
    59: "COMPLETION_AUTHORITY_MISSING", 60: "QUEUE_AUTHORITY_MISSING",
    61: "REQUEST_EXECUTION_CONTEXT_INVALID", 62: "REALIZATION_EXECUTION_CONTEXT_INVALID",
    255: "OTHER_RETURN",
}
PQ_PRESENTATION_STATUSES = {
    0: "SUCCESS", 1: "INVALID_INPUT", 2: "TARGET_NOT_READY",
    3: "NO_COMPLETED_OUTPUT", 4: "PENDING", 5: "SUBMITTED",
    6: "COMPLETE", 7: "CANCELLED", 8: "WAITING_FOR_ACQUIRE", 9: "FAILED",
}
PRESENTATION_TARGET_GATE_REASONS = {
    1: "INVALID_LOGICAL_TARGET_OR_WSI_TARGET_ABSENT",
    2: "NATIVE_TARGET_IDENTITY_OR_GENERATION_MISMATCH",
    3: "EXACT_TARGET_PREFLIGHT_PASSED",
}
CALLBACK_RETIRE_REASONS = {1: "DESTROYED_DURING_WINDOW_SYSTEM_TEARDOWN",
                           2: "CLEARED_AFTER_CALLBACK_SIGNAL"}
RECIPE_REFRESH_TRANSITIONS = {1: "WAITING", 2: "READY_OR_ACCEPTED", 3: "SUPERSEDED_OR_FAILED"}
VIDEO_PERMIT_REJECT_REASONS = {
    0: "NONE", 1: "TICKET_INVALID", 2: "OUTPUT_INVALID", 3: "FEEDBACK_ID_ZERO",
    4: "SCHEDULER_NOT_RUNNING", 5: "TICKET_AUTHORITY_GENERATION",
    6: "SCHEDULER_LIFECYCLE_GENERATION", 7: "TIMELINE_GENERATION",
    8: "OUTPUT_DISPOSITION_NOT_ELIGIBLE", 9: "RUNTIME_OWNER_MISMATCH",
    10: "RUNTIME_GENERATION_MISMATCH", 11: "EXECUTION_CONTEXT_MISMATCH",
    12: "WORK_TICKET_MISMATCH", 13: "SOURCE_MISMATCH",
    14: "OUTPUT_TARGET_GENERATION_ZERO", 15: "PRESENTATION_TARGET_INVALID",
    16: "DUPLICATE_FEEDBACK_ID", 17: "PERMIT_ID_EXHAUSTED",
    18: "SLOT_INDEX_INVALID", 19: "SLOT_STATE_OR_BINDING_MISMATCH",
    20: "EXISTING_PERMIT_NOT_REUSABLE", 21: "PERMIT_STRUCTURALLY_INVALID",
}
PQ_PRESENT_INVALID_REASONS = {
    1: "FOUNDATION_MISSING", 2: "WAYLAND_MISSING", 3: "OUTPUT_GRAPH_MISSING",
    4: "EXECUTION_CONTEXT_MISMATCH", 5: "VIDEO_OUTPUT_WITHOUT_PERMIT",
    6: "SWAPCHAIN_MISSING", 7: "LIFECYCLE_MISSING",
    8: "PRESENT_QUEUE_FAMILY_INVALID", 9: "PRESENT_QUEUE_NOT_AUTHORIZED",
    10: "CANDIDATE_IDENTITY_INVALID", 11: "RUNTIME_GENERATION_INVALID",
    12: "OUTPUT_FORMAT_MISMATCH", 13: "REALIZATION_FORMAT_MISMATCH",
    14: "SURFACE_ENCODING_MISMATCH", 15: "TRANSFER_MISMATCH",
    16: "PRIMARIES_MISMATCH", 17: "CHANNEL_DEPTH_MISMATCH",
    18: "REPRESENTATION_ABSENT", 19: "REPRESENTATION_INVALID",
    20: "REPRESENTATION_FORMAT_MISMATCH", 21: "REPRESENTATION_EXTENT_MISMATCH",
    22: "REPRESENTATION_SIGNAL_MISMATCH",
}
PQ_ACTIVATION_GATES = {
    0: "NONE", 1: "CANDIDATE_DESCRIPTION_READY",
    2: "PQ_OUTPUT_AND_DESTINATION_READY", 3: "ACTIVATION_IDENTITY_VALID",
    4: "FIRST_PRESENT_NOT_ALREADY_SUBMITTED", 5: "TRANSITION_SLOT_AVAILABLE",
    6: "TARGET_NOT_POISONED",
}
VIDEO_PRODUCER_STAGES = {
    1: "RENDERER_PENDING_RECONCILE", 2: "RENDERER_GRAPH_SUBMIT",
    3: "GRAPH_ADMISSION", 4: "PRODUCER_SLOT_STAGE", 5: "IMPORT_ADMISSION",
    6: "DECODED_FRAME_IMPORT", 7: "IMPORTED_RESOURCE_ATTACH",
    8: "TARGET_RECLAIM_AND_RESERVE", 9: "TARGET_REALIZE",
    10: "TIMELINE_SEMAPHORE_CREATE", 11: "LIBPLACEBO_RENDERER_CREATE",
    12: "EXECUTOR_PRIMARY", 13: "EXECUTOR_SOURCE_TARGET_PARAMS",
    14: "EXECUTOR_BACKEND_LEASE", 15: "EXECUTOR_WORK_COMPLETION_RESERVATION",
    16: "RENDER_MUTEX_WAIT", 17: "RENDER_PEAK_STATE_PREPARE",
    18: "LIBPLACEBO_EXECUTION_PREPARE", 19: "PL_RENDER_IMAGE",
    20: "LIBPLACEBO_EXECUTION_FINALIZE", 21: "PL_GPU_FLUSH",
    22: "TARGET_HOLD_AFTER_FLUSH", 23: "TARGET_RECONCILE_AND_RECLAIM",
    24: "PQ_GRAPH_EXECUTE", 25: "PQ_EXECUTOR_EXECUTE", 26: "PQ_COMMAND_RECORD",
    27: "PQ_VULKAN_QUEUE_SUBMIT", 28: "PRODUCER_EXECUTE_PRODUCTION",
    29: "LIBPLACEBO_RENDERER_DESTROY", 30: "TIMELINE_SEMAPHORE_DESTROY",
    31: "LIBPLACEBO_SIGNAL_BOUND", 32: "PRODUCER_COMPLETION_POLL",
    33: "PRODUCER_TARGET_RECLAIM", 34: "GRAPH_COMPLETION_RECONCILE",
    35: "LIBPLACEBO_WORK_SIGNAL_BINDING", 36: "LIBPLACEBO_RENDERER_REUSE",
    90: "VULKAN_QUEUE_LOCK_ATTEMPT", 91: "VULKAN_QUEUE_LOCK_ACQUIRED",
    92: "VULKAN_QUEUE_LOCK_RELEASED", 93: "VULKAN_QUEUE_MUTEX_WAIT_BEGIN",
    94: "VULKAN_QUEUE_MUTEX_WAIT_END", 100: "RENDERER_LOGGING_TOTAL",
    35: "LIBPLACEBO_WORK_SIGNAL_BINDING",
}
PRODUCER_TARGET_REASONS = {
    40: "CAPACITY_SNAPSHOT", 41: "CAPACITY_ENTRY", 42: "CAPACITY_READER",
    43: "RESERVATION", 44: "COMMIT", 45: "RELEASE_REQUEST", 46: "CANCEL",
    47: "RECLAIM_FREE", 48: "RESERVATION_RESULT", 49: "STABLE_PROMOTION",
    50: "PRESENTATION_USE",
}
PRODUCER_TARGET_STATES = {
    0: "FREE", 1: "RESERVED", 2: "CANDIDATE", 3: "STABLE",
    4: "RELEASE_REQUESTED",
}
PRODUCER_READER_TYPES = {
    0: "NO_OUTSTANDING_READER", 1: "PRODUCER_RENDER_USE", 2: "PRESENTATION_USE",
    3: "PREPARATION_READ",
}
QUEUED_PREPARATION_REASONS = {
    210: "NO_PRODUCER_CANDIDATE", 211: "SNAPSHOT_UNAVAILABLE",
    212: "T_COMPLETION_PENDING", 213: "CURRENT_SELECTION_UNAVAILABLE",
    214: "SOURCE_ALREADY_CURRENT", 215: "SOURCE_SELECTION_ADVANCED",
    216: "PREPARATION_ALREADY_OWNED", 217: "COMPOSITION_RESOURCE_OCCUPIED",
    218: "AUTHORITY_INVALIDATED", 219: "PREPARATION_READ_UNAVAILABLE",
    220: "GEOMETRY_OR_TARGET_UNAVAILABLE", 221: "COMPOSITION_SUBMITTED",
    222: "COMPOSITION_COMPLETED", 223: "PREPARED_RESULT_ADOPTED",
    224: "COMPOSITION_FAILED", 225: "PRODUCER_COMPLETION_CONTAINED",
    226: "GUI_CONTENT_UNAVAILABLE",
}
CURRENT_T_RECONCILE_REASONS = {
    1: "NO_CURRENT_SOURCE", 2: "NO_CURRENT_TICKET",
    3: "NO_PENDING_PRODUCER_TICKET", 4: "PRODUCER_TICKET_MISMATCH",
    5: "RENDER_MANAGER_TICKET_INVALID", 6: "EXACT_T_ALREADY_AVAILABLE",
    7: "RECONCILE_PENDING", 8: "RECONCILE_CONTAINED",
    9: "RECONCILE_STALE_CONTEXT", 10: "RECONCILE_STALE_IDENTITY",
    11: "RECONCILE_INVALID_RESULT", 12: "CURRENT_CHANGED_DURING_RECONCILE",
    13: "SUCCESS_EXACT_T_AVAILABLE", 14: "SUCCESS_EXACT_T_UNAVAILABLE",
    15: "RECONCILE_GRAPH_OPERATION_BUSY",
}
RECONCILE_STATUSES = {
    0: "SUCCESS", 1: "PENDING", 2: "CONTAINED", 3: "STALE_CONTEXT",
    4: "STALE_IDENTITY", 5: "INVALID_RESULT", 255: "NOT_ATTEMPTED",
}
WAYLAND_OWNER_TASK_PURPOSES = {
    0: "UNKNOWN", 1: "OUTPUT_RESTORATION", 2: "IMAGE_DESCRIPTION_PREPARATION",
    3: "IMAGE_DESCRIPTION_RETIREMENT",
}
STABLE_OUTPUT_DIFFERENCES = {
    1: "POLICY_DESIRED_OUTPUT", 2: "POLICY_RENDERER_GENERATION",
    3: "POLICY_DISPLAY_GENERATION", 4: "POLICY_SETTINGS_GENERATION",
    5: "POLICY_EXECUTION", 6: "POLICY_SAFE_FALLBACK",
    7: "OUTPUT_ENVIRONMENT_PRESENCE", 8: "OUTPUT_ENVIRONMENT_DISPLAY_FACTS",
    9: "OUTPUT_ENVIRONMENT_POLICY_FACTS", 10: "ADAPTER_PREPARATION_PRESENCE",
    11: "SURFACE_RESOURCE_GENERATION", 12: "SURFACE_CONTRACT",
    13: "METADATA_SEMANTIC_GENERATION", 14: "METADATA_RESOURCE_GENERATION",
    15: "METADATA_CONTRACT", 16: "FRAME_LOCAL_TARGET_GENERATION",
    17: "TARGET_EXECUTION_CONTEXT", 18: "TARGET_ENVIRONMENT", 19: "NONE",
    20: "UNKNOWN_COMPONENT", 21: "UNKNOWN",
}
RECIPE_WAIT_REASONS = {
    1: "OUTPUT_REQUEST_POLICY_MISMATCH", 2: "INVALID_VIDEO_PREPARATION_INTENT",
    3: "STALE_PREPARATION_INTENT", 4: "SHUTDOWN_REQUESTED",
    5: "RECIPE_REVISION_EXHAUSTED", 6: "ACTIVATION_TRANSACTION_NOT_RETARGETABLE",
    7: "ACTIVE_RUNTIME_NOT_QUIESCENT", 8: "RETAINED_PREDECESSOR_PRESENT",
}
COMPOSITION_INPUT_GATES = {
    1: "EXECUTOR_NOT_REARMED", 2: "COMMAND_ALREADY_RECORDING",
    3: "COMPLETED_RESULT_NOT_TAKEN", 4: "REQUIRED_AUTHORITY_MISSING",
    5: "HDR_GUI_REFERENCE_WHITE_INVALID", 6: "GUI_ONLY_PIPELINE_MISSING",
    7: "EXECUTION_CONTEXT_INVALID", 8: "AUTHORITY_SET_MISMATCH",
    9: "VIDEO_SOURCE_IDENTITY_INVALID", 10: "GUI_LEASE_INVALID",
    11: "GUI_POOL_GENERATION_MISMATCH", 12: "DESCRIPTOR_CONTRACT_INVALID",
    13: "BEGIN_RENDERING_CALLBACK_MISSING", 14: "END_RENDERING_CALLBACK_MISSING",
}
RENDER_MANAGER_SUBMISSION_STAGES = {
    1: "submission_entry_ns",
    2: "present_lock_acquired_ns",
    3: "present_lock_release_boundary_ns",
    4: "renderer_lifecycle_lock_attempt_ns",
    5: "renderer_lifecycle_lock_acquired_ns",
    6: "renderer_submit_entered_ns",
    7: "renderer_submit_returned_ns",
    8: "renderer_lifecycle_lock_released_ns",
    9: "present_lock_reacquire_attempt_ns",
    10: "present_lock_reacquired_ns",
}
RENDER_MANAGER_SUBMISSION_STAGES_LEGACY = {
    1: "submission_entry_ns",
    2: "present_lock_acquired_ns",
    3: "present_lock_release_boundary_ns",
    4: "renderer_lifecycle_lock_acquired_ns",
    5: "renderer_submit_entered_ns",
    6: "renderer_submit_returned_ns",
    7: "present_lock_reacquired_ns",
}
COORDINATOR_RESULTS = {
    1: "CANCELLED", 2: "CANCELLED_OLDER_PENDING", 3: "REBOUND_ACTIVE",
    4: "REQUESTED", 5: "ADOPTED_BASELINE", 6: "READY", 7: "DISCARDED",
    8: "ACTIVATING", 9: "PRESERVED", 10: "DESTROYED",
    11: "FAILED_PRESERVED_ACTIVE", 12: "ACTIVATION_FAILED_INACTIVE",
    13: "RESTORED_ACTIVE", 14: "RESTORATION_FAILED_INACTIVE",
}
COORDINATOR_OPERATIONS = {
    1: "cancel-pending-for-replacement", 2: "request-rebound-active",
    3: "request-pending", 4: "adopt-existing-baseline", 5: "mark-ready",
    6: "bind-runtime-output-target", 7: "replace-cancelled-runtime-candidate",
    8: "discard-prepared-runtime-candidate", 9: "begin-destructive-activation",
    10: "abort-destructive-activation", 11: "record-previous-surface",
    12: "fail-pending", 13: "fail-destructive-activation", 14: "restore-active",
    15: "fail-restoration",
}


def read_trace(path):
    durable_path = Path(str(path) + ".flightbin")
    if durable_path.exists():
        data = durable_path.read_bytes()
        if len(data) < 40:
            raise ValueError("durable flight recorder header is truncated")
        magic, version, record_bytes, capacity, session, attempted = struct.unpack_from(
            "<8sIIQQQ", data, 0)
        if magic != b"KODIFLT1" or version not in (1, 2, 3, 4) or record_bytes != 136:
            raise ValueError("unsupported durable flight recorder format")
        header_bytes = {1: 40, 2: 64, 3: 72, 4: 80}[version]
        if len(data) != header_bytes + capacity * record_bytes:
            raise ValueError("durable flight recorder file size does not match its header")
        overwritten = None
        write_failures = None
        profile = "FULL"
        profile_valid = True
        filtered = 0
        selected = attempted
        highest_occupancy = None
        if version == 2:
            (magic, version, record_bytes, capacity, session, attempted, overwritten,
             write_failures, profile_code, profile_valid_code) = struct.unpack_from(
                 "<8sIIQQQQQII", data, 0)
            profile = {0: "FULL", 1: "CLOCK_CADENCE", 2: "VULKAN_PRESENTATION",
                       3: "SHUTDOWN_OWNERSHIP", 4: "SLOT_ADMISSION",
                       5: "OWNER_PROGRESS", 6: "RENDERER_COMPARISON",
                       7: "GUI_NAVIGATION"}.get(profile_code, "UNKNOWN")
            profile_valid = profile_valid_code == 1
        elif version == 3:
            (magic, version, record_bytes, capacity, session, attempted, overwritten,
             write_failures, filtered, profile_code, profile_valid_code) = struct.unpack_from(
                 "<8sIIQQQQQQII", data, 0)
            profile = {0: "FULL", 1: "CLOCK_CADENCE", 2: "VULKAN_PRESENTATION",
                       3: "SHUTDOWN_OWNERSHIP", 4: "SLOT_ADMISSION",
                       5: "OWNER_PROGRESS", 6: "RENDERER_COMPARISON",
                       7: "GUI_NAVIGATION", 8: "VIDEO_QUALIFICATION",
                       9: "AV_STARTUP_QUALIFICATION", 10: "GUI_CAUSALITY"}.get(profile_code, "UNKNOWN")
            profile_valid = profile_valid_code == 1
        elif version == 4:
            (magic, version, record_bytes, capacity, session, selected, overwritten,
             write_failures, filtered, highest_occupancy, profile_code,
             profile_valid_code) = struct.unpack_from("<8sIIQQQQQQQII", data, 0)
            attempted = selected + filtered
            profile = {0: "FULL", 1: "CLOCK_CADENCE", 2: "VULKAN_PRESENTATION",
                       3: "SHUTDOWN_OWNERSHIP", 4: "SLOT_ADMISSION",
                       5: "OWNER_PROGRESS", 6: "RENDERER_COMPARISON",
                       7: "GUI_NAVIGATION", 8: "VIDEO_QUALIFICATION",
                       9: "AV_STARTUP_QUALIFICATION", 10: "GUI_CAUSALITY"}.get(profile_code, "UNKNOWN")
            profile_valid = profile_valid_code == 1
        events = []
        for slot in range(capacity):
            values = struct.unpack_from("<QQQHHHH12QQ", data,
                                        header_bytes + slot * record_bytes)
            sequence, mono_ns, thread, component, event, result, reason = values[:7]
            facts = list(values[7:19])
            stamp = values[19]
            # Empty, in-progress, and torn slots are not evidence. The attempted counter
            # still includes their sequence, so loss remains explicit in the derived header.
            if stamp < 2 or stamp & 1 or stamp != sequence * 2 + 2:
                continue
            events.append({"seq": sequence, "mono_ns": mono_ns, "thread": thread,
                           "component": component, "event": event, "result": result,
                           "reason": reason, "facts": facts})
        recorded = len(events)
        dropped = (max(0, attempted - recorded) if version == 1 else
                   max(0, (selected if version == 4 else attempted) - recorded - (overwritten or 0)))
        header = {"schema": version, "session": session, "capacity": capacity,
                  "recorded": recorded, "dropped": dropped,
                  "uncommitted": dropped,
                  "attempted": attempted, "overwritten": overwritten,
                  "selected": selected, "highest_occupancy": highest_occupancy,
                  "write_failures": write_failures, "filtered": filtered, "profile": profile,
                  "profile_valid": profile_valid,
                  "capture_source": "shared_mmap_after_process_exit"}
    else:
        with path.open(encoding="utf-8") as source:
            header = json.loads(next(source))
            if header.get("schema") not in (1, 2, 3, 4):
                raise ValueError(f"unsupported recorder schema: {header.get('schema')}")
            header.setdefault("profile", "FULL")
            header.setdefault("profile_valid", True)
            header.setdefault("overwritten", None)
            header.setdefault("write_failures", None)
            header.setdefault("filtered", 0)
            header.setdefault("selected", header.get("attempted", 0))
            header.setdefault("uncommitted", header.get("dropped", 0))
            events = [json.loads(line) for line in source if line.strip()]
    events.sort(key=lambda e: (e["mono_ns"], e["seq"]))
    return header, events


def write_csv(path, rows, fields):
    with path.open("w", newline="", encoding="utf-8") as output:
        writer = csv.DictWriter(output, fieldnames=fields, extrasaction="ignore")
        writer.writeheader()
        writer.writerows(rows)


def build_renderer_comparison_timeline(events):
    """Export only the shared RenderManager and EGL/Wayland comparison boundaries.

    This is intentionally an event export, not a cross-run clock join: host monotonic
    origins and source counters are local to each process. Pairing is exact within a run.
    """
    rows = []
    begins = defaultdict(deque)
    for event in events:
        component = event["component"]
        reason = event["reason"]
        facts = event["facts"]
        row = {
            "seq": event["seq"], "mono_ns": event["mono_ns"],
            "thread": event["thread"], "component": component,
            "event": event["event"], "result": event["result"], "reason": reason,
            "kind": "", "source_epoch": "", "source_sequence": "",
            "timeline_generation": "", "slot_index": "", "slot_generation": "",
            "pts_dvd_time": "", "ticket_authority_generation": "", "ticket": "",
            "renderer_generation": "", "application_iteration": "",
            "duration_ns": "", "opportunity_id": "", "callback_generation": "",
            "feedback_id": "", "rendered": "", "callback_ready": "",
            "physical_allowed": "", "admission": "", "surface_generation": "",
            "feedback_result": "", "presented_timestamp_ns": "",
            "refresh_interval_ns": "", "compositor_sequence": "",
            "feedback_authority_bound": "", "feedback_authority_id": "",
            "callback_arrival_mono_ns": "",
            "raw_facts": ":".join(str(value) for value in facts),
        }
        if component == 1 and reason in (360, 361):
            key = tuple(facts[index] for index in (0, 1, 2, 3, 4, 6, 7, 8, 11))
            row.update({
                "kind": "backend_render_begin" if reason == 360 else "backend_render_end",
                "source_epoch": facts[0], "source_sequence": facts[1],
                "timeline_generation": facts[2], "slot_index": facts[3],
                "slot_generation": facts[4],
                "pts_dvd_time": struct.unpack("<d", struct.pack("<Q", facts[5]))[0],
                "ticket_authority_generation": facts[6], "ticket": facts[7],
                "renderer_generation": facts[8],
                "application_iteration": facts[11],
            })
            if reason == 360:
                begins[key].append((event["mono_ns"], row))
                rows.append(row)
            else:
                start = begins[key].popleft() if begins[key] else None
                if start is not None:
                    start_ns, start_row = start
                    start_row["kind"] = "backend_render_span"
                    start_row["duration_ns"] = event["mono_ns"] - start_ns
                    start_row["result"] = event["result"]
                else:
                    row["kind"] = "backend_render_end_unmatched"
                    rows.append(row)
        elif component == 6 and reason in (362, 363):
            row.update({
                "kind": "egl_present_decision" if reason == 362 else "egl_present_result",
                "opportunity_id": facts[0], "application_iteration": facts[1],
                "callback_generation": facts[2], "feedback_id": facts[3],
                "rendered": facts[4], "callback_ready": facts[5],
                "physical_allowed": facts[6], "admission": facts[7],
                "surface_generation": facts[8], "source_epoch": facts[9],
                "source_sequence": facts[10], "timeline_generation": facts[11],
            })
            rows.append(row)
        elif component == 6 and reason in (364, 365):
            presented = reason == 364
            row.update({
                "kind": "wayland_feedback_presented" if presented else "wayland_feedback_discarded",
                "feedback_id": facts[0], "feedback_authority_bound": facts[1],
                "feedback_authority_id": facts[2],
                "presented_timestamp_ns": facts[3] if presented else "",
                "refresh_interval_ns": facts[4] if presented else "",
                "compositor_sequence": facts[5] if presented else "",
                "callback_arrival_mono_ns": facts[9] if presented else facts[3],
                "surface_generation": facts[10] if presented else facts[9],
                "opportunity_id": facts[11] if presented else facts[10],
                "feedback_result": "PRESENTED" if presented else "DISCARDED",
            })
            rows.append(row)
    for pending in begins.values():
        for _, row in pending:
            row["kind"] = "backend_render_begin_unmatched"
    return rows


def build_invariants(events):
    findings = []
    by_frame = defaultdict(list)
    for e in events:
        f = e["facts"]
        if (e["component"] == 1 and e["reason"] not in (30, 31) and
                e["event"] in (1, 12, 10) and (f[0] or f[1] or f[2])):
            by_frame[(f[0], f[1], f[2], f[3], f[4])].append(e)
    for identity, records in by_frame.items():
        admissions = [e for e in records if e["event"] == 1]
        transitions = [e for e in records if e["event"] in (12, 10)]
        if admissions and not transitions:
            findings.append({"status": "OBSERVED", "invariant": "ADMITTED_FRAME_WITHOUT_SLOT_TRANSITION",
                             "event_refs": [e["seq"] for e in admissions], "identity": identity})
        elif transitions and transitions[-1]["event"] != 10:
            findings.append({"status": "OPEN_AT_CAPTURE_END",
                             "invariant": "FRAME_SLOT_NOT_TERMINAL_AT_CAPTURE_END",
                             "event_refs": [transitions[-1]["seq"]], "identity": identity})

    renderer_t = [e for e in events if e["component"] == 2 and e["event"] == 4]
    rm_t = {(e["facts"][0], e["facts"][1], e["facts"][2], e["facts"][3], e["facts"][4])
            for e in events if e["component"] == 1 and e["event"] == 4 and e["reason"] == 1}
    for e in renderer_t:
        f = e["facts"]
        key = (f[0], f[1], f[2], f[3], f[4])
        if key not in rm_t:
            findings.append({"status": "OBSERVED", "invariant": "RENDERER_T_WITHOUT_RM_T_PUBLICATION",
                             "event_refs": [e["seq"]], "identity": key})

    # reason=100 identifies the low-level vkQueuePresentKHR result, whose facts are
    # surface/swapchain/image/serial rather than source-frame identities.
    # Kodi's WinSystem disposition is the authoritative source-frame observation boundary:
    # 110 is the PQ path and 111 is another native presenter route. Lower-level swapchain
    # records (including reason=100 vkQueuePresentKHR) intentionally carry no source identity.
    presenter = [e for e in events if e["component"] == 6 and e["reason"] in (110, 111)]
    completed_outputs = [e for e in events if e["component"] == 5 and e["event"] == 4]
    submitted_sources = {(e["facts"][0], e["facts"][1], e["facts"][2]) for e in presenter
                         if e["event"] == 3 and e["facts"][0] != 0}
    for e in completed_outputs:
        f = e["facts"]
        if f[0] and (f[0], f[1], f[2]) not in submitted_sources:
            findings.append({"status": "OPEN_AT_CAPTURE_END",
                             "invariant": "COMPLETED_PQ_OUTPUT_NOT_SEEN_IN_NATIVE_SUBMIT",
                             "event_refs": [e["seq"]], "identity": (f[0], f[1], f[2], f[3], f[4])})
    for e in presenter:
        f = e["facts"]
        if e["event"] == 3 and f[7] and (f[0], f[1], f[2]) != (f[7], f[8], f[9]):
            findings.append({"status": "OBSERVED", "invariant": "STALE_SOURCE_SUBMITTED_VERSUS_SCHEDULER_CURRENT",
                             "event_refs": [e["seq"]], "output": (f[0], f[1], f[2]),
                             "scheduler_current": (f[7], f[8], f[9])})
        if e["event"] == 3 and e["reason"] == 110 and f[7] and not f[0]:
            findings.append({"status": "OBSERVED", "invariant": "SOURCELESS_OUTPUT_SUBMITTED_WHILE_VIDEO_CURRENT",
                             "event_refs": [e["seq"]], "scheduler_current": (f[7], f[8], f[9])})

    command_events = [e for e in events if e["component"] == 4]
    submitted = {e["facts"][0]: e for e in command_events
                 if e["event"] == 3 and e["facts"][0]}
    completed = {e["facts"][0] for e in command_events
                 if e["event"] == 4 and e["facts"][0]}
    for recording, event in submitted.items():
        if recording not in completed:
            findings.append({"status": "OPEN_AT_CAPTURE_END",
                             "invariant": "GPU_SUBMISSION_WITHOUT_RECORDED_COMPLETION",
                             "event_refs": [event["seq"]], "recording_id": recording,
                             "runtime_owner": event["facts"][1],
                             "runtime_generation": event["facts"][2]})
    for e in command_events:
        if e["event"] in (1, 3) and e["facts"][1] == 0:
            findings.append({"status": "OBSERVED", "invariant": "COMMAND_ORIGIN_UNKNOWN",
                             "event_refs": [e["seq"]], "recording_id": e["facts"][0]})

    findings.extend([
        {"status": "UNINSTRUMENTED", "invariant": name, "event_refs": []}
        for name in ("PTA_COORDINATOR_DISAGREEMENT",
                     "RESOURCE_FREE_BEFORE_GPU_OR_WSI_TERMINAL", "UNCHANGED_CONTRACT_COORDINATOR_CHURN",
                     "MISSING_EVENT_NOTIFICATION", "AUDIO_VIDEO_CLOCK_CAUSALITY",
                     "PIXEL_CONTENT_OR_COLOR_TRANSFORM_VALIDITY")
    ])
    return findings


def build_frame_pipeline(events):
    """Join only source-bearing production observations; leave missing stages blank."""
    frames = defaultdict(dict)
    submissions = {}
    selected_output_by_feedback = {}
    feedback = {}
    scheduler_changes = []
    presentation_boundaries = []
    previous_scheduler_source = None

    def source_key(event):
        f = event["facts"]
        if (event["component"] == 15 and event["event"] == 12 and
                event["reason"] == 49 and len(f) >= 9):
            key = tuple(f[6:9])
            return key if key[0] else None
        key = tuple(f[:3])
        return key if key[0] else None

    for e in events:
        c, op, reason, f = e["component"], e["event"], e["reason"], e["facts"]
        if c == 6 and reason in (110, 111) and op in (3, 5, 6):
            presentation_boundaries.append(e["mono_ns"])
        if c == 1 and op == 12 and reason in (30, 31) and (f[0] or f[1] or f[2]):
            stage_map = (RENDER_MANAGER_SUBMISSION_STAGES if reason == 31 else
                         RENDER_MANAGER_SUBMISSION_STAGES_LEGACY)
            stage_name = stage_map.get(e["result"])
            if stage_name:
                frames[tuple(f[:3])].setdefault(stage_name, e["mono_ns"])
        if c == 1 and op == 2 and reason == 10:
            scheduler_source = tuple(f[:3])
            if scheduler_source != previous_scheduler_source:
                scheduler_changes.append((e["mono_ns"], scheduler_source))
                previous_scheduler_source = scheduler_source
        is_source_observation = (
            (c == 1 and op == 2 and reason == 0)
            or (c == 2 and op in (3, 4, 5, 6) and reason == 0)
            or (c == 15 and op == 12 and reason == 49)
            or (c == 13 and op in (1, 3, 4) and reason in (1, 2, 3))
            or (c == 5 and ((op == 3 and reason == 0) or (op == 4 and reason == 1)))
            or (c == 11 and ((op == 9 and reason == 205) or (op == 2 and reason == 208)))
            or (c == 6 and reason in (110, 111) and op in (3, 5, 6))
        )
        key = source_key(e) if is_source_observation else None
        if key:
            frame = frames[key]
            # These codes are the producer-declared observations, not inferred
            # equivalents: scheduler SELECT, renderer T completion, PQ execute/
            # completion, mailbox publication and Kodi's source-bearing presenter.
            if c == 1 and op == 2 and reason == 0:
                frame.setdefault("scheduler_current_ns", e["mono_ns"])
            elif c == 2 and op == 3 and reason == 0:
                frame.setdefault("video_execution_submit_ns", e["mono_ns"])
                frame.setdefault("video_execution_submit_status", e["result"])
            elif c == 2 and op == 4 and reason == 0:
                # Component 2/event 4 is a renderer diagnostic result, not proof that the
                # exact stable producer target was promoted and eligible for downstream use.
                pass
            elif c == 15 and op == 12 and reason == 49:
                # STABLE_PROMOTION is the authoritative producer publication transition. Its
                # timestamp is host-observed readiness; it is not a GPU execution timestamp.
                frame.setdefault("video_t_ready_ns", e["mono_ns"])
                frame.setdefault("video_t_ready_event_seq", e["seq"])
                frame.setdefault("video_t_ready_observation", "HOST_STABLE_PROMOTION")
                frame.setdefault("video_t_target_generation", f[4])
                frame.setdefault("video_t_execution_context_generation", f[5])
                frame.setdefault("video_t_slot", f[9])
                frame.setdefault("video_t_slot_generation", f[10])
                frame.setdefault("video_t_work_generation", f[11])
            elif c == 2 and op in (5, 6) and reason == 0:
                frame.setdefault("video_execution_nonaccept_ns", e["mono_ns"])
                frame.setdefault("video_execution_nonaccept_event", EVENTS.get(op, "unknown"))
            elif c == 13 and op == 1 and reason in (1, 2, 3):
                frame.setdefault("composition_admission_ns", e["mono_ns"])
                frame.setdefault("composition_mode", {
                    1: "GUI_ONLY", 2: "VIDEO_GUI", 3: "VIDEO_ONLY_CONVERSION"}[reason])
            elif c == 13 and op == 3 and reason in (1, 2, 3):
                frame.setdefault("composition_submit_ns", e["mono_ns"])
            elif c == 13 and op == 4 and reason in (1, 2, 3):
                frame.setdefault("composition_complete_ns", e["mono_ns"])
            elif c == 5 and op == 3 and reason == 0:
                frame.setdefault("pq_output_submit_ns", e["mono_ns"])
            elif c == 5 and op == 4 and reason == 1:
                frame.setdefault("pq_output_complete_ns", e["mono_ns"])
            elif c == 11 and op == 9 and reason == 205:
                frame.setdefault("pq_publication_ns", e["mono_ns"])
            elif c == 11 and op == 2 and reason == 208:
                frame.setdefault("pq_selected_ns", e["mono_ns"])
                if f[11]:
                    selected_output_by_feedback[f[11]] = key
            elif c == 6 and reason in (110, 111) and op == 3:
                frame.setdefault("native_submit_ns", e["mono_ns"])
                feedback_id = f[10]
                if feedback_id:
                    submissions[feedback_id] = key
            elif c == 6 and reason in (110, 111) and op in (5, 6):
                frame.setdefault("presenter_nonaccept_ns", e["mono_ns"])
        # Callback and owner-thread consumption both carry the exact feedback ID.
        # Join PRESENTED status to the Kodi submit by that ID, never by proximity.
        if c == 6 and reason == 0 and op in (4, 5) and f[0]:
            is_callback_record = len(f) >= 10 and f[9] == 1
            if f[0] not in feedback or is_callback_record:
                feedback[f[0]] = {
                    "result": e["result"],
                    "mono_ns": f[2] if is_callback_record else e["mono_ns"],
                    "callback_event_ns": e["mono_ns"],
                    "presented_ns": f[3] if is_callback_record and f[8] else "",
                    "refresh_ns": f[4] if is_callback_record and f[8] else "",
                    "sequence": f[5] if is_callback_record and f[8] else "",
                    "flags": f[6] if is_callback_record else "",
                    "presentation_clock_id": f[7] if is_callback_record else "",
                    "timestamp_valid": bool(is_callback_record and f[8]),
                    "recorder_clock_id": f[10] if is_callback_record and len(f) > 10 else 0,
                    "presentation_clock_known": bool(is_callback_record and len(f) > 11 and f[11]),
                }

        # The source-bearing output selection occurs before ownership transfer;
        # the later submit record may intentionally have no source in older traces.
        if c == 6 and reason in (110, 111) and op == 3 and f[10] and not f[0]:
            selected_source = selected_output_by_feedback.get(f[10])
            if selected_source is not None:
                frames[selected_source].setdefault("native_submit_ns", e["mono_ns"])
                submissions[f[10]] = selected_source

    presented_sources = set()
    presented_source_counts = defaultdict(int)
    feedback_to_source = {}
    for feedback_id, record in feedback.items():
        key = submissions.get(feedback_id)
        if key is not None:
            feedback_to_source[feedback_id] = key
            if record["result"] == 0:  # NativePresentationFeedback::PRESENTED
                presented_sources.add(key)
                presented_source_counts[key] += 1
                frames[key].setdefault("presented_feedback_ns", record["mono_ns"])

    rows = []
    for key, stages in sorted(frames.items()):
        row = {"source_epoch": key[0], "source_sequence": key[1],
               "timeline_generation": key[2]}
        row.update(stages)
        intervals = (("scheduler_to_t_ns", "scheduler_current_ns", "video_t_ready_ns"),
                     ("video_execution_to_t_ready_ns", "video_execution_submit_ns",
                      "video_t_ready_ns"),
                     ("t_to_pq_submit_ns", "video_t_ready_ns", "pq_output_submit_ns"),
                     ("t_to_composition_admission_ns", "video_t_ready_ns",
                      "composition_admission_ns"),
                     ("composition_admission_to_submit_ns", "composition_admission_ns",
                      "composition_submit_ns"),
                     ("composition_submit_to_complete_ns", "composition_submit_ns",
                      "composition_complete_ns"),
                     ("composition_complete_to_pq_submit_ns", "composition_complete_ns",
                      "pq_output_submit_ns"),
                     ("present_lock_wait_ns", "submission_entry_ns",
                      "present_lock_acquired_ns"),
                     ("present_lock_held_submission_ns", "present_lock_acquired_ns",
                      "present_lock_release_boundary_ns"),
                     ("pre_lifecycle_lock_setup_ns", "present_lock_release_boundary_ns",
                      "renderer_lifecycle_lock_attempt_ns"),
                     ("renderer_lifecycle_lock_wait_ns", "renderer_lifecycle_lock_attempt_ns",
                      "renderer_lifecycle_lock_acquired_ns"),
                     ("renderer_lifecycle_lock_held_ns", "renderer_lifecycle_lock_acquired_ns",
                      "renderer_lifecycle_lock_released_ns"),
                     ("renderer_submit_call_ns", "renderer_submit_entered_ns",
                      "renderer_submit_returned_ns"),
                     ("post_lifecycle_lock_setup_ns", "renderer_lifecycle_lock_released_ns",
                      "present_lock_reacquire_attempt_ns"),
                     ("present_lock_reacquire_ns", "present_lock_reacquire_attempt_ns",
                      "present_lock_reacquired_ns"),
                     ("pq_submit_to_complete_ns", "pq_output_submit_ns",
                      "pq_output_complete_ns"),
                     ("completion_to_publication_ns", "pq_output_complete_ns",
                      "pq_publication_ns"),
                     ("publication_wait_ns", "pq_publication_ns", "pq_selected_ns"),
                     ("selection_to_native_submit_ns", "pq_selected_ns", "native_submit_ns"),
                     ("publication_to_native_submit_ns", "pq_publication_ns",
                      "native_submit_ns"),
                     ("pq_output_complete_to_native_submit_ns", "pq_output_complete_ns",
                      "native_submit_ns"),
                     ("native_submit_to_presented_ns", "native_submit_ns",
                      "presented_feedback_ns"))
        for output, start, end in intervals:
            row[output] = stages[end] - stages[start] if start in stages and end in stages else ""
            row[f"scheduler_advances_{output.removesuffix('_ns')}"] = (
                sum(start in stages and end in stages and
                    stages[start] < change_ns <= stages[end]
                    for change_ns, _ in scheduler_changes))
        has_current = "scheduler_current_ns" in stages
        has_composition = "composition_admission_ns" in stages
        row["presentation_boundaries_current_to_composition"] = (
            sum(stages["scheduler_current_ns"] < boundary <=
                stages["composition_admission_ns"] for boundary in presentation_boundaries)
            if has_current and has_composition else "")
        row["physically_presented"] = key in presented_sources
        row["presented_feedback_count"] = presented_source_counts[key]
        row["native_feedback_ids"] = ";".join(
            str(fid) for fid, source in feedback_to_source.items() if source == key)
        rows.append(row)

    return rows, {"unique_scheduler_sources": sum("scheduler_current_ns" in r for r in rows),
                  "unique_video_t_sources": sum("video_t_ready_ns" in r for r in rows),
                  "unique_pq_output_sources": sum("pq_output_complete_ns" in r for r in rows),
                  "unique_native_submitted_sources": sum("native_submit_ns" in r for r in rows),
                  "unique_presented_video_sources": len(presented_sources),
                  "repeated_presentations_after_first": sum(
                      max(0, count - 1) for count in presented_source_counts.values()),
                  "source_joined_feedback_ids": len(feedback_to_source),
                  "feedback_ids_unmatched_to_source_submit": len(set(feedback) - set(submissions)),
                  "unmatched_events_are_not_inferred": True}


def _double_from_u64(value):
    return struct.unpack("<d", struct.pack("<Q", value))[0]


def _signed_from_u64(value):
    return value - (1 << 64) if value >= (1 << 63) else value


def _percentiles(values):
    values = sorted(values)
    if not values:
        return {name: "" for name in ("p50", "p90", "p95", "p99", "max")}

    def percentile(p):
        index = (len(values) - 1) * p
        low = math.floor(index)
        high = math.ceil(index)
        if low == high:
            return values[low]
        return values[low] + (values[high] - values[low]) * (index - low)

    return {"p50": percentile(.50), "p90": percentile(.90), "p95": percentile(.95),
            "p99": percentile(.99), "max": values[-1]}


def build_exact_command_associations(events):
    """Return independently qualified command associations; never join by time/owner alone.

    C2A uses direct command-instance fields. Supplemental composition associations
    join a composition completion token to its exact command marker; texture uploads
    require a positive pending-binding admission carrying the command instance.
    """
    records = defaultdict(list)
    comp_tokens = defaultdict(list)
    marker_tokens = defaultdict(list)
    texture_positive = defaultdict(list)
    texture_lifecycle = defaultdict(list)

    def add(command, stage, evidence, identity, status=None):
        if command in (None, 0, ""):
            return
        records[(int(command), stage)].append((evidence, tuple(identity), status))

    for e in events:
        c, v, r, result, f = e['component'], e['event'], e['reason'], e['result'], e['facts']
        if c == 21 and v == 3 and r == 27 and result == 1 and len(f) >= 10:
            # GUI_APPLICATION / GUI_TARGET_WORK_SUBMITTED: facts[9] is recording ID.
            add(f[9], 'GUI_TARGET_COMMAND', 'GUI_TARGET_WORK_SUBMITTED',
                (f[0], f[1], f[2], f[3], f[4], f[5], f[6], f[7], f[8], f[9]))
        if c == 24 and v == 3 and r == 11 and result == 1 and len(f) >= 12:
            # SDR_OUTPUT_LIFECYCLE: facts[2] is the exact recording ID.
            add(f[2], 'SDR_OUTPUT_COMMAND', 'SDR_OUTPUT_SUBMITTED',
                (f[0], f[1], f[2], f[3], f[4], f[5], f[6], f[7], f[8], f[9], f[10], f[11]))
        if c == 13 and v == 12 and r == 3 and len(f) >= 12:
            # Existing FP16 qualified composition association.
            add(f[6], 'FP16_COMPOSITION_COMMAND', 'FP16_COMPOSITION_SUBMITTED',
                (f[0], f[1], f[2], f[3], f[4], f[6], f[7], f[8], f[9], f[10], f[11]))
        if c == 17 and r == 14 and len(f) >= 12 and f[1] == 11:
            # Fused composition/output is one exact command stage. The stage record carries
            # the command, execution context, queue, slot, completion token and marker sequence.
            stage = 'FUSED_COMPOSITION_OUTPUT_COMMAND'
            identity = tuple(f[:12])
            if v == 3 and result == 0:
                add(f[0], stage, 'FUSED_COMPOSITION_OUTPUT_SUBMITTED', identity)
            elif v == 5:
                add(f[0], stage, 'FUSED_COMPOSITION_OUTPUT_REJECTED', identity, 'REJECTED')
        if c == 13 and v == 3 and r in (1, 2, 3) and result == 0 and len(f) >= 11:
            # Composition submit key uses owner/runtime/context/exact timeline value.
            key = (f[7], f[8], f[9], f[10])
            comp_tokens[key].append(e)
        if c == 17 and v == 9 and r == 10 and result == 0 and len(f) >= 11:
            # COMMAND_MARKER_BINDING: owner/runtime/context/value and exact command.
            key = (f[9], f[10], f[8], f[4])
            marker_tokens[key].append(e)
        if c == 9 and v == 12 and r == 263 and result == 1 and len(f) >= 6:
            texture_positive[f[5]].append(e)
        if c == 9 and v == 12 and r == 262 and len(f) >= 12:
            texture_lifecycle[f[11]].append(e)

    token_status = {}
    for key in set(comp_tokens) | set(marker_tokens):
        comps, markers = comp_tokens.get(key, []), marker_tokens.get(key, [])
        if len(comps) != 1 or len(markers) != 1:
            join_status = 'AMBIGUOUS' if comps and markers else 'MISSING_EVIDENCE'
            token_status[key] = join_status
            for marker_event in markers:
                mf = marker_event['facts']
                add(mf[2], 'VULKAN_COMPOSITION_COMMAND', 'AMBIGUOUS_COMPOSITION_TOKEN_JOIN',
                    key + (marker_event['seq'], mf[2]), join_status)
            continue
        ce, me = comps[0], markers[0]
        # The values in this key are the shared exact runtime/context/token identity.
        # Also require the marker's source command and queue token to be nonzero.
        mf = me['facts']
        if not mf[2] or not mf[4] or not mf[1]:
            token_status[key] = 'MISSING_EVIDENCE'
            continue
        add(mf[2], 'VULKAN_COMPOSITION_COMMAND', 'COMPOSITION_TOKEN_TO_COMMAND_MARKER',
            key + (mf[1], mf[2], mf[3], mf[4], mf[5], mf[6], mf[7], mf[8]))
        token_status[key] = 'EXACT'

    for command, positives in texture_positive.items():
        if len(positives) != 1:
            # Repeated/conflicting positive admissions are not evidence of one instance.
            for positive in positives:
                add(command, 'GUI_TEXTURE_UPLOAD_COMMAND', 'AMBIGUOUS_BINDING_ADMISSION',
                    (positive['seq'], command), 'AMBIGUOUS')
            continue
        positive = positives[0]
        # A matching lifecycle row corroborates identity but is optional in older captures.
        corroborating = [e for e in texture_lifecycle.get(command, [])
                         if len(e['facts']) >= 12 and e['facts'][11] == command]
        f = positive['facts']
        if len(f) >= 11:
            add(command, 'GUI_TEXTURE_UPLOAD_COMMAND', 'POSITIVE_BINDING_ADMISSION',
                (f[0], f[1], f[2], f[3], f[4], command, f[6], f[7], f[8], f[9], f[10],
                 bool(corroborating)))

    result = {}
    for (command, stage), items in records.items():
        identities = {identity for _, identity, _ in items}
        evidence = sorted({item[0] for item in items})
        forced_status = {status for _, _, status in items if status}
        if 'AMBIGUOUS' in forced_status or len(identities) != 1:
            status = 'AMBIGUOUS'
        elif 'MISSING_EVIDENCE' in forced_status:
            status = 'MISSING_EVIDENCE'
        else:
            status = 'EXACT'
        result.setdefault(command, []).append({
            'stage': stage, 'status': status,
            'evidence': '|'.join(evidence),
            'identity': next(iter(identities)) if len(identities) == 1 else (),
            'association_count': len(items),
        })
    return result


VULKAN_COMMAND_STAGE_NAMES = {
    1: 'COMPOSITION',
    2: 'GUI_FRAME_TARGET',
    3: 'GUI_OFFSCREEN_DRAW',
    4: 'GUI_TEXTURE_UPLOAD',
    5: 'GUI_PIXEL_PROBE',
    6: 'SDR_OUTPUT',
    7: 'PQ_OUTPUT',
    8: 'NATIVE_PRESENTATION',
    9: 'OFFSCREEN_TARGET',
    10: 'OFFSCREEN_DRAW',
    11: 'FUSED_COMPOSITION_OUTPUT',
}


def build_typed_command_stage_rows(events, gpu_timestamp_rows):
    """Join central command-stage events to exact command instances and timing rows.

    Only successful COMMAND_STAGE_ASSOCIATION submissions qualify. Rejected submissions,
    unclassified stages, conflicts, and commands with missing event evidence stay explicit.
    """
    evidence = defaultdict(list)
    for event in events:
        if event['component'] != 17 or event['reason'] != 14 or len(event['facts']) < 12:
            continue
        facts = event['facts']
        command = int(facts[0])
        if not command:
            continue
        stage_id = int(facts[1])
        stage_name = VULKAN_COMMAND_STAGE_NAMES.get(stage_id, 'UNCLASSIFIED')
        identity = tuple(facts[:10]) + (int(facts[10]), int(facts[11]))
        if event['event'] == 3 and event['result'] == 0:
            disposition = 'SUBMITTED'
        elif event['event'] == 5:
            disposition = 'REJECTED'
        else:
            disposition = 'INVALID_ASSOCIATION_EVENT'
        evidence[command].append({
            'seq': event['seq'], 'mono_ns': event['mono_ns'], 'stage_id': stage_id,
            'stage': stage_name, 'disposition': disposition, 'identity': identity,
            'owner_identity': facts[2], 'runtime_generation': facts[3],
            'execution_context_generation': facts[4], 'queue_sequence': facts[5],
            'slot': facts[6], 'queue_family': facts[7], 'queue_index': facts[8],
            'queue_handle': facts[9], 'completion_value': facts[10],
            'marker_sequence': facts[11],
        })

    gpu_by_command = {int(row['command_instance']): row for row in gpu_timestamp_rows}
    result = []
    for command in sorted(set(evidence) | set(gpu_by_command)):
        records = evidence.get(command, [])
        gpu = gpu_by_command.get(command, {})
        identities = {record['identity'] for record in records}
        submitted = [record for record in records if record['disposition'] == 'SUBMITTED']
        rejected = [record for record in records if record['disposition'] == 'REJECTED']
        if len(records) > 1 and (len(identities) != 1 or len(submitted) > 1 or rejected):
            status = 'AMBIGUOUS'
            chosen = records[0]
        elif rejected and not submitted:
            status, chosen = 'REJECTED', records[0]
        elif submitted:
            chosen = submitted[0]
            status = 'UNCLASSIFIED' if chosen['stage_id'] == 0 or chosen['stage'] == 'UNCLASSIFIED' else 'EXACT'
        elif records:
            status, chosen = 'INVALID_ASSOCIATION_EVENT', records[0]
        else:
            status, chosen = 'MISSING_EVIDENCE', {}
        result.append({
            'command_instance': command,
            'stage': chosen.get('stage', ''), 'stage_id': chosen.get('stage_id', ''),
            'association_status': status, 'association_seq': chosen.get('seq', ''),
            'submit_mono_ns': chosen.get('mono_ns', gpu.get('host_submit_observation_ns', '')),
            'owner_identity': chosen.get('owner_identity', ''),
            'runtime_generation': chosen.get('runtime_generation', ''),
            'execution_context_generation': chosen.get('execution_context_generation',
                                                        gpu.get('context_generation', '')),
            'queue_sequence': chosen.get('queue_sequence', gpu.get('queue_sequence', '')),
            'slot': chosen.get('slot', gpu.get('command_slot', '')),
            'queue_handle': chosen.get('queue_handle', gpu.get('queue_handle', '')),
            'queue_family': chosen.get('queue_family', gpu.get('queue_family', '')),
            'queue_index': chosen.get('queue_index', gpu.get('queue_index', '')),
            'completion_value': chosen.get('completion_value', gpu.get('completion_value', '')),
            'marker_sequence': chosen.get('marker_sequence', ''),
            'gpu_timing_status': gpu.get('gpu_timing_status', 'NO_GPU_TIMESTAMP_ROW'),
            'gpu_command_duration_ns': gpu.get('gpu_command_duration_ns', ''),
        })
    return result


def build_typed_stage_coverage(stage_rows):
    coverage = []
    for stage_id, stage in sorted(VULKAN_COMMAND_STAGE_NAMES.items()):
        rows = [row for row in stage_rows if row['stage'] == stage]
        exact = [row for row in rows if row['association_status'] == 'EXACT']
        matched = [row for row in exact if row['gpu_timing_status'] != 'NO_GPU_TIMESTAMP_ROW']
        coverage.append({
            'stage_id': stage_id, 'stage': stage,
            'exact_submissions': len(exact),
            'ambiguous_commands': sum(row['association_status'] == 'AMBIGUOUS' for row in rows),
            'rejected_submissions': sum(row['association_status'] == 'REJECTED' for row in rows),
            'missing_evidence_commands': sum(row['association_status'] == 'MISSING_EVIDENCE'
                                             for row in rows),
            'gpu_timestamp_rows': len(matched),
            'valid_gpu_local_intervals': sum(row['gpu_timing_status'] == 'GPU_LOCAL_INTERVAL_VALID'
                                             for row in matched),
            'submissions_without_gpu_timestamp': sum(row['gpu_timing_status'] ==
                                                    'NO_GPU_TIMESTAMP_ROW' for row in exact),
        })
    coverage.append({
        'stage_id': 0, 'stage': 'UNCLASSIFIED',
        'exact_submissions': sum(row['association_status'] == 'UNCLASSIFIED' for row in stage_rows),
        'ambiguous_commands': sum(row['association_status'] == 'AMBIGUOUS' and
                                  row['stage_id'] == 0 for row in stage_rows),
        'rejected_submissions': sum(row['association_status'] == 'REJECTED' and
                                    row['stage_id'] == 0 for row in stage_rows),
        'missing_evidence_commands': sum(row['association_status'] == 'MISSING_EVIDENCE' and
                                         row['stage_id'] == 0 for row in stage_rows),
        'gpu_timestamp_rows': sum(row['association_status'] == 'UNCLASSIFIED' and
                                  row['gpu_timing_status'] != 'NO_GPU_TIMESTAMP_ROW'
                                  for row in stage_rows),
        'valid_gpu_local_intervals': sum(row['association_status'] == 'UNCLASSIFIED' and
                                         row['gpu_timing_status'] == 'GPU_LOCAL_INTERVAL_VALID'
                                         for row in stage_rows),
        'submissions_without_gpu_timestamp': 0,
    })
    missing_stage = [row for row in stage_rows
                     if row['association_status'] == 'MISSING_EVIDENCE' and row['stage_id'] == '']
    coverage.append({
        'stage_id': -1, 'stage': 'NO_STAGE_EVIDENCE',
        'exact_submissions': 0, 'ambiguous_commands': 0, 'rejected_submissions': 0,
        'missing_evidence_commands': len(missing_stage), 'gpu_timestamp_rows': 0,
        'valid_gpu_local_intervals': 0, 'submissions_without_gpu_timestamp': 0,
    })
    return coverage


def build_typed_stage_timing_summary(stage_rows, playback_segments):
    groups = defaultdict(list)
    for row in stage_rows:
        if row['association_status'] != 'EXACT' or row['gpu_timing_status'] != 'GPU_LOCAL_INTERVAL_VALID':
            continue
        at = row['submit_mono_ns']
        phases = []
        if at not in ('', None):
            phases = [segment['state'].upper() for segment in playback_segments
                      if segment.get('start_mono_ns') not in ('', None) and
                      segment.get('end_mono_ns') not in ('', None) and
                      int(segment['start_mono_ns']) <= int(at) < int(segment['end_mono_ns'])]
        phase = phases[0] if len(phases) == 1 else (
            'AMBIGUOUS_SUBMIT_PHASE' if len(phases) > 1 else 'UNKNOWN_SUBMIT_PHASE')
        groups[(row['stage'], phase)].append(float(row['gpu_command_duration_ns']))
    summary = []
    for (stage, phase), durations in sorted(groups.items()):
        p = _percentiles(durations)
        summary.append({
            'stage': stage, 'submit_phase': phase, 'command_count': len(durations),
            'aggregate_command_duration_ns_may_overlap': sum(durations),
            'median_ns': p['p50'], 'p95_ns': p['p95'], 'p99_ns': p['p99'],
            'maximum_ns': p['max'],
            'scope': 'GPU_LOCAL_WHOLE_COMMAND; PHASE_IS_HOST_SUBMIT_STATE; SUM_IS_NOT_UTILIZATION',
        })
    return summary


def build_gpu_execution_overlap(rows):
    """Adjacent same-queue overlap, only in a common, wrap-disambiguated GPU clock."""
    queues = defaultdict(list)
    for row in rows:
        if row.get('gpu_timing_status') == 'GPU_LOCAL_INTERVAL_VALID' and row.get('queue_sequence') != '':
            key = (row.get('queue_handle'), row.get('queue_family'), row.get('queue_index'),
                   row.get('context_generation'), row.get('timestamp_valid_bits'),
                   row.get('timestamp_period_ns'))
            queues[key].append(row)
    result = []
    for key, items in queues.items():
        items.sort(key=lambda row: int(row['queue_sequence']))
        for previous, current in zip(items, items[1:]):
            bits = int(current['timestamp_valid_bits'])
            mask = (1 << bits) - 1
            ticks = (int(current['timestamp_start']) - int(previous['timestamp_start'])) & mask
            half = 1 << (bits - 1)
            d0 = float(previous['gpu_command_duration_ns'])
            d1 = float(current['gpu_command_duration_ns'])
            status, overlap = 'ORDER_OR_WRAP_AMBIGUOUS', ''
            if ticks < half:
                delta = ticks * float(current['timestamp_period_ns'])
                if delta < d0:
                    status, overlap = 'START_INTERVALS_OVERLAP', d0 - delta
                else:
                    status, overlap = 'NO_START_INTERVAL_OVERLAP', 0.0
            result.append({
                'queue_handle': key[0], 'queue_family': key[1], 'queue_index': key[2],
                'context_generation': key[3], 'previous_command_instance': previous['command_instance'],
                'command_instance': current['command_instance'], 'previous_duration_ns': d0,
                'duration_ns': d1, 'overlap_ns': overlap, 'overlap_status': status,
                'scope': 'ADJACENT_COMMAND_INTERVALS_SAME_QUEUE_GPU_CLOCK_NOT_UTILIZATION',
            })
    return result


def build_gpu_execution_stage_summaries(rows, playback_segments):
    """Summarize command intervals by exact association and host-submit playback phase."""
    groups = defaultdict(list)
    for row in rows:
        if row.get('gpu_timing_status') != 'GPU_LOCAL_INTERVAL_VALID':
            continue
        duration = float(row['gpu_command_duration_ns'])
        at = row.get('host_submit_observation_ns')
        phase = 'UNKNOWN_SUBMIT_PHASE'
        if at not in ('', None):
            matches = [segment['state'] for segment in playback_segments
                       if segment.get('start_mono_ns') not in ('', None) and
                       segment.get('end_mono_ns') not in ('', None) and
                       int(segment['start_mono_ns']) <= int(at) < int(segment['end_mono_ns'])]
            if len(matches) == 1:
                phase = matches[0].upper()
            elif len(matches) > 1:
                phase = 'AMBIGUOUS_SUBMIT_PHASE'
        stages = [stage for stage in row.get('all_exact_association_stages', '').split('|') if stage]
        if not stages:
            stage = row.get('measurement_scope') or 'UNKNOWN_COMMAND'
            stages = ['UNRESOLVED' if stage == 'UNKNOWN_COMMAND' else stage]
        # Stage strata may overlap by design (FP16 is a qualified subset of composition).
        for stage in stages:
            groups[(stage, phase)].append(duration)
    summaries = []
    for (stage, phase), values in sorted(groups.items()):
        p = _percentiles(values)
        summaries.append({
            'stage': stage, 'submit_phase': phase, 'command_count': len(values),
            'aggregate_command_duration_ns_may_overlap': sum(values),
            'median_ns': p['p50'], 'p95_ns': p['p95'], 'p99_ns': p['p99'],
            'maximum_ns': p['max'],
            'scope': 'GPU_LOCAL_WHOLE_COMMAND; PHASE_IS_HOST_SUBMIT_STATE; SUM_IS_NOT_UTILIZATION',
        })
    return summaries


def build_gpu_exact_attribution_coverage(events, gpu_timestamp_rows):
    associations = build_exact_command_associations(events)
    timestamp_by_command = {int(row['command_instance']): row for row in gpu_timestamp_rows}
    stages = ('GUI_TARGET_COMMAND', 'SDR_OUTPUT_COMMAND', 'FP16_COMPOSITION_COMMAND',
              'FUSED_COMPOSITION_OUTPUT_COMMAND', 'VULKAN_COMPOSITION_COMMAND',
              'GUI_TEXTURE_UPLOAD_COMMAND')
    has_fused = any(item['stage'] == 'FUSED_COMPOSITION_OUTPUT_COMMAND' and
                    item['status'] == 'EXACT'
                    for items in associations.values() for item in items)
    output = []
    for stage in stages:
        commands = {command for command, items in associations.items()
                    if any(item['stage'] == stage and item['status'] == 'EXACT' for item in items)}
        ambiguous = {command for command, items in associations.items()
                     if any(item['stage'] == stage and item['status'] == 'AMBIGUOUS' for item in items)}
        missing = {command for command, items in associations.items()
                   if any(item['stage'] == stage and item['status'] == 'MISSING_EVIDENCE' for item in items)}
        matched = commands & set(timestamp_by_command)
        output.append({
            'stage': stage, 'exact_association_commands': len(commands),
            'ambiguous_commands': len(ambiguous), 'missing_evidence_commands': len(missing),
            'commands_with_gpu_timestamp_row': len(matched),
            'valid_gpu_local_intervals': sum(timestamp_by_command[c]['gpu_timing_status'] ==
                                             'GPU_LOCAL_INTERVAL_VALID' for c in matched),
            'associated_commands_without_timestamp_row': len(commands - set(timestamp_by_command)),
            'capture_completeness': 'COMPLETE' if len(commands) == len(matched) and not ambiguous and not missing
                                    else 'INCOMPLETE_OR_AMBIGUOUS',
            'applicability': 'NOT_REQUIRED_FUSED_PATH' if
                             stage == 'FP16_COMPOSITION_COMMAND' and has_fused and
                             not (commands or ambiguous or missing) else
                             'APPLICABLE',
        })
    return output


def build_source_gpu_timing(events):
    """Exact command joins. GPU-local intervals never imply a CPU/GPU clock mapping."""
    exact_associations = build_exact_command_associations(events)
    headers, begins, observed, bindings, conflicts, markers = {}, {}, {}, {}, set(), {}
    dispositions = defaultdict(list)
    def bind(command, identity):
        if command in bindings and bindings[command] != identity:
            conflicts.add(command)
        else:
            bindings[command] = identity
    for e in events:
        c, v, r, f = e['component'], e['event'], e['reason'], e['facts']
        if c == 1 and r == 282:
            dispositions[tuple(f[:5]) + tuple(f[6:10])].append(e)
        if c == 4 and v == 12 and e['result'] == 1:
            begins[f[0]] = e
        if c == 4 and v == 4:
            observed.setdefault(f[0], e)
        if c == 17 and r == 13:
            observed[f[0]] = e
        if c == 17 and r == 1 and v == 3 and e['result'] == 0:
            headers[f[4]] = e
        if c == 17 and r == 10 and v == 9 and e['result'] == 0:
            markers[f[2]] = e
        if c == 17 and r == 7:
            bind(f[0], (f[1], f[2], f[3], f[4], f[5], f[6], f[7], f[8], f[9], f[11],
                        {1: 'PQ_OUTPUT_COMMAND', 2: 'NATIVE_COPY_COMMAND'}.get(e['result'], 'UNKNOWN_NATIVE_COMMAND')))
        if c == 13 and r == 3 and v == 12:
            bind(f[6], (f[0], f[1], f[2], f[3], f[4], f[7], f[8], f[9], f[10], f[11],
                        'FP16_COMPOSITION_COMMAND'))
    rows = []
    for e in events:
        if e['component'] != 17 or e['reason'] != 8:
            continue
        f = e['facts']; command = f[0]; bits = f[3]
        period = struct.unpack('<f', struct.pack('<I', f[4] & 0xffffffff))[0]
        h, b, o = headers.get(command), begins.get(command), observed.get(command)
        binding = None if command in conflicts else bindings.get(command)
        status, elapsed, modulo = 'QUERY_UNAVAILABLE', '', ''
        start_available = bool(f[10]) if len(f) > 10 else None
        end_available = bool(f[11]) if len(f) > 11 else None
        if e['event'] == 4 and e['result'] == 0 and not start_available and not end_available:
            # Before WITH_AVAILABILITY was recorded, the unused fact slots were zero-filled.
            # A successful COMPLETE record therefore retains its historical interpretation,
            # but the analyser explicitly marks the availability operand as absent.
            availability_status = 'NOT_RECORDED_BY_LEGACY_QUERY'
            start_available = end_available = None
        elif e['event'] == 4 and e['result'] == 0 and start_available and end_available:
            availability_status = 'BOTH_AVAILABLE'
        elif e['event'] == 4 and e['result'] == 0:
            availability_status = 'AVAILABILITY_CONTRADICTS_COMPLETION'
        elif e['event'] == 5 and e['result'] == 0 and (
                not start_available or not end_available):
            availability_status = 'AVAILABILITY_FALSE'
        else:
            availability_status = 'QUERY_RESULT_NOT_AVAILABLE'
        if availability_status in ('AVAILABILITY_FALSE', 'AVAILABILITY_CONTRADICTS_COMPLETION'):
            status = 'QUERY_AVAILABILITY_FALSE'
        elif e['event'] == 4 and e['result'] == 0:
            status = 'INVALID_CLOCK_METADATA'
            if 0 < bits <= 64 and math.isfinite(period) and period > 0:
                mask = (1 << bits) - 1
                modulo = ((f[2] - f[1]) & mask) * period
                status = 'NO_RECORDING_LIFETIME_BOUND'
                if b:
                    lifetime = e['mono_ns'] - b['mono_ns']
                    if lifetime < 0 or lifetime >= (1 << bits) * period:
                        status = 'WRAP_COUNT_AMBIGUOUS'
                    else:
                        status, elapsed = 'GPU_LOCAL_INTERVAL_VALID', modulo
                if (h and h['facts'][7] != f[9]) or (b and b['facts'][3] != f[9]) or \
                        (binding and binding[9] != f[9]):
                    status, elapsed = 'CONTEXT_MISMATCH', ''
                if h and (h['facts'][2:4] != f[5:7] or h['facts'][8] != f[7]):
                    status, elapsed = 'QUEUE_OR_SLOT_MISMATCH', ''
                if not h:
                    status, elapsed = 'SUBMISSION_NOT_OBSERVED', ''
                if h and f[8] != h['facts'][11]:
                    # The unsynchronized Submit overload issues a separate queue marker.
                    # HEADER has token zero; COMMAND_MARKER_BINDING is the exact authority.
                    marker = markers.get(command)
                    mf = marker['facts'] if marker else None
                    exact_marker = (h['facts'][11] == 0 and mf and
                        mf[0] == h['facts'][0] and mf[2] == command and
                        mf[4] == f[8] and mf[5] == h['facts'][1] and
                        mf[6:9] == [f[5], f[6], f[9]] and
                        mf[9:11] == h['facts'][5:7])
                    if not exact_marker:
                        status, elapsed = 'COMPLETION_TOKEN_MISMATCH', ''
        associations = exact_associations.get(command, [])
        exact_assoc = [a for a in associations if a['status'] == 'EXACT']
        # Keep the pre-existing source/output scope authoritative. New execution
        # stages are exposed separately and never overwrite an FP16/PQ/native-copy bind.
        assoc_stage = ''
        if exact_assoc:
            priority = ('FP16_COMPOSITION_COMMAND', 'GUI_TARGET_COMMAND',
                        'SDR_OUTPUT_COMMAND', 'VULKAN_COMPOSITION_COMMAND',
                        'GUI_TEXTURE_UPLOAD_COMMAND')
            assoc_stage = next((stage for stage in priority
                                if any(a['stage'] == stage for a in exact_assoc)), '')
        row = {
            'seq': e['seq'], 'mono_ns': e['mono_ns'], 'command_instance': command,
            'queue_sequence': h['facts'][0] if h else '',
            'queue_handle': h['facts'][1] if h else '', 'queue_family': f[5], 'queue_index': f[6],
            'command_slot': f[7], 'completion_value': f[8], 'context_generation': f[9],
            'timestamp_start': f[1], 'timestamp_end': f[2], 'timestamp_valid_bits': bits,
            'timestamp_period_ns': period, 'gpu_modulo_interval_ns': modulo,
            'gpu_command_duration_ns': elapsed, 'query_result': e['result'],
            'timestamp_start_available': start_available if start_available is not None else '',
            'timestamp_end_available': end_available if end_available is not None else '',
            'timestamp_availability_status': availability_status,
            'timestamp_sample_event': EVENTS.get(e['event'], 'unknown'),
            'gpu_timing_status': status,
            'measurement_scope': binding[10] if binding else 'UNKNOWN_COMMAND',
            'c2a_gui_target_status': next((a['status'] for a in associations
                                           if a['stage'] == 'GUI_TARGET_COMMAND'), 'MISSING_EVIDENCE'),
            'c2a_sdr_output_status': next((a['status'] for a in associations
                                           if a['stage'] == 'SDR_OUTPUT_COMMAND'), 'MISSING_EVIDENCE'),
            'c2a_fp16_composition_status': next((a['status'] for a in associations
                                                 if a['stage'] == 'FP16_COMPOSITION_COMMAND'), 'MISSING_EVIDENCE'),
            'supplemental_attribution_stage': assoc_stage,
            'supplemental_association_status': 'EXACT' if assoc_stage else 'UNRESOLVED',
            'supplemental_association_evidence': '|'.join(a['evidence'] for a in exact_assoc
                                                           if a['stage'] == assoc_stage),
            'all_exact_association_stages': '|'.join(sorted(a['stage'] for a in exact_assoc)),
            'source_join_status': 'CONFLICTING_BINDINGS' if command in conflicts else
                                  'EXACT_COMMAND_BINDING' if binding else 'UNBOUND',
            'host_recording_observation_ns': b['mono_ns'] if b else '',
            'host_submit_observation_ns': h['mono_ns'] if h else '',
            'host_completion_observation_ns': o['mono_ns'] if o else '',
            'host_last_pending_poll_ns': o['facts'][9] if o and o['component'] == 17 else '',
            'runtime_owner': h['facts'][5] if h else '',
            'runtime_generation': h['facts'][6] if h else '',
            'clock_correlation': 'UNCALIBRATED_GPU_DOMAIN_ONLY',
            'cpu_submit_to_gpu_start_ns': '', 'gpu_end_to_host_observation_ns': '',
            'interval_contents': 'WHOLE_COMMAND_INCLUDING_BARRIERS_AND_DEPENDENCY_STALLS',
        }
        for i, field in enumerate(('source_epoch', 'source_sequence', 'timeline', 'ticket_authority',
                                    'ticket', 'target_pool', 'target_slot', 'target_slot_generation',
                                    'target_generation')):
            row[field] = binding[i] if binding else ''
        exact_dispositions = dispositions.get(tuple(binding[:9]), []) if binding else []
        row['first_exact_output_rejection_ns'] = min((e['mono_ns'] for e in exact_dispositions), default='')
        row['exact_output_rejection_reasons'] = '|'.join(str(v) for v in
                                                        sorted({e['result'] for e in exact_dispositions}))
        row['output_disposition_join'] = 'EXACT_OUTPUT_HANDLE_AND_TICKET' if exact_dispositions else 'NO_EXACT_OUTPUT_JOIN'
        row['previous_traced_command'] = ''; row['previous_end_to_start_ns'] = ''
        row['previous_gap_status'] = 'NOT_COMPARABLE'
        rows.append(row)
    queues = defaultdict(list)
    for row in rows:
        if row['queue_sequence'] != '':
            queues[(row['queue_handle'], row['queue_family'], row['queue_index'],
                    row['context_generation'])].append(row)
    for items in queues.values():
        previous = None
        for row in sorted(items, key=lambda r: int(r['queue_sequence'])):
            if previous and row['gpu_timing_status'] == previous['gpu_timing_status'] == 'GPU_LOCAL_INTERVAL_VALID' and \
                    row['timestamp_valid_bits'] == previous['timestamp_valid_bits'] and \
                    row['timestamp_period_ns'] == previous['timestamp_period_ns']:
                row['previous_traced_command'] = previous['command_instance']
                bits = row['timestamp_valid_bits']
                ticks = (row['timestamp_start'] - previous['timestamp_end']) & ((1 << bits) - 1)
                if ticks < (1 << (bits - 1)):
                    row['previous_end_to_start_ns'] = ticks * row['timestamp_period_ns']
                    row['previous_gap_status'] = 'RAW_GPU_DOMAIN_GAP_NOT_PROOF_OF_IDLE'
                else:
                    row['previous_gap_status'] = 'OVERLAP_OR_WRAP_AMBIGUOUS'
            if row['gpu_timing_status'] == 'GPU_LOCAL_INTERVAL_VALID':
                previous = row
    return rows


def build_vulkan_resource_reports(events):
    """Decode opt-in Vulkan resource records without inferring physical bandwidth."""
    resource_events = [event for event in events if event['component'] == 27]
    allocations = defaultdict(list)
    target_events = []
    command_events = []
    barrier_events = []
    copy_events = []
    presentation_barriers = []
    for event in resource_events:
        facts = event['facts']
        reason = event['reason']
        if reason in (1, 2, 3) and len(facts) >= 12:
            allocations[(facts[1], facts[0])].append(event)
        elif reason in (4, 5, 6) and len(facts) >= 12:
            target_events.append(event)
        elif reason == 7 and len(facts) >= 12:
            barrier_events.append(event)
        elif reason == 8 and len(facts) >= 12:
            copy_events.append(event)
        elif reason == 9 and len(facts) >= 10:
            command_events.append(event)
        elif reason == 10 and len(facts) >= 12:
            presentation_barriers.append(event)

    image_rows = []
    for (context_generation, image_generation), records in sorted(allocations.items()):
        records.sort(key=lambda event: (event['mono_ns'], event['seq']))
        creates = [event for event in records if event['reason'] == 1]
        terminals = [event for event in records if event['reason'] in (2, 3)]
        create = creates[0] if creates else None
        terminal = next((event for event in terminals
                         if create and event['seq'] > create['seq']), None)
        facts = create['facts'] if create else records[0]['facts']
        width, height = facts[3], facts[4]
        image_rows.append({
            'image_generation': image_generation, 'context_generation': context_generation,
            'physical_device_identity': facts[2], 'width': width, 'height': height,
            'vk_format': facts[5], 'usage_flags': facts[6],
            'vk_memory_requirements_size_bytes': facts[7], 'memory_type_bits': facts[8],
            'memory_type_index': facts[9], 'vk_image_handle': facts[10],
            'vk_device_memory_handle': facts[11],
            'allocation_seq': create['seq'] if create else '',
            'allocation_mono_ns': create['mono_ns'] if create else '',
            'terminal_seq': terminal['seq'] if terminal else '',
            'terminal_mono_ns': terminal['mono_ns'] if terminal else '',
            'host_lifetime_ns': terminal['mono_ns'] - create['mono_ns']
                if terminal and create else '',
            'terminal_status': ('DESTROYED_BY_OWNER' if terminal and terminal['reason'] == 2 else
                                'ABANDONED_DURING_DEVICE_TEARDOWN' if terminal else
                                'NO_TERMINAL_EVENT_OBSERVED'),
            'duplicate_create_events': max(0, len(creates) - 1),
            'physical_bandwidth_claim': 'NOT_MEASURED',
        })

    composition_states = {0: 'FREE', 1: 'ACQUIRED', 2: 'PENDING', 3: 'COMPLETE', 4: 'CONTAINED'}
    output_states = {0: 'FREE', 1: 'ACQUIRED', 2: 'PENDING', 3: 'COMPLETE', 4: 'RETIRING'}
    image_by_identity = {
        (row['context_generation'], row['image_generation']): row for row in image_rows
    }
    grouped_targets = defaultdict(list)
    for event in target_events:
        f = event['facts']
        key = tuple(f[:8])  # pool, slot, slot generation, target, image, owner, runtime, context
        grouped_targets[key].append(event)
    target_rows = []
    for key, records in sorted(grouped_targets.items()):
        records.sort(key=lambda event: (event['mono_ns'], event['seq']))
        reasons = {event['reason'] for event in records}
        names = composition_states if reasons == {4, 6} or 4 in reasons or 6 in reasons else output_states
        acquisitions = [event for event in records if event['event'] == 1 and
                       event['facts'][8] == 0 and event['facts'][9] == 1]
        for index, event in enumerate(records):
            f = event['facts']
            image = image_by_identity.get((f[7], f[4]))
            next_free = next((candidate for candidate in records[index + 1:]
                              if candidate['facts'][9] == 0), None)
            target_rows.append({
                'seq': event['seq'], 'mono_ns': event['mono_ns'],
                'resource_kind': 'COMPOSITION' if 4 in reasons or 6 in reasons else 'OUTPUT',
                'resource_reason': VULKAN_RESOURCE_REASONS.get(event['reason'], 'UNKNOWN'),
                'event': EVENTS.get(event['event'], 'unknown'), 'result': event['result'],
                'pool_generation': f[0], 'slot': f[1], 'slot_generation': f[2],
                'target_generation': f[3], 'image_generation': f[4],
                'runtime_owner': f[5], 'runtime_generation': f[6],
                'context_generation': f[7], 'state_before': names.get(f[8], f'UNKNOWN_{f[8]}'),
                'state_after': names.get(f[9], f'UNKNOWN_{f[9]}'),
                'image_width': image['width'] if image else '',
                'image_height': image['height'] if image else '',
                'image_vk_format': image['vk_format'] if image else '',
                'image_allocation_bytes': image['vk_memory_requirements_size_bytes'] if image else '',
                'image_fact_join': 'EXACT_CONTEXT_AND_IMAGE_GENERATION' if image else
                                   'NO_EXACT_IMAGE_FACTS',
                'completion_value': f[10], 'queue_family': f[11] >> 32,
                'queue_index': f[11] & 0xffffffff,
                'exact_target_key': ':'.join(str(value) for value in key),
                'acquire_observed_count_for_exact_target': len(acquisitions),
                'reuse_after_first_acquire': max(0, len(acquisitions) - 1),
                'acquire_to_free_ns': next_free['mono_ns'] - event['mono_ns']
                    if event in acquisitions and next_free else '',
                'lease_terminal_observation': 'FREE_OBSERVED' if next_free else
                    'NO_FREE_TRANSITION_OBSERVED' if event in acquisitions else '',
            })

    # COMMAND_RECORDING binds the reusable VkCommandBuffer to an immutable recording instance.
    # Barriers carry that VkCommandBuffer and context; the latest preceding begin for that
    # exact native handle is the only legal recording interval containing the barrier call.
    commands_by_handle = defaultdict(list)
    for event in command_events:
        f = event['facts']
        commands_by_handle[(f[1], f[5])].append(event)
    for rows in commands_by_handle.values():
        rows.sort(key=lambda event: event['seq'])

    operation_rows = []
    for event in command_events:
        f = event['facts']
        operation_rows.append({
            'seq': event['seq'], 'mono_ns': event['mono_ns'], 'operation': 'COMMAND_RECORDING',
            'command_instance': f[0], 'command_buffer_handle': f[1],
            'stage_id': f[2], 'stage': VULKAN_COMMAND_STAGE_NAMES.get(f[2], 'UNCLASSIFIED'),
            'runtime_owner': f[3], 'runtime_generation': f[4],
            'context_generation': f[5], 'slot': f[6], 'queue_family': f[7],
            'queue_index': f[8], 'source_queue_dependencies_qualified': bool(f[9]),
            'image_generation': '', 'old_layout': '', 'new_layout': '',
            'source_format': '', 'destination_format': '', 'width': '', 'height': '',
            'logical_read_bytes': '', 'logical_write_bytes': '',
            'command_identity_join': 'DIRECT_RECORDING_IDENTITY',
        })

    def latest_recording(command_buffer, context_generation, before_seq):
        candidates = [candidate for candidate in commands_by_handle.get(
            (command_buffer, context_generation), ()) if candidate['seq'] < before_seq]
        return candidates[-1] if candidates else None

    for event in barrier_events:
        f = event['facts']
        command = latest_recording(f[0], f[10], event['seq'])
        operation_rows.append({
            'seq': event['seq'], 'mono_ns': event['mono_ns'], 'operation': 'IMAGE_LAYOUT_BARRIER',
            'command_instance': command['facts'][0] if command else '',
            'command_buffer_handle': f[0], 'stage_id': command['facts'][2] if command else '',
            'stage': VULKAN_COMMAND_STAGE_NAMES.get(command['facts'][2], 'UNCLASSIFIED')
                if command else '',
            'runtime_owner': f[8], 'runtime_generation': f[9],
            'context_generation': f[10], 'slot': command['facts'][6] if command else '',
            'queue_family': command['facts'][7] if command else '',
            'queue_index': command['facts'][8] if command else '',
            'source_queue_dependencies_qualified': bool(command['facts'][9]) if command else '',
            'image_generation': f[1], 'old_layout': f[2], 'new_layout': f[3],
            'source_format': f[6], 'destination_format': f[6],
            'width': f[4], 'height': f[5], 'logical_read_bytes': '', 'logical_write_bytes': '',
            'source_stage_mask': f[11] >> 32,
            'destination_stage_mask': f[11] & 0xffffffff,
            'command_identity_join': 'EXACT_HANDLE_CONTEXT_ORDER' if command else 'NO_RECORDING_BINDING',
        })

    for event in presentation_barriers:
        f = event['facts']
        command = next((candidate for candidate in command_events
                        if candidate['facts'][0] == f[0] and candidate['seq'] < event['seq']), None)
        command_instance = command['facts'][0] if command else 0
        source_barrier = None
        if command_instance and event['result'] == 1:
            for barrier in barrier_events:
                bf = barrier['facts']
                recording = latest_recording(bf[0], bf[10], barrier['seq'])
                if (barrier['seq'] < event['seq'] and recording and
                        recording['facts'][0] == command_instance and bf[1] == f[4]):
                    source_barrier = barrier
        source_facts = source_barrier['facts'] if source_barrier else None
        width, height = f[11] >> 32, f[11] & 0xffffffff
        operation_rows.append({
            'seq': event['seq'], 'mono_ns': event['mono_ns'],
            'operation': 'PRESENTATION_IMAGE_BARRIERS', 'command_instance': command_instance,
            'command_buffer_handle': command['facts'][1] if command else '',
            'stage_id': command['facts'][2] if command else 8, 'stage': 'NATIVE_PRESENTATION',
            'runtime_owner': command['facts'][3] if command else '',
            'runtime_generation': command['facts'][4] if command else '',
            'context_generation': command['facts'][5] if command else '',
            'slot': command['facts'][6] if command else '',
            'queue_family': command['facts'][7] if command else '',
            'queue_index': command['facts'][8] if command else '',
            'source_queue_dependencies_qualified': bool(command['facts'][9]) if command else '',
            'image_generation': f[4],
            'old_layout': (f[5] if event['result'] == 2 else
                           source_facts[2] if source_facts else ''),
            'new_layout': (f[6] if event['result'] == 2 else
                           source_facts[3] if source_facts else ''),
            'destination_old_layout': f[7], 'destination_new_layout': f[8],
            'source_format': f[9], 'destination_format': f[10], 'width': width, 'height': height,
            'logical_read_bytes': '', 'logical_write_bytes': '',
            'source_barrier_join': ('DIRECT_PRESENTATION_EVENT' if event['result'] == 2 else
                                    'EXACT_COMMAND_AND_IMAGE' if source_barrier else
                                    'NO_SEPARATE_SOURCE_BARRIER_EVIDENCE'),
            'source_barrier_seq': source_barrier['seq'] if source_barrier else '',
            'command_identity_join': 'DIRECT_RECORDING_INSTANCE' if command else 'NO_RECORDING_BINDING',
        })

    logical_read_total = logical_write_total = 0
    unknown_format_copies = 0
    for event in copy_events:
        f = event['facts']
        width, height, src_fmt, dst_fmt = f[7], f[8], f[5], f[6]
        src_bpp = VULKAN_FORMAT_BYTES_PER_PIXEL.get(src_fmt)
        dst_bpp = VULKAN_FORMAT_BYTES_PER_PIXEL.get(dst_fmt)
        read_bytes = width * height * src_bpp if src_bpp else ''
        write_bytes = width * height * dst_bpp if dst_bpp else ''
        if src_bpp and dst_bpp:
            logical_read_total += read_bytes
            logical_write_total += write_bytes
        else:
            unknown_format_copies += 1
        operation_rows.append({
            'seq': event['seq'], 'mono_ns': event['mono_ns'], 'operation': 'SWAPCHAIN_IMAGE_COPY',
            'command_instance': f[0], 'command_buffer_handle': '', 'stage_id': 8,
            'stage': 'NATIVE_PRESENTATION', 'runtime_owner': f[9],
            'runtime_generation': f[10], 'context_generation': f[11], 'slot': '',
            'queue_family': '', 'queue_index': '', 'source_queue_dependencies_qualified': '',
            'image_generation': f[2], 'old_layout': '', 'new_layout': '',
            'source_format': src_fmt, 'destination_format': dst_fmt,
            'width': width, 'height': height, 'logical_read_bytes': read_bytes,
            'logical_write_bytes': write_bytes,
            'command_identity_join': 'EXACT_PRESENTATION_RECORDING_INSTANCE',
            'target_generation': f[1], 'swapchain_generation': f[3],
            'swapchain_image_index': f[4],
            'traffic_scope': 'LOGICAL_COPY_EXTENT_ONLY_NOT_PHYSICAL_BANDWIDTH',
        })

    image_rows.sort(key=lambda row: (row['allocation_mono_ns'], row['image_generation']))
    target_rows.sort(key=lambda row: (row['seq'], row['resource_kind']))
    operation_rows.sort(key=lambda row: (row['seq'], row['operation']))
    summary = {
        'image_allocation_records': len([event for event in resource_events if event['reason'] == 1]),
        'image_release_records': len([event for event in resource_events if event['reason'] == 2]),
        'image_abandon_records': len([event for event in resource_events if event['reason'] == 3]),
        'image_allocations_without_terminal_record': sum(
            row['terminal_status'] == 'NO_TERMINAL_EVENT_OBSERVED' for row in image_rows),
        'unique_images_with_memory_requirements': sum(
            bool(row['vk_memory_requirements_size_bytes']) for row in image_rows),
        'vk_memory_requirements_size_bytes_total': sum(
            row['vk_memory_requirements_size_bytes'] for row in image_rows),
        'target_transition_records': len(target_rows),
        'layout_barrier_records': len(barrier_events),
        'swapchain_copy_records': len(copy_events),
        'presentation_barrier_records': len(presentation_barriers),
        'logical_copy_read_bytes_known_formats': logical_read_total,
        'logical_copy_write_bytes_known_formats': logical_write_total,
        'copies_with_unknown_format_size': unknown_format_copies,
        'physical_memory_bandwidth': 'NOT_MEASURED',
    }
    return image_rows, target_rows, operation_rows, summary


def build_owner_operation_attribution(events):
    """Pair exact owner-operation spans with consumed notifications and deadline witnesses."""
    begins = {}
    ends = {}
    notifications = defaultdict(list)
    deadlines = defaultdict(list)
    for event in events:
        f = event['facts']
        if event['component'] == 21 and event['reason'] == 93:
            if event['event'] == 13 and len(f) >= 10:
                begins[f[4]] = event
            elif event['event'] == 14 and len(f) >= 7:
                ends[f[4]] = event
            elif event['event'] == 12 and len(f) >= 12:
                notifications[f[0]].append(event)
        elif event['component'] == 21 and event['reason'] in (90, 91) and len(f) >= 2:
            deadlines[(event['reason'], f[1])].append(event)

    rows = []
    for identity, begin in sorted(begins.items(), key=lambda pair: pair[1]['seq']):
        end = ends.get(identity)
        if not end:
            continue
        b, f = begin['facts'], end['facts']
        start_ns, finish_ns = b[2], f[2]
        cpu_start, cpu_finish = b[3], f[3]
        related = notifications.get(identity, [])
        entries = related or [None]
        for notification in entries:
            n = notification['facts'] if notification else [0] * 12
            reason = n[3] if notification else 0
            selection_deadline = b[8]
            release_deadline = b[9]
            selection_records = deadlines.get((90, selection_deadline), []) if selection_deadline else []
            release_records = deadlines.get((91, release_deadline), []) if release_deadline else []
            referenced_deadlines = [(selection_deadline, selection_records),
                                    (release_deadline, release_records)]
            active_deadlines = [(identity, records) for identity, records in referenced_deadlines
                                if identity]
            deadline_status = ('NO_DEADLINE' if not active_deadlines else
                'EXACT_DEADLINE_TIMESTAMP' if all(records for _, records in active_deadlines) else
                'DEADLINE_RECORD_NOT_FOUND')
            rows.append({
                'operation_identity': identity, 'application_iteration': b[0],
                'operation_code': b[1], 'operation': OWNER_NATIVE_WORK.get(b[1], f'UNKNOWN_{b[1]}'),
                'start_seq': begin['seq'], 'end_seq': end['seq'],
                'start_mono_ns': start_ns, 'end_mono_ns': finish_ns,
                'wall_duration_ns': finish_ns - start_ns if finish_ns >= start_ns else '',
                'thread_cpu_start_ns': cpu_start, 'thread_cpu_end_ns': cpu_finish,
                'thread_cpu_duration_ns': cpu_finish - cpu_start
                    if cpu_start and cpu_finish >= cpu_start else '',
                'operation_result': end['result'], 'admitted_wake_reason':
                    APPLICATION_WAKE_REASONS.get(reason, f'UNKNOWN_{reason}') if reason else '',
                'admitted_wake_reason_code': reason,
                'notification_generation': n[4] if notification else '',
                'notification_related_identity': n[5] if notification else '',
                'notification_dependency_trace': n[6] if notification else '',
                'reason_mask': b[5], 'notification_watermark_before': b[6],
                'notification_watermark_after': f[5],
                'global_wake_generation_before': b[7], 'global_wake_generation_after': f[6],
                'video_selection_deadline_ns': selection_deadline,
                'presentation_release_deadline_ns': release_deadline,
                'deadline_lifecycle_join': deadline_status,
                'selection_deadline_record_count': len(selection_records),
                'selection_deadline_lifecycle_seqs': '|'.join(
                    str(record['seq']) for record in selection_records),
                'release_deadline_record_count': len(release_records),
                'release_deadline_lifecycle_seqs': '|'.join(
                    str(record['seq']) for record in release_records),
                'deadline_lifecycle_seqs': '|'.join(
                    str(record['seq']) for _, records in active_deadlines for record in records),
                'deadline_lifecycle_seq': (selection_records[0]['seq'] if selection_records else
                                           release_records[0]['seq'] if release_records else ''),
                'resource_identity_semantics': 'RELATED_IDENTITY_IS_PRODUCER_SUPPLIED;NOT_INFERRED',
                'gpu_dependency_join': 'EXACT_TRACE_ID' if n[6] else 'NO_DEPENDENCY_TRACE_ID',
            })
    return rows


def build_queue_gap_analysis(events, gpu_timestamp_rows, submission_rows,
                             suspicious_gap_ns=1_000_000):
    """Join long same-queue command gaps to exact submissions and owner opportunities.

    GPU tick values are kept separate from host monotonic timestamps. The cause label is
    evidence-ranked and deliberately reports UNKNOWN when the trace cannot attribute a gap.
    """
    queue_headers = defaultdict(list)
    composition_commands = {}
    progress_by_source_ticket = defaultdict(list)
    kodi_submits = []
    lp_submits = []
    waits_by_command = defaultdict(list)

    for event in events:
        facts = event["facts"]
        if event["component"] == 13 and event["event"] == 12 and event["reason"] == 3:
            # The composition executor's accepted-submission record carries its exact
            # recording instance in facts[6] and source S/I/G in facts[0:3].
            composition_commands[facts[6]] = {
                "source": tuple(facts[0:3]), "ticket_authority": facts[3],
                "ticket": facts[4], "submit_ns": event["mono_ns"],
                "seq": event["seq"],
            }
        elif event["component"] == 16 and event["reason"] == 241:
            progress_by_source_ticket[tuple(facts[0:5])].append(event)
        elif event["component"] == 17 and event["reason"] == 1:
            # Kodi native submit header: queue sequence/handle/family/index and command
            # recording instance are explicit. Header mono_ns follows the native call;
            # the source-bearing composition event is used for composition submit time.
            key = (facts[1], facts[2], facts[3])
            host_ns = event["mono_ns"]
            submit = {"seq": event["seq"], "queue_key": key,
                      "queue_sequence": facts[0], "command": facts[4],
                      "host_ns": host_ns, "event": event}
            queue_headers[key].append(submit)
            kodi_submits.append(submit)
        elif event["component"] == 18 and event["reason"] == 1:
            facts = event["facts"]
            key = (facts[2], facts[3], facts[4])
            submit = {"seq": event["seq"], "queue_key": key,
                      "queue_sequence": facts[5], "command": 0,
                      "host_ns": facts[11], "event": event}
            queue_headers[key].append(submit)
            lp_submits.append(submit)
        elif event["component"] == 17 and event["reason"] in (2, 3, 4, 5):
            waits_by_command[event["facts"][2]].append(event)

    gpu_by_command = {}
    gpu_by_queue = defaultdict(list)
    for row in gpu_timestamp_rows:
        if row["queue_sequence"] == "" or row["query_result"] != 0:
            continue
        command = int(row["command_instance"])
        key = (int(row["queue_handle"]), int(row["queue_family"]), int(row["queue_index"]))
        gpu_by_command[command] = row
        gpu_by_queue[key].append(row)

    completion_ns = {}
    for event in events:
        if event["component"] == 4 and event["event"] == 4 and event["facts"][0]:
            completion_ns[event["facts"][0]] = event["mono_ns"]

    # Prefer the exact Kodi submit header for the composition recording instance.
    # The high-level composition event is emitted after queue submission and is retained
    # only as a fallback timestamp when no low-level header was captured.
    submits_by_command = defaultdict(list)
    for submit in kodi_submits:
        if submit["command"]:
            submits_by_command[submit["command"]].append(submit)

    rows = []
    for command, composition in composition_commands.items():
        current = gpu_by_command.get(command)
        if not current:
            continue
        queue_key = (int(current["queue_handle"]), int(current["queue_family"]),
                     int(current["queue_index"]))
        ordered = sorted(gpu_by_queue.get(queue_key, []), key=lambda r: int(r["queue_sequence"]))
        position = next((i for i, row in enumerate(ordered)
                         if int(row["command_instance"]) == command), -1)
        if position <= 0:
            continue
        previous = ordered[position - 1]
        previous_command = int(previous["command_instance"])
        previous_complete_ns = completion_ns.get(previous_command)
        submit_record = next((item for item in submits_by_command.get(command, [])
                              if item["queue_key"] == queue_key and
                              int(item["queue_sequence"]) == int(current["queue_sequence"])), None)
        next_submit_ns = (submit_record["host_ns"] if submit_record
                          else composition["submit_ns"])
        host_gap = (next_submit_ns - previous_complete_ns
                    if previous_complete_ns is not None else "")
        gpu_gap = current.get("previous_end_to_start_ns", "")
        if ((host_gap == "" or host_gap < suspicious_gap_ns) and
                (gpu_gap == "" or float(gpu_gap) < suspicious_gap_ns)):
            continue

        interval_start = previous_complete_ns if previous_complete_ns is not None else ""
        lp_between = [s for s in lp_submits if s["queue_key"] == queue_key and
                      interval_start != "" and interval_start < s["host_ns"] < next_submit_ns]
        kodi_between = [s for s in kodi_submits if s["queue_key"] == queue_key and
                        s["command"] != command and interval_start != "" and
                        interval_start < s["host_ns"] < next_submit_ns]
        dependency_events = [e for e in waits_by_command.get(command, [])
                             if e["facts"][0] == int(current["queue_sequence"]) and
                             e["facts"][1] == queue_key[0] and
                             e["facts"][8] == queue_key[1] and
                             e["facts"][9] == queue_key[2]]

        ticket_key = (*composition["source"], composition["ticket_authority"],
                      composition["ticket"])
        owner_events = [e for e in progress_by_source_ticket.get(ticket_key, [])
                        if (interval_start == "" or e["mono_ns"] >= interval_start) and
                        e["mono_ns"] <= next_submit_ns]
        eligibility = next((e for e in owner_events if (e["facts"][10] >> 10) & 1), None)
        owner_action = next((e for e in owner_events if (e["facts"][10] >> 11) & 1), None)
        if dependency_events:
            cause = "EXPLICIT_DEPENDENCY"
        elif lp_between:
            cause = "LIBPLACEBO_WORK"
        elif kodi_between:
            cause = "KODI_UNTRACED_WORK"
        elif eligibility:
            cause = "OWNER_PROGRESSION_DELAY"
        elif gpu_gap != "":
            cause = "GPU_SCHEDULING_UNKNOWN"
        elif interval_start == "":
            cause = "INSUFFICIENT_EVIDENCE"
        else:
            cause = "IDLE_UNKNOWN"
        rows.append({
            "source_epoch": composition["source"][0],
            "source_sequence": composition["source"][1],
            "timeline": composition["source"][2],
            "ticket_authority": composition["ticket_authority"],
            "ticket": composition["ticket"],
            "queue_handle": queue_key[0], "queue_family": queue_key[1],
            "queue_index": queue_key[2],
            "previous_traced_command": previous_command,
            "previous_command_queue_sequence": previous["queue_sequence"],
            "previous_command_source_epoch": previous.get("source_epoch", ""),
            "previous_command_source_sequence": previous.get("source_sequence", ""),
            "previous_command_timeline": previous.get("timeline", ""),
            "previous_command_ticket_authority": previous.get("ticket_authority", ""),
            "previous_command_ticket": previous.get("ticket", ""),
            "previous_command_gpu_end": previous["timestamp_end"],
            "previous_completion_observed_ns": previous_complete_ns or "",
            "next_composition_command": command,
            "next_composition_queue_sequence": current["queue_sequence"],
            "next_composition_submit_host_ns": next_submit_ns,
            "next_composition_submit_timestamp_basis":
                "EXACT_VULKAN_SUBMIT_HEADER" if submit_record else "COMPOSITION_EVENT_FALLBACK",
            "next_composition_gpu_begin": current["timestamp_start"],
            "host_submission_gap_ns": host_gap,
            "gpu_queue_gap_ns": gpu_gap,
            "libplacebo_submits_in_interval": len(lp_between),
            "intervening_libplacebo_execution_ids": ";".join(
                str(s["event"]["facts"][0]) for s in lp_between),
            "intervening_libplacebo_queue_sequences": ";".join(
                str(s["queue_sequence"]) for s in lp_between),
            "other_kodi_submits_in_interval": len(kodi_between),
            "intervening_kodi_command_instances": ";".join(
                str(s["command"]) for s in kodi_between),
            "intervening_kodi_queue_sequences": ";".join(
                str(s["queue_sequence"]) for s in kodi_between),
            "explicit_dependency_edges_for_next_composition": len(dependency_events),
            "next_composition_dependency_facts": ";".join(
                f"{VULKAN_SUBMIT_REASONS.get(e['reason'], 'UNKNOWN')}"
                f"[index={e['facts'][3]},semaphore={e['facts'][5]},"
                f"value={e['facts'][6]},stage={e['facts'][7]}]"
                for e in dependency_events),
            "eligibility_known_ns": eligibility["mono_ns"] if eligibility else "",
            "eligibility_event_seq": eligibility["seq"] if eligibility else "",
            "owner_action_ns": owner_action["mono_ns"] if owner_action else "",
            "owner_action_event_seq": owner_action["seq"] if owner_action else "",
            "owner_action_result": owner_action["result"] if owner_action else "",
            "first_classified_cause": cause,
            "evidence_note": ("submission presence does not prove GPU execution" if lp_between
                              else "host/GPU clock domains remain separate"),
        })
    return rows


def build_shutdown_presentation_ownership(events):
    """Build one exact row per PQ request captured as still owned at quiescence."""
    requests = {}
    execution = {}
    output = {}
    by_image = defaultdict(list)
    feedback_by_id = {}
    attempts_by_identity = {}
    gpu_command_state = {}
    gpu_command_events = defaultdict(list)
    for event in events:
        facts = event["facts"]
        if event["component"] == 19:
            if event["reason"] == 1:
                key = (facts[0], facts[1], facts[9], facts[10], facts[11])
                requests[key] = (event, facts)
            elif event["reason"] == 2:
                key = (facts[0], facts[1], facts[3], facts[4])
                # Candidate is omitted from this repeated key; request lookup below also
                # indexes by the exact owner/runtime/image tuple for an unambiguous match.
                execution[key] = event
            elif event["reason"] == 3:
                key = (facts[0], facts[1], facts[2], facts[3], facts[4])
                output[key] = event
        elif event["component"] == 6 and event["reason"] in (110, 111) and event["event"] == 3:
            if len(facts) > 10 and facts[10]:
                attempts_by_identity[(facts[3], facts[4], facts[10])] = event
        elif (event["component"] == 6 and event["reason"] == 0 and
              event["event"] in (4, 5) and len(facts) >= 10 and facts[9] == 1 and facts[0]):
            # Callback payloads, unlike native-submit attempts, are compositor feedback.
            feedback_by_id[facts[0]] = event
        elif event["component"] == 4 and facts[0]:
            gpu_command_events[facts[0]].append(event)
            if event["event"] == 3:
                gpu_command_state[facts[0]] = "SUBMITTED_PENDING"
            elif event["event"] == 4:
                gpu_command_state[facts[0]] = "COMPLETE"
            elif event["event"] in (5, 6, 10):
                gpu_command_state[facts[0]] = event["event_name"].upper()
        elif event["component"] == 6 and event["reason"] in (100, 101, 102, 103, 104, 105):
            f = event["facts"]
            if event["reason"] == 101:
                key = (f[0], f[1], f[2], f[3])
            else:
                key = (f[0], f[1], f[3], f[2])
            by_image[key].append(event)

    rows = []
    for req_key, (request_event, facts) in requests.items():
        (owner, runtime, candidate, epoch, sequence, timeline, ticket_auth, ticket,
         surface, swapchain, image_index, image_generation) = facts
        exec_event = execution.get((owner, runtime, image_index, image_generation))
        out_event = output.get((owner, runtime, swapchain, image_index, image_generation))
        ef = exec_event["facts"] if exec_event else [0] * 12
        of = out_event["facts"] if out_event else [0] * 12
        copy_command = ef[8]
        gpu_state = gpu_command_state.get(copy_command, "UNKNOWN" if copy_command else "NOT_IDENTIFIED")
        wsi_events = by_image.get((surface, swapchain, image_index, image_generation), [])
        latest_wsi = max(wsi_events, key=lambda e: (e["mono_ns"], e["seq"])) if wsi_events else None
        operation_serial = of[10]
        present_events = [e for e in wsi_events if e["reason"] == 100 and
                          e["facts"][4] == operation_serial]
        present_event = max(present_events, key=lambda e: e["seq"]) if present_events else None
        release_events = [e for e in wsi_events if e["reason"] in (102, 103, 104, 105) and
                          e["facts"][3] == operation_serial]
        release_event = max(release_events, key=lambda e: e["seq"]) if release_events else None
        reacquire_events = [e for e in wsi_events if e["reason"] == 101 and
                            e["seq"] > (present_event["seq"] if present_event else 0)]
        reacquire_event = max(reacquire_events, key=lambda e: e["seq"]) if reacquire_events else None
        attempt_event = attempts_by_identity.get((owner, runtime, of[9])) if of[9] else None
        feedback_event = feedback_by_id.get(of[9]) if of[9] and attempt_event else None
        executor_state = ef[5]
        present_fence_required = bool(of[11])
        if release_event and release_event["reason"] == 104:
            present_fence_state = "SIGNALED_RELEASE_OBSERVED"
            wsi_release = "RELEASED_BY_PRESENT_FENCE"
        elif release_event and release_event["reason"] == 105:
            present_fence_state = "RESET_AFTER_RELEASE"
            wsi_release = "RELEASED_BEFORE_FENCE_RESET"
        elif release_event and release_event["reason"] == 102:
            present_fence_state = "PENDING"
            wsi_release = "HELD_PENDING_PRESENT_FENCE"
        elif release_event and release_event["reason"] == 103:
            present_fence_state = "QUERY_FAILED"
            wsi_release = "HELD_RELEASE_UNKNOWN"
        elif reacquire_event:
            present_fence_state = "RELEASE_NOT_FENCE_OBSERVED"
            wsi_release = "RELEASED_BY_EXACT_IMAGE_REACQUIRE"
        elif present_event and not present_fence_required:
            present_fence_state = "NOT_ENABLED"
            wsi_release = "UNKNOWN_UNTIL_REACQUIRE_OR_OTHER_AUTHORITY"
        elif not present_event:
            present_fence_state = "NOT_SUBMITTED_OR_UNKNOWN"
            wsi_release = "ACQUIRED_IMAGE_OR_ENQUEUE_STATE_UNKNOWN"
        else:
            present_fence_state = "NO_RELEASE_OBSERVATION"
            wsi_release = "PRESENT_ENQUEUED_RELEASE_UNKNOWN"
        if executor_state in (6, 7, 8):
            blocker = "CANCELLATION_PENDING"
        elif executor_state == 5:
            blocker = "ACQUIRE_PENDING"
        elif int(ef[6]) == 1:
            blocker = "ACQUIRED_IMAGE_HELD"
        elif gpu_state == "SUBMITTED_PENDING":
            blocker = "COPY_PENDING"
        elif present_fence_state == "PENDING":
            blocker = "PRESENT_FENCE_PENDING"
        elif present_event and wsi_release != "RELEASED_BY_PRESENT_FENCE":
            blocker = "PRESENT_ENQUEUED_RELEASE_UNKNOWN"
        else:
            blocker = "UNKNOWN_TERMINAL_DEPENDENCY"
        present_facts = present_event["facts"] if present_event else [0] * 12
        acquire_events = [e for e in wsi_events if e["reason"] == 101 and
                          e["seq"] <= (present_event["seq"] if present_event else request_event["seq"])]
        acquire_event = max(acquire_events, key=lambda e: e["seq"]) if acquire_events else None
        last_event = max([request_event] + wsi_events +
                         ([exec_event] if exec_event else []) +
                         ([out_event] if out_event else []) +
                         ([attempt_event] if attempt_event else []) +
                         gpu_command_events.get(copy_command, []) +
                         ([feedback_event] if feedback_event else []) +
                         ([reacquire_event] if reacquire_event else []),
                         key=lambda e: (e["mono_ns"], e["seq"]))
        rows.append({
            "executor_request_id": f"{candidate}:{runtime}:{ticket_auth}:{ticket}:{of[9]}",
            "runtime_owner": owner, "runtime_generation": runtime,
            "source_epoch": epoch, "source_sequence": sequence,
            "timeline_generation": timeline, "ticket_authority": ticket_auth,
            "ticket": ticket, "target_pool_generation": of[5], "target_slot": of[6],
            "target_slot_generation": of[7], "target_generation": of[8],
            "swapchain_generation": swapchain, "surface_generation": surface,
            "image_index": image_index, "image_generation": image_generation,
            "acquire_state": executor_state,
            "acquire_state_detail": {
                0: "SUCCESS", 1: "PENDING", 2: "COMPLETE", 3: "INVALID_INPUT",
                4: "ACQUIRE_FAILED", 5: "ACQUIRE_PENDING", 6: "ACQUIRE_CANCEL_PENDING",
                7: "ACQUIRE_CANCELLED", 8: "ACQUIRE_CANCEL_BLOCKED",
                9: "COMMAND_BEGIN_FAILED", 10: "COMMAND_END_FAILED", 11: "SUBMIT_FAILED",
                12: "PRESENT_FAILED", 13: "AUTHORIZATION_REJECTED", 14: "ACQUIRE_NOT_READY",
                15: "ACQUIRE_TIMEOUT", 16: "ACQUIRE_SUBOPTIMAL", 17: "ACQUIRE_OUT_OF_DATE",
                18: "ACQUIRE_SURFACE_LOST", 19: "ACQUIRE_DEVICE_LOST",
                20: "ACQUIRE_PRESENT_RELEASE_PENDING",
                21: "ACQUIRE_PRESENT_RELEASE_READY",
                22: "ACQUIRE_PRESENT_RELEASE_UNSUPPORTED",
                23: "ACQUIRE_PRESENT_RELEASE_FAILED", 24: "CONTAINED",
                25: "COMPLETION_FAILED",
            }.get(executor_state, "UNKNOWN"),
            "image_lifecycle_state": ef[6],
            "image_lifecycle_state_detail": {
                0: "FREE", 1: "ACQUIRED", 2: "SUBMITTED", 3: "PRESENT_QUEUED",
                4: "PRESENT_ENQUEUE_UNKNOWN",
            }.get(ef[6], "UNKNOWN"),
            "copy_state": gpu_state,
            "copy_completion_token": ef[7], "copy_command_instance": copy_command,
            "present_state": (present_event["result"] if present_event else "NOT_OBSERVED"),
            "present_state_detail": (f"VK_RESULT_{present_event['result']}"
                                     if present_event else "NOT_OBSERVED"),
            "present_fence": present_facts[10] if present_event else "",
            "present_fence_enabled": present_facts[11] if present_event else "",
            "acquire_sync_handle": (acquire_event["facts"][10] if acquire_event else ""),
            "acquire_fence_handle": ef[9],
            "acquire_observation_seq": acquire_event["seq"] if acquire_event else "",
            "present_fence_state": present_fence_state, "wsi_release_state": wsi_release,
            "feedback_id": of[9],
            "feedback_state": ("MATCHED_PRESENTED" if feedback_event and feedback_event["result"] == 0
                               else "MATCHED_DISCARDED" if feedback_event
                               else "NONE_OBSERVED"),
            "cancellation_state": executor_state if executor_state in (6, 7, 8)
            else "NONE_OBSERVED",
            "cancellation_state_detail": {
                6: "ACQUIRE_CANCEL_PENDING", 7: "ACQUIRE_CANCELLED",
                8: "ACQUIRE_CANCEL_BLOCKED",
            }.get(executor_state, "NONE_OBSERVED"),
            "terminal_state": "OWNED_AT_QUIESCENCE_SNAPSHOT",
            "ownership_block_reason": blocker,
            "last_event_ns": last_event["mono_ns"],
            "last_event_seq": last_event["seq"],
            "snapshot_seq": request_event["seq"],
        })
    return rows


def build_application_render_waits(events):
    rows = []
    for event in events:
        if event["component"] != 21 or event["reason"] != 34:
            continue
        facts = event["facts"]
        notified = bool(event["result"])
        rows.append({
            "seq": event["seq"],
            "mono_ns": event["mono_ns"],
            "application_iteration": facts[0],
            "wake_generation_before": facts[1],
            "wake_generation_after": facts[2],
            "wake_generation_changed": facts[1] != facts[2],
            "wait_deadline_ns": facts[3],
            "wait_elapsed_ns": facts[4],
            "wait_result": "WORK_NOTIFIED" if notified else "PROCESS_SLOW_DEADLINE",
            "wake_source_join": "JOIN_INPUT_MESSAGE_OR_CALLBACK_EVENTS" if notified
                                else "EXISTING_PROCESS_SLOW_TIMER",
            "stop_observed": bool(facts[6]),
            "facts": ":".join(str(value) for value in facts),
        })
    return rows


def build_application_process_operations(events):
    """Pair exact application-owner operation spans and preserve incomplete boundaries."""
    starts = {}
    rows = []
    for event in events:
        if event["component"] != 21 or event["reason"] != 41:
            continue
        facts = event["facts"]
        if len(facts) < 12:
            continue
        identity = facts[0]
        if event["event"] == 13:
            starts[identity] = event
        elif event["event"] == 14:
            begin = starts.pop(identity, None)
            begin_facts = begin["facts"] if begin else facts
            operation = begin_facts[2]
            rows.append({
                "span_identity": identity,
                "application_iteration": begin_facts[1],
                "operation": APPLICATION_PROCESS_OPERATIONS.get(
                    operation, f"UNKNOWN_{operation}"),
                "parent_process_identity": begin_facts[3],
                "owner_thread_identity": begin_facts[4],
                "related_identity": begin_facts[5],
                "detail": begin_facts[6],
                "subject_hash": begin_facts[7],
                "start_seq": begin["seq"] if begin else "",
                "end_seq": event["seq"],
                "start_mono_ns": begin["mono_ns"] if begin else "",
                "end_mono_ns": event["mono_ns"],
                "duration_ns": facts[11],
                "result": event["result"],
                "boundary_status": "PAIRED" if begin else "END_WITHOUT_BEGIN",
            })
    for identity, begin in starts.items():
        facts = begin["facts"]
        operation = facts[2]
        rows.append({
            "span_identity": identity,
            "application_iteration": facts[1],
            "operation": APPLICATION_PROCESS_OPERATIONS.get(operation,
                                                             f"UNKNOWN_{operation}"),
            "parent_process_identity": facts[3],
            "owner_thread_identity": facts[4],
            "related_identity": facts[5],
            "detail": facts[6],
            "subject_hash": facts[7],
            "start_seq": begin["seq"], "end_seq": "",
            "start_mono_ns": begin["mono_ns"], "end_mono_ns": "",
            "duration_ns": "", "result": "", "boundary_status": "BEGIN_WITHOUT_END",
        })
    return sorted(rows, key=lambda row: (row["start_mono_ns"] or 0,
                                         row["start_seq"] or 0))


def build_gui_snapshot_presentation_correlations(events):
    """Join one immutable GUI snapshot through composition, output, WSI and feedback.

    Command instances are never compared across stages. Composition destination and output
    source are joined by the full generation-qualified target identity; output target and WSI
    submission are joined the same way. WSI feedback is joined by feedback ID plus the surface
    generation captured at submission.
    """
    def snapshot_key(watermark, input_id, app_iteration, content, pool, slot, slot_generation,
                     target_generation, image_generation, execution_generation):
        return tuple(int(value) for value in
                     (watermark, input_id, app_iteration, content, pool, slot,
                      slot_generation, target_generation, image_generation, execution_generation))

    def target_key(values):
        return tuple(int(value) for value in values[:6])

    selected = {}
    retired = {}
    advanced = defaultdict(list)
    compositions = defaultdict(dict)
    outputs = defaultdict(dict)
    output_sources = {}
    wsi_snapshots = {}
    wsi_outputs = {}
    wsi_attempts = {}
    wsi_attempt_events = []
    feedback = defaultdict(list)

    for event in events:
        facts = event["facts"]
        component, kind, reason = event["component"], event["event"], event["reason"]
        if component == 21 and reason == 51 and kind == 2 and len(facts) >= 10:
            key = snapshot_key(*facts[:10])
            selected[key] = event
        elif component == 21 and reason == 52 and kind == 12 and len(facts) >= 10:
            key = snapshot_key(*facts[:10])
            advanced[facts[0]].append((key, event))
        elif component == 21 and reason == 55 and kind == 10 and len(facts) >= 10:
            key = snapshot_key(*facts[:10])
            retired[key] = event
        elif component == 13 and reason in (56, 65) and kind == 12 and len(facts) >= 9:
            command_key = (int(facts[1]), int(facts[2]))
            compositions[command_key]["target"] = target_key(facts[3:9])
            compositions[command_key]["target_event"] = event
        elif component == 13 and reason in (57, 66) and kind == 12 and len(facts) >= 12:
            command_key = (int(facts[1]), int(facts[2]))
            key = snapshot_key(facts[0], facts[3], facts[4], facts[5], facts[6], facts[7],
                               facts[8], facts[9], facts[10], facts[11])
            compositions[command_key]["snapshot"] = key
            compositions[command_key]["snapshot_event"] = event
        elif component == 5 and reason == 58 and kind == 12 and len(facts) >= 8:
            output_sources[int(facts[1])] = (target_key(facts[2:8]), event)
        elif component == 5 and reason in (60, 61) and kind == 12 and len(facts) >= 9:
            command_key = (int(facts[1]), int(facts[2]))
            outputs[command_key]["target"] = target_key(facts[3:9])
            outputs[command_key]["target_event"] = event
        elif component == 5 and reason == 59 and kind == 12 and len(facts) >= 12:
            command_key = (int(facts[3]), int(facts[11]))
            key = snapshot_key(facts[0], facts[1], facts[2], facts[4], facts[5], facts[6],
                               facts[7], facts[8], facts[9], facts[10])
            outputs[command_key]["snapshot"] = key
            outputs[command_key]["snapshot_event"] = event
        elif component == 5 and reason == 64 and kind == 12 and len(facts) >= 12:
            command_key = (int(facts[1]), int(facts[2]))
            key = snapshot_key(facts[0], facts[3], facts[4], facts[5], facts[6], facts[7],
                               facts[8], facts[9], facts[10], facts[11])
            outputs[command_key]["snapshot"] = key
            outputs[command_key]["snapshot_event"] = event
        elif component == 6 and reason == 62 and kind == 12 and len(facts) >= 12:
            key = snapshot_key(facts[1], facts[2], facts[3], facts[4], facts[5], facts[6],
                               facts[7], facts[8], facts[9], facts[10])
            wsi_snapshots[(int(facts[0]), int(facts[11]))] = (key, event)
        elif component == 6 and reason == 63 and kind == 12 and len(facts) >= 12:
            wsi_outputs[(int(facts[0]), int(facts[1]))] = {
                "target": target_key(facts[2:8]), "serial": int(facts[8]),
                "swapchain_generation": int(facts[9]), "image_index": int(facts[10]),
                "image_generation": int(facts[11]), "event": event}
        elif component == 6 and reason == 49 and kind in (3, 5, 6) and len(facts) >= 6:
            wsi_attempt_events.append(event)
        elif component == 6 and reason in (364, 365) and kind in (4, 5) and len(facts) >= 11:
            feedback[(int(facts[0]), int(facts[10]))].append(event)

    # The common SDR presenter stores (feedback, surface-generation) at facts 3 and 5.
    # The PQ presenter emits a second correlated record with the pair at facts 1 and 2;
    # its first record has a PRESENT status at facts[5], not a surface generation.
    known_wsi_pairs = set(wsi_snapshots) | set(wsi_outputs)
    for event in wsi_attempt_events:
        facts = event["facts"]
        for pair in ((int(facts[3]), int(facts[5])), (int(facts[1]), int(facts[2]))):
            if pair in known_wsi_pairs:
                wsi_attempts[pair] = event

    for command_key, output in outputs.items():
        source = output_sources.get(command_key[0])
        if source:
            output["source"], output["source_event"] = source

    rows = []
    for key, selected_event in sorted(selected.items(), key=lambda item: item[1]["seq"]):
        joined_wsi = []
        for pair, (snapshot, snapshot_event) in wsi_snapshots.items():
            if snapshot != key:
                continue
            feedback_id, surface_generation = pair
            output_record = wsi_outputs.get(pair)
            attempt = wsi_attempts.get(pair)
            callbacks = feedback.get(pair, [])
            matching_outputs = []
            if output_record:
                for command, output in outputs.items():
                    if output.get("snapshot") == key and output.get("target") == output_record["target"]:
                        matching_outputs.append((command, output))
            for output_command, output in matching_outputs or [(None, {})]:
                matching_compositions = []
                if output.get("source"):
                    for command_key, composition in compositions.items():
                        if (composition.get("snapshot") == key and
                                composition.get("target") == output["source"]):
                            matching_compositions.append((command_key, composition))
                for composition_key, composition in matching_compositions or [(None, {})]:
                    callback = callbacks[0] if len(callbacks) == 1 else None
                    outcome = ("AMBIGUOUS_DUPLICATE_FEEDBACK" if len(callbacks) > 1 else
                               "PRESENTED" if callback and callback["reason"] == 364 and
                               callback["event"] == 4 else
                               "DISCARDED" if callback and callback["reason"] == 365 and
                               callback["event"] == 5 else
                               "FEEDBACK_NOT_OBSERVED" if attempt and attempt["event"] == 3 else
                               "NOT_SUBMITTED" if attempt and attempt["event"] == 5 else
                               "DEFERRED" if attempt and attempt["event"] == 6 else
                               "WSI_ATTEMPT_UNRESOLVED" if attempt else "WSI_ATTEMPT_NOT_RECORDED")
                    rows.append({
                        "snapshot_sequence": selected_event["seq"],
                        "snapshot_identity": ":".join(map(str, key)),
                        "navigation_watermark": key[0], "content_generation": key[3],
                        "composition_command_identity": composition_key[0]
                            if composition_key else "",
                        "composition_completion_token": composition_key[1]
                            if composition_key else "",
                        "composition_destination_identity": ":".join(
                            map(str, composition.get("target", ()))),
                        "composition_submit_seq": composition.get("snapshot_event", {}).get("seq", ""),
                        "composition_complete_seq": composition.get("target_event", {}).get("seq", ""),
                        "output_command_identity": output_command[0] if output_command else "",
                        "output_completion_token": output_command[1] if output_command else "",
                        "output_source_identity": ":".join(map(str, output.get("source", ()))),
                        "output_target_identity": ":".join(map(str, output.get("target", ()))),
                        "output_submit_seq": output.get("source_event", {}).get("seq", ""),
                        "output_complete_seq": output.get("target_event", {}).get("seq", ""),
                        "feedback_id": feedback_id, "surface_generation": surface_generation,
                        "wsi_submit_seq": attempt["seq"] if attempt else "",
                        "wsi_serial": output_record["serial"] if output_record else "",
                        "swapchain_generation": output_record["swapchain_generation"]
                            if output_record else "",
                        "wsi_image_index": output_record["image_index"] if output_record else "",
                        "wsi_image_generation": output_record["image_generation"]
                            if output_record else "",
                        "feedback_seq": callback["seq"] if callback else "",
                        "feedback_result": outcome,
                        "source_lease_matches_composition": int(bool(composition_key)),
                        "output_target_matches_wsi": int(bool(output_record and output_command)),
                        "snapshot_retired": int(key in retired),
                        "output_observed_at_retirement": (retired[key]["result"] & 1)
                            if key in retired else "",
                        "wsi_observed_at_retirement": (retired[key]["result"] & 2) >> 1
                            if key in retired else "",
                    })
                    joined_wsi.append((feedback_id, surface_generation))
        if not joined_wsi:
            retirement = retired.get(key)
            advances = advanced.get(key[0], [])
            rows.append({
                "snapshot_sequence": selected_event["seq"],
                "snapshot_identity": ":".join(map(str, key)),
                "navigation_watermark": key[0], "content_generation": key[3],
                "feedback_result": ("TARGET_RETIRED_WITHOUT_WSI" if retirement else
                                    "NO_TERMINAL_WSI_OBSERVATION"),
                "snapshot_retired": int(retirement is not None),
                "output_observed_at_retirement": (retirement["result"] & 1)
                    if retirement else "",
                "wsi_observed_at_retirement": ((retirement["result"] & 2) >> 1)
                    if retirement else "",
                "later_same_watermark_snapshot_count": sum(1 for advanced_key, _ in advances
                    if advanced_key != key),
                "source_lease_matches_composition": 0,
                "output_target_matches_wsi": 0,
            })
    return rows


def build_gui_causality_reports(events, outdir=None):
    """Decode additive schema-4 GUI causality events without inventing absent evidence."""
    origins = []
    propagation = []
    manager_propagation = []
    latch_lifecycle = []
    inactive_dialog_summaries = []
    unrendered_checks = []
    contributions = defaultdict(lambda: {"total_processing_calls": 0,
                                         "zero_contribution_calls": 0,
                                         "calls_contributing_dirty_regions": 0,
                                         "dirty_regions": 0})
    retention = []
    predicate_totals = defaultdict(lambda: {"passed": 0, "rejected": 0, "unevaluated": 0})
    reconstruction = []
    content_generations = {}
    composition_reuse = defaultdict(lambda: {"composition_transactions": 0,
                                              "content_generations": set(),
                                              "application_iterations": set()})
    composition_rejections = defaultdict(lambda: {"rejected_attempts": 0,
                                                   "application_iterations": set()})
    predicate_names = [
        "gui_scheduled", "no_forced_reconstruction", "fullscreen_video", "retention_enabled",
        "video_rendering", "not_player_menu", "no_player_gui_work",
        "no_previous_player_gui_work", "output_not_blocked", "no_unrendered_gui_changes",
        "stable_osd", "stereo_off", "dirty_visualization_off", "smart_redraw_off",
        "video_layer", "backend_retained_composite",
    ]
    for event in events:
        if event["component"] == 21:
            reason = event["reason"]
            facts = event["facts"]
            if reason in (16, 67, 68):
                if reason == 67:
                    row = {"seq": event["seq"], "mono_ns": event["mono_ns"],
                           "application_iteration": facts[8],
                           "origin": "CONTROL_DIRTY_STATE_TRANSITION", "window_id": facts[1],
                           "source_window_id": "NOT_APPLICABLE",
                           "destination_window_id": facts[1], "control_id": facts[2],
                           "control_type": facts[3], "previous_dirty_bits": facts[4],
                           "resulting_dirty_bits": facts[5], "requested_dirty_bits": facts[6],
                           "parent_control_id": facts[7], "cause": "MARK_DIRTY_REGION"}
                elif reason == 16:
                    row = {"seq": event["seq"], "mono_ns": event["mono_ns"],
                           "origin": "EXPLICIT_WINDOW_MANAGER_INVALIDATION",
                           "window_id": facts[2], "control_id": "NOT_APPLICABLE",
                           "source_window_id": "NOT_APPLICABLE",
                           "destination_window_id": facts[2],
                           "control_type": "NOT_APPLICABLE",
                           "previous_dirty_bits": "NOT_INSTRUMENTED",
                           "resulting_dirty_bits": "NOT_INSTRUMENTED",
                           "requested_dirty_bits": "NOT_INSTRUMENTED",
                           "parent_control_id": "NOT_APPLICABLE",
                           "cause": "WINDOW_MANAGER_MARK_DIRTY",
                           "application_iteration": facts[1], "input_identity": facts[3]}
                elif facts[11] != 0x47554950524f50:
                    row = {"seq": event["seq"], "mono_ns": event["mono_ns"],
                           "origin": "CONTROL_PROCESS_CAUSE", "window_id": facts[2],
                           "source_window_id": "NOT_APPLICABLE",
                           "destination_window_id": facts[2],
                           "control_id": facts[3], "control_type": facts[4],
                           "previous_dirty_bits": facts[7], "resulting_dirty_bits": event["result"],
                           "requested_dirty_bits": "NOT_APPLICABLE", "parent_control_id": facts[2],
                           "cause": "ANIMATION_CULLING_INVALIDATION_OR_REGION_CHANGE",
                           "application_iteration": facts[1], "process_time_ms": facts[11],
                           "region_width": facts[10] & 0xffffffff,
                           "region_height": facts[10] >> 32,
                           "animated": facts[5], "culling_changed": facts[6],
                           "entry_invalidated": facts[8], "render_region_changed": facts[9]}
                else:
                    destination = facts[2] if facts[3] else facts[1]
                    row = {"seq": event["seq"], "mono_ns": event["mono_ns"],
                           "origin": "WINDOW_MANAGER_MARK_DIRTY_PROPAGATION",
                           "window_id": destination, "source_window_id": "WINDOW_MANAGER",
                           "destination_window_id": destination, "control_id": "NOT_APPLICABLE",
                           "control_type": "NOT_INSTRUMENTED",
                           "previous_dirty_bits": "NOT_INSTRUMENTED",
                           "resulting_dirty_bits": "NOT_INSTRUMENTED",
                           "requested_dirty_bits": "NOT_INSTRUMENTED",
                           "parent_control_id": facts[2],
                           "cause": "MARK_DIRTY_TO_DIALOG" if facts[3] else
                                    "MARK_DIRTY_TO_ACTIVE_WINDOW",
                           "application_iteration": facts[8],
                           "rect_x1": facts[4], "rect_y1": facts[5],
                           "rect_x2": facts[6], "rect_y2": facts[7]}
                    manager_propagation.append(row)
                origins.append(row)
            elif reason == 69:
                window = facts[2]
                contributions[window]["total_processing_calls"] += 1
                if event["result"] == 0:
                    contributions[window]["zero_contribution_calls"] += 1
                else:
                    contributions[window]["calls_contributing_dirty_regions"] += 1
                contributions[window]["dirty_regions"] += event["result"]
                contributions[window]["dialog_running"] = facts[3]
                contributions[window].setdefault("application_iterations", set()).add(facts[11])
            elif reason == 70:
                latch_kinds = {1: "UNRENDERED_GUI", 2: "PENDING_INVALIDATION"}
                transitions = {0: "CONSUME", 1: "SET"}
                sources = {1: "DIALOG_REGISTRATION", 2: "DIRTY_GUI_PROCESS",
                           3: "EXPLICIT_MARK_DIRTY", 4: "RENDER_CONSUME",
                           5: "RECONSTRUCTION_RESTORE"}
                latch_lifecycle.append({"seq": event["seq"], "mono_ns": event["mono_ns"],
                    "application_iteration": facts[1],
                    "latch_kind": latch_kinds.get(facts[2], f"UNKNOWN_{facts[2]}"),
                    "transition": transitions.get(facts[3], f"UNKNOWN_{facts[3]}"),
                    "source": sources.get(facts[4], f"UNKNOWN_{facts[4]}"),
                    "window_id": facts[5], "dirty_region_count": facts[6],
                    "rect_x1": facts[7], "rect_y1": facts[8],
                    "rect_x2": facts[9], "rect_y2": facts[10],
                    "event_value": event["result"]})
            elif reason == 77:
                row = {"seq": event["seq"], "mono_ns": event["mono_ns"],
                       "origin": "DIALOG_AFTER_RENDER_TO_ACTIVE_WINDOW",
                       "source_window_id": facts[2], "destination_window_id": facts[3],
                       "source_dirty_bits": facts[4], "destination_dirty_bits_after": facts[5],
                       "application_iteration": facts[1],
                       "destination_is_fullscreen_video": int(facts[3] == 12005)}
                propagation.append(row)
                origins.append({**row, "window_id": facts[3],
                                "control_id": "NOT_INSTRUMENTED",
                                "control_type": "NOT_INSTRUMENTED",
                                "previous_dirty_bits": facts[4],
                                "resulting_dirty_bits": facts[5],
                                "requested_dirty_bits": "NOT_INSTRUMENTED",
                                "parent_control_id": "NOT_APPLICABLE",
                                "cause": "DIALOG_AFTER_RENDER_INVALIDATION"})
            elif reason == 78:
                authority_names = {0: "CLEAN", 1: "UNRENDERED_LATCH",
                    2: "DIRTY_REGION_LIST", 3: "PENDING_INVALIDATION",
                    4: "MISSING_FULLSCREEN_WINDOW", 5: "MISSING_STANDARD_OSD_WINDOW",
                    6: "FULLSCREEN_WINDOW_DIRTY", 7: "STANDARD_OSD_DIRTY",
                    8: "COMPANION_DIALOG_DIRTY"}
                unrendered_checks.append({"seq": event["seq"], "mono_ns": event["mono_ns"],
                    "application_iteration": facts[1],
                    "authority": authority_names.get(facts[2], f"UNKNOWN_{facts[2]}"),
                    "rejecting_window_id": facts[3], "evaluated_mask": facts[4],
                    "pending_invalidation": facts[5], "unrendered_latch": facts[6],
                    "dirty_region_count": facts[7], "fullscreen_state": facts[8],
                    "standard_osd_state": facts[9], "companion_dialog_state": facts[10],
                    "companion_dialogs_examined": facts[11], "returned_unrendered": event["result"]})
            elif reason == 79:
                inactive_dialog_summaries.append({"seq": event["seq"],
                    "mono_ns": event["mono_ns"], "application_iteration": facts[1],
                    "processing_calls": facts[2], "zero_contribution_calls": facts[3],
                    "calls_contributing_dirty_regions": facts[4],
                    "dirty_regions": facts[5]})
            elif reason == 72:
                reconstruction.append({"seq": event["seq"], "mono_ns": event["mono_ns"],
                                       "application_iteration": facts[1],
                                       "previously_unrendered": facts[2], "rendered": facts[3],
                                       "unrendered_restored": facts[4], "buffer_age": facts[5],
                                       "dirty_region_count": facts[6], "active_window": facts[7],
                                       "video_osd_visible": facts[8]})
            elif reason == 73:
                evaluated, passed = facts[3], facts[4]
                failed = facts[5]
                row = {"seq": event["seq"], "mono_ns": event["mono_ns"],
                       "application_iteration": facts[1], "retention_enabled": facts[2],
                       "evaluated_mask": evaluated, "passed_mask": passed,
                       "first_failed_predicate": (predicate_names[failed]
                                                   if failed < len(predicate_names) else
                                                   "NONE_OR_UNKNOWN"),
                       "retained": facts[6], "fullscreen_video": facts[7],
                       "active_window": facts[8], "gui_scheduled": facts[9],
                       "forced_reconstruction": facts[10], "native_vulkan_retention": facts[11]}
                retention.append(row)
                for bit, name in enumerate(predicate_names):
                    mask = 1 << bit
                    if not evaluated & mask:
                        predicate_totals[name]["unevaluated"] += 1
                    elif passed & mask:
                        predicate_totals[name]["passed"] += 1
                    else:
                        predicate_totals[name]["rejected"] += 1
            elif reason == 25:
                f = event["facts"]
                key = (f[3], f[4], f[10], f[5])
                content_generations[key] = f[7]
        elif event["component"] == 13 and event["reason"] == 310 and event["event"] == 1:
            f = event["facts"]
            key = (f[7], f[8], f[9], f[10])
            item = composition_reuse[key]
            item["composition_transactions"] += 1
            item["application_iterations"].add(f[0])
            if key in content_generations:
                item["content_generations"].add(content_generations[key])
        elif event["component"] == 13 and event["reason"] == 310 and event["event"] == 5:
            f = event["facts"]
            key = (f[7], f[8], f[9], f[10])
            item = composition_rejections[key]
            item["rejected_attempts"] += 1
            item["application_iterations"].add(f[0])
    origin_summary = defaultdict(int)
    for row in origins:
        origin_summary[(row["window_id"], row["control_id"], row["cause"])] += 1
    origin_groups = [{"window_id": key[0], "control_id": key[1], "cause": key[2],
                      "origin_count": count} for key, count in sorted(origin_summary.items(),
                                                                        key=lambda pair: str(pair[0]))]
    contribution_rows = [{"window_id": window,
                          **{key: value for key, value in values.items()
                             if key != "application_iterations"},
                          "application_iterations": len(values.get("application_iterations", set())),
                          "application_iteration_ids": ":".join(str(iteration) for iteration in
                              sorted(values.get("application_iterations", set())))}
                         for window, values in sorted(contributions.items(), key=lambda pair: str(pair[0]))]
    inactive_dialog_summary = {"summary_events": len(inactive_dialog_summaries),
        "processing_calls": sum(row["processing_calls"] for row in inactive_dialog_summaries),
        "zero_contribution_calls": sum(row["zero_contribution_calls"] for row in inactive_dialog_summaries),
        "calls_contributing_dirty_regions": sum(row["calls_contributing_dirty_regions"]
                                                 for row in inactive_dialog_summaries),
        "dirty_regions": sum(row["dirty_regions"] for row in inactive_dialog_summaries)}
    predicate_rows = [{"predicate": name, **predicate_totals[name]}
                      for name in predicate_names]
    reuse_rows = [{"gui_publication_identity": ":".join(map(str, key)),
                   "successful_composition_admissions": value["composition_transactions"],
                   "distinct_correlated_content_generations": len(value["content_generations"]),
                   "distinct_application_iterations": len(value["application_iterations"]),
                   "reuse_observed": len(value["application_iterations"]) > 1}
                  for key, value in sorted(composition_reuse.items(), key=lambda pair: pair[0])]
    rejection_rows = [{"gui_publication_identity": ":".join(map(str, key)),
                       "rejected_attempts": value["rejected_attempts"],
                       "distinct_application_iterations": len(value["application_iterations"])}
                      for key, value in sorted(composition_rejections.items(), key=lambda pair: pair[0])]
    fullscreen_propagation = [row for row in propagation
                              if row["destination_is_fullscreen_video"]]
    reports = {
        "gui_invalidation_origins": origins,
        "gui_invalidation_origin_groups": origin_groups,
        "gui_dialog_fullscreen_propagation": fullscreen_propagation,
        "gui_dialog_to_active_window_propagation": propagation,
        "gui_window_manager_mark_dirty_propagation": manager_propagation,
        "gui_window_dirty_contributions": contribution_rows,
        "gui_inactive_dialog_contribution_summary": inactive_dialog_summaries,
        "gui_inactive_dialog_contribution_totals": inactive_dialog_summary,
        "gui_invalidation_latch_lifecycle": latch_lifecycle,
        "gui_unrendered_gui_checks": unrendered_checks,
        "gui_retention_eligibility": retention,
        "gui_retention_predicates": predicate_rows,
        "gui_reconstruction_disposition": reconstruction,
        "gui_publication_reuse": reuse_rows,
        "gui_composition_rejections": rejection_rows,
    }
    if outdir is not None:
        specs = {
            "gui_invalidation_origins": (origins, ["seq", "mono_ns", "origin", "window_id",
                "source_window_id", "destination_window_id", "control_id", "control_type",
                "previous_dirty_bits", "resulting_dirty_bits",
                "requested_dirty_bits", "parent_control_id", "cause", "application_iteration",
                "process_time_ms", "region_width", "region_height", "animated",
                "culling_changed", "entry_invalidated", "render_region_changed", "rect_x1",
                "rect_y1", "rect_x2", "rect_y2"]),
            "gui_invalidation_origin_groups": (origin_groups,
                ["window_id", "control_id", "cause", "origin_count"]),
            "gui_dialog_fullscreen_propagation": (fullscreen_propagation,
                ["seq", "mono_ns", "origin", "source_window_id", "destination_window_id",
                 "source_dirty_bits", "destination_dirty_bits_after", "application_iteration",
                 "destination_is_fullscreen_video"]),
            "gui_dialog_to_active_window_propagation": (propagation, ["seq", "mono_ns", "origin",
                "source_window_id", "destination_window_id", "source_dirty_bits",
                "destination_dirty_bits_after", "application_iteration",
                "destination_is_fullscreen_video"]),
            "gui_window_manager_mark_dirty_propagation": (manager_propagation,
                ["seq", "mono_ns", "origin", "source_window_id", "destination_window_id",
                 "cause", "application_iteration", "rect_x1", "rect_y1", "rect_x2", "rect_y2"]),
            "gui_window_dirty_contributions": (contribution_rows,
                ["window_id", "total_processing_calls", "zero_contribution_calls",
                 "calls_contributing_dirty_regions", "dirty_regions", "dialog_running",
                 "application_iterations", "application_iteration_ids"]),
            "gui_inactive_dialog_contribution_summary": (inactive_dialog_summaries,
                ["seq", "mono_ns", "application_iteration", "processing_calls",
                 "zero_contribution_calls", "calls_contributing_dirty_regions", "dirty_regions"]),
            "gui_invalidation_latch_lifecycle": (latch_lifecycle,
                ["seq", "mono_ns", "application_iteration", "latch_kind", "transition",
                 "source", "window_id", "dirty_region_count", "rect_x1", "rect_y1",
                 "rect_x2", "rect_y2", "event_value"]),
            "gui_unrendered_gui_checks": (unrendered_checks,
                ["seq", "mono_ns", "application_iteration", "authority", "rejecting_window_id",
                 "evaluated_mask", "pending_invalidation", "unrendered_latch",
                 "dirty_region_count", "fullscreen_state", "standard_osd_state",
                 "companion_dialog_state", "companion_dialogs_examined", "returned_unrendered"]),
            "gui_retention_eligibility": (retention, ["seq", "mono_ns", "application_iteration",
                "retention_enabled", "evaluated_mask", "passed_mask", "first_failed_predicate",
                "retained", "fullscreen_video", "active_window", "gui_scheduled",
                "forced_reconstruction", "native_vulkan_retention"]),
            "gui_retention_predicates": (predicate_rows,
                ["predicate", "passed", "rejected", "unevaluated"]),
            "gui_reconstruction_disposition": (reconstruction, ["seq", "mono_ns",
                "application_iteration", "previously_unrendered", "rendered", "unrendered_restored",
                "buffer_age", "dirty_region_count", "active_window", "video_osd_visible"]),
            "gui_publication_reuse": (reuse_rows, ["gui_publication_identity",
                "successful_composition_admissions", "distinct_correlated_content_generations",
                "distinct_application_iterations", "reuse_observed"]),
            "gui_composition_rejections": (rejection_rows,
                ["gui_publication_identity", "rejected_attempts",
                 "distinct_application_iterations"]),
        }
        for name, (rows, fields) in specs.items():
            write_csv(outdir / f"{name}.csv", rows, fields)
        with (outdir / "gui_causality_coverage.json").open("w", encoding="utf-8") as output:
            json.dump({"status": "INSTRUMENTED" if retention else "MISSING_INSTRUMENTATION",
                       "retention_event_count": len(retention),
                       "origin_event_count": len(origins),
                       "dirty_contribution_processing_calls": sum(
                           row["total_processing_calls"] for row in contribution_rows),
                       "inactive_dialog_processing_calls": inactive_dialog_summary["processing_calls"],
                       "invalidation_latch_event_count": len(latch_lifecycle),
                       "unrendered_check_event_count": len(unrendered_checks),
                       "zero_counts_are_distinct_from_missing": True,
                       "zero_counts_are_distinct_from_missing": True,
                       "unrendered_rejection_event_count": sum(
                           row["first_failed_predicate"] == "no_unrendered_gui_changes"
                           for row in retention)}, output, indent=2)
    return reports


def build_gui_application_causality(events, outdir=None, timeline_iterations=None,
                                   retention_rejection_reason=None):
    """Join scheduler decisions, signal generations and exact output progress waits."""
    wake_notifications = []
    for event in events:
        if event["component"] == 21 and event["reason"] == 40:
            f = event["facts"]
            wake_notifications.append({"seq": event["seq"], "mono_ns": event["mono_ns"],
                                       "reason_code": event["result"],
                                       "generation_before": f[0], "generation_after": f[1],
                                       "related_identity": f[2], "issued_ns": f[3],
                                       "signal_identity": f[4]})
    wake_rows = []
    for event in events:
        if event["component"] != 21 or event["reason"] != 75:
            continue
        f = event["facts"]
        joined = [item for item in wake_notifications
                  if item["signal_identity"] == f[9] and
                  item["generation_before"] >= f[1] and
                  item["generation_after"] <= f[2]]
        reason_codes = sorted({item["reason_code"] for item in joined})
        reasons = {0: "UNSPECIFIED", 1: "APP_INPUT", 2: "GUI_STATE", 3: "MESSAGE",
                   4: "WAYLAND_INPUT", 5: "FRAME_CALLBACK", 6: "CALLBACK_INVALIDATED",
                   7: "OUTPUT_ENVIRONMENT", 8: "CLOSE", 9: "PRESENTATION_FEEDBACK",
                   10: "VIDEO_ADMISSION", 11: "VIDEO_QUEUE_REPLENISHMENT", 12: "GPU_COMPLETION",
                   13: "SCRIPT_WORK"}
        flags = f[7]
        wake_rows.append({"seq": event["seq"], "mono_ns": event["mono_ns"],
                          "application_iteration": f[0],
                          "wake_generation_before": f[1], "wake_generation_after": f[2],
                          "notified": f[3], "closed_at_return": f[4],
                          "elapsed_ns": f[5], "requested_wait_ns": f[6],
                          "wait_flags": flags,
                          "wait_mode": ("VIDEO_ADMISSION" if flags & 1 else
                                        "OUTPUT" if flags & 2 else
                                        "PRESENTATION_RELEASE" if flags & 4 else
                                        "FRAME_CALLBACK" if flags & 8 else
                                        "PRESENTATION_FEEDBACK_OR_IDLE"),
                          "joined_notification_count": len(joined),
                          "joined_wake_causes": ",".join(reasons.get(code, f"UNKNOWN_{code}")
                                                       for code in reason_codes) if joined else
                                                ("NO_NOTIFICATION" if not f[3] else
                                                 "NOT_INSTRUMENTED_OR_LOST"),
                          "cause_attribution": "ALL_GENERATION_MATCHES_NO_SINGLE_CAUSE_INFERRED",
                          "pending_frame_callback_identity": f[8],
                          "signal_identity": f[9]})

    producer_rows = []
    producer_state_by_iteration = {}
    for event in events:
        if event["component"] != 21 or event["reason"] != 74:
            continue
        f = event["facts"]
        if event["event"] == 12:
            producer_state_by_iteration[f[0]] = {
                "producer_observation_status": "ACQUIRED" if event["result"] == 0 else
                                              "BUSY" if event["result"] == 1 else
                                              f"UNKNOWN_{event['result']}",
                "producer_source": f"{f[3]}:{f[4]}:{f[5]}",
                "pending_ticket": f"{f[6]}:{f[7]}" if f[6] or f[7] else "NONE",
                "producer_work_generation": f[8], "producer_state_flags": f[9],
                "execution_context_generation": f[10], "target_generation": f[11]}
    for event in events:
        if event["component"] != 21 or event["reason"] != 74 or event["event"] not in (1, 5):
            continue
        f = event["facts"]
        if event["event"] in (1, 5):
            evaluated, passed, failed = f[4], f[5], f[6]
            producer_observation_status = (
                "NOT_EVALUATED" if not (evaluated & (1 << 13)) else
                "ACQUIRED" if f[9] == 0 and passed & (1 << 13) else
                "BUSY_OR_UNAVAILABLE" if f[9] == 1 else
                f"UNKNOWN_{f[9]}")
            if event["result"]:
                classification = "WAIT_ADMITTED"
            elif failed == 9:
                classification = "SCHEDULER_REJECTED"
            elif failed in (0, 8, 10, 11, 12, 13, 14, 23, 24, 27, 28, 29, 30):
                classification = "RUNTIME_REJECTED"
            else:
                classification = "OWNER_OR_RUNTIME_WORK_PENDING"
            producer_rows.append({"seq": event["seq"], "mono_ns": event["mono_ns"],
                                 "application_iteration": f[1],
                                 "decision": "ADMIT" if event["result"] else "REJECT",
                                 "classification": classification,
                                 "runtime_owner": f[2], "runtime_generation": f[3],
                                 "evaluated_mask": evaluated, "passed_mask": passed,
                                 "first_failed_predicate": failed,
                                 "presentation_feedback_identity": f[7],
                                 "progression_calls": f[8],
                                 "producer_observation_status": producer_observation_status,
                                 "producer_work_generation": f[10],
                                 "producer_source_sequence": f[11],
                                 "predicate_state": producer_state_by_iteration.get(f[1], {})})

    output_starts = {}
    output_rows = []
    for event in events:
        if event["component"] != 21 or event["reason"] != 76:
            continue
        f = event["facts"]
        if event["event"] == 13:
            output_starts[f[0]] = event
        elif event["event"] == 14:
            begin = output_starts.pop(f[0], None)
            flags = begin["facts"][3] if begin else "NOT_OBSERVED"
            output_rows.append({"span_identity": f[0], "application_iteration": f[1],
                                "start_seq": begin["seq"] if begin else "",
                                "end_seq": event["seq"],
                                "requested_wait_ns": f[2], "actual_wait_ns": f[3],
                                "backend_wait_ns": f[4],
                                "outcome": {0: "UNAVAILABLE", 1: "PROGRESSED",
                                            2: "TIMED_OUT", 3: "INTERRUPTED"}.get(event["result"],
                                                               f"UNKNOWN_{event['result']}"),
                                "wait_flags": flags, "runtime_owner": f[5],
                                "runtime_generation": f[6],
                                "execution_context_generation": f[7],
                                "queue_coordinate": f"{f[8] >> 32}:{f[8] & 0xffffffff}",
                                "completion_counter_at_entry": f[9],
                                "awaited_completion_counter": f[10],
                                "wait_issued": f[11],
                                "runtime_identity_status": "EXACT" if f[5] and f[6] else
                                                          "NOT_OBSERVED"})
    output_summary = []
    output_groups = defaultdict(list)
    for row in output_rows:
        output_groups[row["outcome"]].append(row)
    for outcome, rows in sorted(output_groups.items()):
        durations = sorted(row["actual_wait_ns"] for row in rows)
        output_summary.append({"outcome": outcome, "wait_count": len(rows),
                               "min_actual_wait_ns": durations[0],
                               "median_actual_wait_ns": durations[len(durations) // 2],
                               "max_actual_wait_ns": durations[-1],
                               "mean_actual_wait_ns": sum(durations) // len(durations)})

    iteration_candidates = []
    for row in producer_rows:
        iteration_candidates.append((row["seq"], row["application_iteration"]))
    rejection_names = [
        "gui_scheduled", "no_forced_reconstruction", "fullscreen_video", "retention_enabled",
        "video_rendering", "not_player_menu", "no_player_gui_work",
        "no_previous_player_gui_work", "output_not_blocked", "no_unrendered_gui_changes",
        "stable_osd", "stereo_off", "dirty_visualization_off", "smart_redraw_off",
        "video_layer", "backend_retained_composite",
    ]
    selected_iterations = list(dict.fromkeys(int(value) for value in (timeline_iterations or [])))
    rejection_reason_name = None
    if retention_rejection_reason is not None:
        if isinstance(retention_rejection_reason, int) or str(retention_rejection_reason).isdigit():
            rejection_id = int(retention_rejection_reason)
            if rejection_id < 0 or rejection_id >= len(rejection_names):
                raise ValueError(f"unknown GUI retention rejection predicate id: {rejection_id}")
            rejection_reason_name = rejection_names[rejection_id]
        else:
            rejection_reason_name = str(retention_rejection_reason).strip().lower()
            if rejection_reason_name not in rejection_names:
                raise ValueError(f"unknown GUI retention rejection reason: {retention_rejection_reason}")
    for event in events:
        if event["component"] == 21 and event["reason"] == 73:
            iteration = event["facts"][1]
            iteration_candidates.append((event["seq"], iteration))
            failed = event["facts"][5]
            failed_name = rejection_names[failed] if failed < len(rejection_names) else "NONE_OR_UNKNOWN"
            if rejection_reason_name is not None and failed_name == rejection_reason_name:
                if iteration not in selected_iterations:
                    selected_iterations.append(iteration)
    if timeline_iterations is None and rejection_reason_name is None:
        selected_iterations = []
        for _, iteration in sorted(iteration_candidates):
            if iteration not in selected_iterations:
                selected_iterations.append(iteration)
            if len(selected_iterations) == 20:
                break
    selected = set(selected_iterations)
    timeline_rows = []
    for event in events:
        if event["component"] == 21:
            reason = event["reason"]
            f = event["facts"]
            if reason in (16, 72, 73, 77, 78, 79):
                iteration = f[1]
            elif reason == 67:
                iteration = f[8]
            elif reason == 68:
                iteration = f[8] if f[11] == 0x47554950524f50 else f[1]
            elif reason == 69:
                iteration = f[11]
            elif reason == 70:
                iteration = f[1]
            elif reason == 71:
                iteration = f[5]
            elif reason == 74:
                iteration = f[0] if event["event"] == 12 else f[1]
            elif reason in (75, 76):
                iteration = f[0] if reason == 75 else f[1]
            elif reason in (25, 28):
                iteration = f[1]
            else:
                continue
            if iteration in selected:
                timeline_rows.append({"application_iteration": iteration,
                                      "seq": event["seq"], "mono_ns": event["mono_ns"],
                                      "component": COMPONENTS.get(event["component"], "unknown"),
                                      "event": EVENTS.get(event["event"], "unknown"),
                                      "reason": event["reason"], "result": event["result"],
                                      "facts": ":".join(map(str, f))})
        elif event["component"] == 13 and event["reason"] == 310:
            iteration = event["facts"][0]
            if iteration in selected:
                timeline_rows.append({"application_iteration": iteration,
                                      "seq": event["seq"], "mono_ns": event["mono_ns"],
                                      "component": COMPONENTS.get(event["component"], "unknown"),
                                      "event": EVENTS.get(event["event"], "unknown"),
                                      "reason": event["reason"], "result": event["result"],
                                      "facts": ":".join(map(str, event["facts"]))})
    reports = {"application_wake_attribution": wake_rows,
               "producer_wait_decisions": producer_rows,
               "application_output_waits": output_rows,
               "application_output_wait_summary": output_summary,
               "gui_application_iteration_timeline": timeline_rows,
               "selected_application_iterations": selected_iterations,
               "timeline_selection": {
                   "mode": ("EXPLICIT_ITERATIONS_AND_OR_REJECTION_REASON"
                            if timeline_iterations is not None or rejection_reason_name is not None
                            else "DEFAULT_FIRST_20_RELEVANT_ITERATIONS"),
                   "requested_iterations": list(timeline_iterations or []),
                   "retention_rejection_reason": rejection_reason_name,
                   "selected_iterations": selected_iterations,
                   "default_limit_applied": timeline_iterations is None and
                                            rejection_reason_name is None}}
    if outdir is not None:
        specs = {
            "application_wake_attribution": (wake_rows, ["seq", "mono_ns", "application_iteration",
                "wake_generation_before", "wake_generation_after", "notified", "closed_at_return",
                "elapsed_ns", "requested_wait_ns", "wait_flags", "wait_mode",
                "joined_notification_count", "joined_wake_causes", "cause_attribution",
                "pending_frame_callback_identity", "signal_identity"]),
            "producer_wait_decisions": (producer_rows, ["seq", "mono_ns", "application_iteration",
                "decision", "classification", "runtime_owner", "runtime_generation",
                "evaluated_mask", "passed_mask", "first_failed_predicate",
                "presentation_feedback_identity", "progression_calls",
                "producer_observation_status", "producer_work_generation",
                "producer_source_sequence", "predicate_state"]),
            "application_output_waits": (output_rows, ["span_identity", "application_iteration",
                "start_seq", "end_seq", "requested_wait_ns", "actual_wait_ns", "backend_wait_ns",
                "outcome", "wait_flags", "runtime_owner", "runtime_generation",
                "execution_context_generation", "queue_coordinate", "completion_counter_at_entry",
                "awaited_completion_counter", "wait_issued", "runtime_identity_status"]),
            "application_output_wait_summary": (output_summary, ["outcome", "wait_count",
                "min_actual_wait_ns", "median_actual_wait_ns", "max_actual_wait_ns",
                "mean_actual_wait_ns"]),
            "gui_application_iteration_timeline": (timeline_rows, ["application_iteration", "seq",
                "mono_ns", "component", "event", "reason", "result", "facts"]),
        }
        for name, (rows, fields) in specs.items():
            write_csv(outdir / f"{name}.csv", rows, fields)
        with (outdir / "gui_application_timeline_selection.json").open(
                "w", encoding="utf-8") as output:
            json.dump({**reports["timeline_selection"],
                       "missing_instrumentation_is_not_zero": True}, output, indent=2)
    return reports


def build_gui_progression_reports(events, native_attempts):
    """Build joined application/input/GUI/Wayland views from exact local correlations."""
    app_events = [e for e in events if e["component"] == 21]
    output_events = [e for e in events if e["component"] == 22]
    starts = {}
    spans = []
    for e in app_events:
        if e["event"] == 13:
            starts[(e["reason"], e["facts"][0])] = e
        elif e["event"] == 14:
            begin = starts.get((e["reason"], e["facts"][0]))
            if begin:
                spans.append({
                    "operation_id": e["facts"][0], "application_iteration": e["facts"][1],
                    "operation": GUI_PATH_REASONS.get(e["reason"], f"REASON_{e['reason']}"),
                    "reason": e["reason"], "start_seq": begin["seq"], "end_seq": e["seq"],
                    "start_ns": begin["mono_ns"], "end_ns": e["mono_ns"],
                    "duration_ns": e["facts"][11], "result": e["result"],
                    "facts": ":".join(str(v) for v in e["facts"][2:11]),
                })
    spans.sort(key=lambda row: (row["start_ns"], row["start_seq"]))
    last_by_operation = {}
    intervals = []
    for row in spans:
        previous = last_by_operation.get(row["operation"])
        row["interval_since_previous_ns"] = (
            row["start_ns"] - previous if previous is not None else "")
        if previous is not None:
            intervals.append((row["operation"], row["interval_since_previous_ns"]))
        last_by_operation[row["operation"]] = row["start_ns"]
    starts_by_iteration = defaultdict(list)
    for row in spans:
        starts_by_iteration[row["application_iteration"]].append(row)

    commits = []
    for e in events:
        if e["component"] != 6 or e["reason"] != 118:
            continue
        f = e["facts"]
        # Native-linked commit correlations carry the application iteration in fact 11 and
        # feedback ID in fact 4. Direct commits carry their app iteration in fact 4.
        app_iteration = f[11] if f[11] else f[4]
        feedback_id = f[4] if f[11] else 0
        commits.append({"seq": e["seq"], "mono_ns": e["mono_ns"],
                        "commit_identity": f[0], "surface_generation": f[1],
                        "application_iteration": app_iteration,
                        "feedback_id": feedback_id, "facts": f})
    attempt_by_feedback = {row["feedback_id"]: row for row in native_attempts
                           if row.get("feedback_id")}

    input_ids = set()
    input_arrival = {}
    input_type = {}
    input_key = {}
    repeat_ordinal = {}
    input_delivery = {}
    inbound_queue = {}
    action_by_input = defaultdict(list)
    navigation_by_input = defaultdict(list)
    repeat_config = []
    content_by_iteration = defaultdict(list)
    redraw_by_iteration = defaultdict(list)
    for e in app_events:
        f = e["facts"]
        if e["reason"] == 8:
            input_ids.add(f[0]); input_arrival[f[0]] = f[3]; input_type[f[0]] = f[2]
            input_key[f[0]] = f[5:9]
            repeat_ordinal[f[0]] = f[9] if len(f) > 9 else 0
        elif e["reason"] == 9:
            input_ids.add(f[0]); input_delivery[f[0]] = e["mono_ns"]
        elif e["reason"] == 10:
            input_ids.add(f[0]); inbound_queue[f[0]] = e["mono_ns"]
        elif e["reason"] == 23:
            action_by_input[f[0]].append(e)
        elif e["reason"] == 24:
            repeat_config.append(e)
        elif e["reason"] == 25:
            content_by_iteration[f[1]].append(e)
        elif e["reason"] == 26:
            navigation_by_input[f[1]].append(e)
        elif e["reason"] == 7:
            redraw_by_iteration[f[1]].append(e)
        elif e["reason"] == 11:
            # Span facts are operation, app iteration, then input identity and event type.
            if e["event"] == 13:
                input_ids.add(f[2])

    consumed_by_input = defaultdict(list)
    for row in spans:
        if row["operation"] == "APP_INPUT_CONSUMED":
            # Span detail fact 0 is input identity; fact 1 is event type; fact 2 is queue delay.
            details = row["facts"].split(":")
            if details and details[0].isdigit():
                consumed_by_input[int(details[0])].append(row)
    dirty_by_input = defaultdict(list)
    for e in app_events:
        if e["reason"] == 16:
            dirty_by_input[e["facts"][4]].append(e)

    input_rows = []
    # Keep all exact physical attempts. A target/content tuple can be observed more than once
    # (for example after reuse or repeated diagnostic records); silently overwriting one record
    # would turn an ambiguous provenance edge into a false exact match.
    gui_work_submissions = defaultdict(list)
    gui_work_completions = defaultdict(list)
    gui_composition_transactions = defaultdict(list)
    for event in app_events:
        facts = event["facts"]
        if event["reason"] == 27:
            key = tuple(facts[index] for index in range(4, 9))
            gui_work_submissions[key].append(event)
        elif event["reason"] == 28:
            key = tuple(facts[index] for index in range(2, 7))
            gui_work_completions[key].append(event)
    for event in events:
        # Component 13 / reason 313 is emitted by the composition executor after it has
        # acquired its output lease and bound the exact GUI content identity. Component 16 /
        # reason 313 is only the coordinator's pre-Execute diagnostic input snapshot; do not
        # mistake that earlier observation for execution admission.
        if event["component"] == 13 and event["reason"] == 313:
            facts = event["facts"]
            key = (facts[8], facts[9], facts[10], facts[11], facts[7])
            gui_composition_transactions[key].append(event)
    for input_id in sorted(i for i in input_ids if i):
        consumed = consumed_by_input.get(input_id, [])
        iteration = consumed[0]["application_iteration"] if consumed else 0
        app_spans = starts_by_iteration.get(iteration, []) if iteration else []
        fm = next((r for r in app_spans if r["operation"] == "APPLICATION_FRAME_MOVE"), None)
        render = next((r for r in app_spans if r["operation"] == "APPLICATION_RENDER"), None)
        present = next((r for r in app_spans if r["operation"] == "PRESENT_RENDER"), None)
        redraw = next(iter(sorted(redraw_by_iteration.get(iteration, []),
                                  key=lambda event: (event["mono_ns"], event["seq"]))), None)
        dirty = dirty_by_input.get(input_id, [])
        commit = next((c for c in commits if c["application_iteration"] == iteration), None)
        attempt = attempt_by_feedback.get(commit["feedback_id"]) if commit and commit["feedback_id"] else None
        input_actions = action_by_input.get(input_id, [])
        input_actions.sort(key=lambda event: (event["mono_ns"], event["seq"]))
        latest_repeat = next((event for event in reversed(repeat_config)
                              if not input_arrival.get(input_id) or
                              event["mono_ns"] <= input_arrival.get(input_id)), None)
        consumed_end_ns = consumed[0]["end_ns"] if consumed else 0
        completed_content = next((event for event in sorted(
            content_by_iteration.get(iteration, []), key=lambda item: (item["mono_ns"], item["seq"]))
            if event["mono_ns"] >= consumed_end_ns), None)
        action_facts = [event["facts"] for event in input_actions]
        navigation_events = sorted(navigation_by_input.get(input_id, []),
                                   key=lambda event: (event["mono_ns"], event["seq"]))
        content_facts = completed_content["facts"] if completed_content else []
        target_key = (tuple(content_facts[index] for index in (3, 4, 10, 5, 7))
                      if completed_content and len(content_facts) > 10 else ())
        submission_candidates = ([candidate for candidate in gui_work_submissions.get(target_key, [])]
                                 if completed_content else [])
        target_submission = submission_candidates[0] if len(submission_candidates) == 1 else None
        completion_candidates = gui_work_completions.get(target_key, [])
        target_completion = None
        if target_submission:
            exact_completions = [candidate for candidate in completion_candidates
                                 if candidate["facts"][7] == target_submission["facts"][10] and
                                 candidate["facts"][8] == target_submission["facts"][11] and
                                 candidate["mono_ns"] >= target_submission["mono_ns"]]
            if len(exact_completions) == 1:
                target_completion = exact_completions[0]
        target_completion_matches = bool(
            target_submission and target_completion and
            target_completion["facts"][7] == target_submission["facts"][10] and
            target_completion["facts"][8] == target_submission["facts"][11])
        key_facts = input_key.get(input_id, [0, 0, 0, 0])
        input_rows.append({
            "input_identity": input_id, "event_type": input_type.get(input_id, ""),
            "input_arrival_ns": input_arrival.get(input_id, ""),
            "wayland_delivery_ns": input_delivery.get(input_id, ""),
            "application_queue_ns": inbound_queue.get(input_id, ""),
            "application_consumed_ns": consumed[0]["start_ns"] if consumed else "",
            "application_iteration": iteration,
            "frame_move_start_ns": fm["start_ns"] if fm else "",
            "gui_invalidation_seq": dirty[0]["start_seq"] if dirty else "",
            "gui_invalidation_count": len(dirty),
            "render_start_ns": render["start_ns"] if render else "",
            "gui_render_eligibility": redraw["result"] if redraw else "NOT_RECORDED",
            "gui_render_decision_seq": redraw["seq"] if redraw else "",
            "gui_render_decision_facts": ":".join(str(value) for value in redraw["facts"])
                if redraw else "",
            "application_render_result": render["result"] if render else "NOT_RECORDED",
            "present_render_start_ns": present["start_ns"] if present else "",
            "surface_commit_identity": commit["commit_identity"] if commit else "",
            "surface_commit_ns": commit["mono_ns"] if commit else "",
            "feedback_id": commit["feedback_id"] if commit else "",
            "native_attempt_ns": attempt.get("native_attempt_mono_ns", "") if attempt else "",
            "feedback_outcome": attempt.get("feedback_outcome", "") if attempt else "",
            "key_scancode": key_facts[0] if len(key_facts) > 0 else 0,
            "key_symbol": key_facts[1] if len(key_facts) > 1 else 0,
            "key_unicode": key_facts[2] if len(key_facts) > 2 else 0,
            "key_modifiers": key_facts[3] if len(key_facts) > 3 else 0,
            "repeat_ordinal": repeat_ordinal.get(input_id, 0),
            "action_dispatch_count": len(action_facts),
            "action_ids": ";".join(str(f[6]) for f in action_facts),
            "action_handled": ";".join(str(f[7]) for f in action_facts),
            "window_before_after": ";".join(f"{f[8]}:{f[10]}" for f in action_facts),
            "focus_before_after": ";".join(f"{f[9]}:{f[11]}" for f in action_facts),
            "navigation_mutation_count": len(navigation_events),
            "navigation_mutation_ids": ";".join(str(e["facts"][0]) for e in navigation_events),
            "navigation_control_ids": ";".join(str(e["facts"][4]) for e in navigation_events),
            "navigation_action_ids": ";".join(str(e["facts"][5]) for e in navigation_events),
            "navigation_hold_time_ms": ";".join(str(e["facts"][6]) for e in navigation_events),
            "selection_before_after": ";".join(
                f"{_signed_from_u64(e['facts'][7])}:{_signed_from_u64(e['facts'][8])}"
                                                   for e in navigation_events),
            "hold_accumulator_before_after_micros": ";".join(
                f"{e['facts'][9]}:{e['facts'][10]}" for e in navigation_events),
            "move_calls": ";".join(str(e["facts"][11] & 0xffffffff)
                                     for e in navigation_events),
            "hold_frame_duration_ms": ";".join(str(e["facts"][11] >> 32)
                                                 for e in navigation_events),
            "selection_changed": ";".join(str(int(e["facts"][7] != e["facts"][8]))
                                             for e in navigation_events),
            "repeat_rate_cps": latest_repeat["facts"][1] if latest_repeat else "NOT_RECORDED",
            "repeat_delay_ms": latest_repeat["facts"][2] if latest_repeat else "NOT_RECORDED",
            "repeat_interval_ms": latest_repeat["facts"][3] if latest_repeat else "NOT_RECORDED",
            "gui_content_generation": content_facts[7] if completed_content else "NO_COMPLETED_GUI_GENERATION_IN_ITERATION",
            "gui_content_navigation_mutation_identity": content_facts[9] if completed_content else "",
            "gui_content_target": (f"{content_facts[3]}:{content_facts[4]}:{content_facts[5]}"
                                   if completed_content else ""),
            "gui_content_generation_seq": completed_content["seq"] if completed_content else "",
            "gui_target_submission_seq": target_submission["seq"] if target_submission else "",
            "gui_target_command_instance": target_submission["facts"][9] if target_submission else "",
            "gui_target_completion_token": target_submission["facts"][10] if target_submission else "",
            "gui_target_completion_seq": target_completion["seq"] if target_completion else "",
            "gui_target_completed_token": target_completion["facts"][7] if target_completion else "",
            "gui_target_gpu_completion": target_completion_matches,
            "gui_target_submission_join": (
                "EXACT_SUBMISSION" if target_submission else
                "AMBIGUOUS_SUBMISSION" if len(submission_candidates) > 1 else
                "NO_MATCHING_SUBMISSION_RECORDED" if not submission_candidates else
                "MISSING_IDENTITY_FIELDS"),
            "gui_target_completion_join": (
                "EXACT_COMPLETION" if target_completion_matches else
                "AMBIGUOUS_COMPLETION" if target_submission and len([
                    candidate for candidate in completion_candidates
                    if candidate["facts"][7] == target_submission["facts"][10] and
                    candidate["facts"][8] == target_submission["facts"][11] and
                    candidate["mono_ns"] >= target_submission["mono_ns"]]) > 1 else
                "SUBMISSION_PENDING" if target_submission and not completion_candidates else
                "COMPLETION_IDENTITY_MISMATCH" if target_submission and completion_candidates else
                "NO_EXACT_SUBMISSION"),
            "join_quality": ("EXACT_INPUT_AND_APP_ITERATION;PRESENTATION_BY_FEEDBACK_ID"
                             if attempt else "EXACT_INPUT_AND_APP_ITERATION;NO_MATCHED_NATIVE_PRESENT"),
        })

    navigation_rows = []
    navigation_target_rows = []
    # A completed GUI content event is not necessarily caused by navigation. In the
    # production schema, input/mutation fields are explicitly zero for snapshots made
    # without a navigation mutation (startup, redraw, unrelated GUI change). Do not
    # classify those legitimate snapshots as malformed target identities. Mutation-to-
    # target association is reported separately from the exact target lifecycle join.
    for e in events:
        if e["component"] == 21 and e["reason"] == 25:
            f = e["facts"]
            # Content-generation completion facts are [diag, iteration, input, pool, slot,
            # targetGen, previousContentGen, contentGen, imageGen, mutation, slotGen, ...].
            # Submission facts independently record pool/slot/slotGen/targetGen/contentGen.
            # Join those exact target dimensions plus the existing semantic mutation/input IDs;
            # never compare the semantic mutation counter with content generation.
            target_key = (f[3], f[4], f[10], f[5], f[7])
            submission_candidates = [candidate for candidate in gui_work_submissions.get(target_key, [])
                                     if (not f[9] or candidate["facts"][2] == f[9]) and
                                     (not f[2] or candidate["facts"][3] == f[2])]
            submission = submission_candidates[0] if len(submission_candidates) == 1 else None
            completion_candidates = gui_work_completions.get(target_key, [])
            exact_completions = ([candidate for candidate in completion_candidates
                                  if submission and
                                  candidate["facts"][7] == submission["facts"][10] and
                                  candidate["facts"][8] == submission["facts"][11] and
                                  candidate["mono_ns"] >= submission["mono_ns"]])
            completion = exact_completions[0] if len(exact_completions) == 1 else None
            completion_matches = bool(submission and completion)
            composition_candidates = gui_composition_transactions.get(target_key, [])
            composition_event = composition_candidates[0] if composition_candidates else None
            # Slot zero is a valid physical slot index; only generation/content identities
            # (not the index itself) are required to be non-zero.
            if not target_key[0] or not target_key[2] or not target_key[3] or not target_key[4]:
                join = "MISSING_TARGET_IDENTITY_FIELDS"
            elif len(submission_candidates) > 1:
                join = "AMBIGUOUS_SUBMISSION"
            elif submission and len(exact_completions) > 1:
                join = "AMBIGUOUS_COMPLETION"
            elif submission and completion:
                join = "EXACT_SUBMISSION_AND_COMPLETION"
            elif submission:
                join = "SUBMISSION_PENDING"
            else:
                later_same_slot_content = any(
                    candidate["facts"][4] == f[4] and candidate["facts"][10] == f[10] and
                    candidate["facts"][3] == f[3] and candidate["facts"][5] == f[5] and
                    candidate["facts"][7] > f[7] and
                    candidate["mono_ns"] > e["mono_ns"]
                    for candidate in events
                    if candidate["component"] == 21 and candidate["reason"] == 25)
                join = ("SUPERSEDED_BEFORE_TARGET_SUBMISSION" if later_same_slot_content else
                        "NO_MATCHING_TARGET_EVENT_RECORDED")
            navigation_target_rows.append({
                "mutation_identity": f[9], "input_identity": f[2],
                "application_iteration": f[1], "content_generation_seq": e["seq"],
                "content_generation": f[7],
                "target_identity": f"{f[3]}:{f[4]}:{f[10]}:{f[5]}",
                "submission_seq": submission["seq"] if submission else "",
                "command_instance": submission["facts"][9] if submission else "",
                "completion_token": submission["facts"][10] if submission else "",
                "completion_seq": completion["seq"] if completion else "",
                "completed_token": completion["facts"][7] if completion else "",
                "gpu_completion_observed": completion_matches,
                "completion_join": join,
                "submission_join": ("EXACT_SUBMISSION" if submission else join),
                "composition_join": ("EXACT_GUI_TARGET_CONTENT" if composition_event else
                                     "NO_COMPOSITION_TRANSACTION_RECORDED"),
                "composition_seq": composition_event["seq"] if composition_event else "",
                "composition_transaction_count": len(composition_candidates),
                "composition_transaction_seqs": ";".join(
                    str(candidate["seq"]) for candidate in composition_candidates),
                "composition_opportunity_identity": "NOT_RECORDED",
                "composition_source_ticket": (
                    f"{composition_event['facts'][2]}:{composition_event['facts'][3]}:"
                    f"{composition_event['facts'][4]};ticket="
                    f"{composition_event['facts'][5]}:{composition_event['facts'][6]}"
                    if composition_event else ""),
                "semantic_association": ("EXACT_MUTATION_AND_INPUT" if f[9] and f[2] else
                                         "SEMANTIC_LINK_NOT_RECORDED_ON_CONTENT_EVENT"),
            })
            continue
        if e["component"] != 21 or e["reason"] != 26:
            continue
        f = e["facts"]
        navigation_rows.append({
            "seq": e["seq"], "mono_ns": e["mono_ns"],
            "mutation_identity": f[0], "input_identity": f[1],
            "application_iteration": f[2], "repeat_ordinal": f[3],
            "container_identity": f[4], "action_id": f[5], "action_hold_time_ms": f[6],
            "selected_before": _signed_from_u64(f[7]),
            "selected_after": _signed_from_u64(f[8]),
            "selection_changed": _signed_from_u64(f[7]) != _signed_from_u64(f[8]),
            "hold_accumulator_before_micros": f[9],
            "hold_accumulator_after_micros": f[10],
            "frame_duration_ms": f[11] >> 32, "move_calls": f[11] & 0xffffffff,
            "action_handled": e["result"],
        })

    navigation_snapshot_rows = []
    navigation_mutations = [event for event in events
                            if event["component"] == 21 and event["reason"] == 26 and
                            _signed_from_u64(event["facts"][7]) !=
                            _signed_from_u64(event["facts"][8])]
    bound_snapshots = [event for event in events
                       if event["component"] == 21 and event["reason"] == 35 and
                       len(event["facts"]) >= 12]
    materialized_snapshots = [event for event in events
                              if event["component"] == 21 and event["reason"] == 36 and
                              len(event["facts"]) >= 12]
    gui_target_completions = [event for event in events
                              if event["component"] == 21 and event["reason"] == 28 and
                              len(event["facts"]) >= 9]
    for bound in bound_snapshots:
        facts = bound["facts"]
        target = tuple(facts[7:11])  # pool, slot, slot generation, target generation
        mutation_id, input_id, token = facts[2], facts[3], facts[11]
        submissions = [candidate for candidates in gui_work_submissions.values()
                       for candidate in candidates
                       if tuple(candidate["facts"][4:8]) == target and
                       candidate["facts"][2] == mutation_id and
                       candidate["facts"][3] == input_id and
                       candidate["facts"][10] == token and
                       candidate["mono_ns"] <= bound["mono_ns"]]
        submission = submissions[0] if len(submissions) == 1 else None
        completions = []
        if submission:
            completions = [candidate for candidate in gui_target_completions
                           if tuple(candidate["facts"][2:6]) == target and
                           candidate["facts"][7] == token and
                           candidate["facts"][8] == submission["facts"][11] and
                           candidate["mono_ns"] >= submission["mono_ns"]]
        completion = completions[0] if len(completions) == 1 else None
        materialized = [candidate for candidate in materialized_snapshots
                        if candidate["facts"][1] == facts[1] and
                        candidate["facts"][2] == mutation_id and
                        candidate["facts"][3] == input_id and
                        tuple(candidate["facts"][7:11]) == target and
                        candidate["mono_ns"] >= bound["mono_ns"]]
        materialized_event = materialized[0] if len(materialized) == 1 else None

        mutation_positions = {int(event["facts"][0]): index
                              for index, event in enumerate(navigation_mutations)}
        first_position = mutation_positions.get(facts[5]) if facts[5] else None
        last_position = mutation_positions.get(mutation_id)
        coalesced = []
        if last_position is not None:
            begin = first_position if first_position is not None else last_position
            coalesced = [int(event["facts"][0])
                         for event in navigation_mutations[begin:last_position + 1]]
        expected_mutations = facts[6] + 1
        navigation_snapshot_rows.append({
            "snapshot_sequence": facts[1], "bound_seq": bound["seq"],
            "mutation_identity": mutation_id, "input_identity": input_id,
            "mutation_application_iteration": facts[4],
            "coalesced_from_mutation_identity": facts[5],
            "coalesced_mutation_count": facts[6],
            "coalesced_mutation_identities": ";".join(map(str, coalesced)),
            "coalescing_join": ("EXACT_NAVIGATION_MUTATIONS"
                                if len(coalesced) == expected_mutations
                                else "MUTATION_SEQUENCE_INCOMPLETE"),
            "target_identity": ":".join(map(str, target)),
            "completion_token": token,
            "submission_seq": submission["seq"] if submission else "",
            "command_instance": submission["facts"][9] if submission else "",
            "submission_join": ("EXACT_TARGET_AND_TOKEN" if submission else
                                "AMBIGUOUS_SUBMISSION" if len(submissions) > 1 else
                                "NO_EXACT_SUBMISSION"),
            "completion_seq": completion["seq"] if completion else "",
            "completion_join": ("EXACT_COMPLETION" if completion else
                                "AMBIGUOUS_COMPLETION" if len(completions) > 1 else
                                "COMPLETION_NOT_OBSERVED" if submission else "NO_SUBMISSION"),
            "content_generation": materialized_event["facts"][11]
                if materialized_event else "",
            "content_materialization_seq": materialized_event["seq"]
                if materialized_event else "",
            "materialization_join": ("EXACT_SUCCESSFUL_CONTENT" if materialized_event else
                                     "NO_SUCCESSFUL_CONTENT_GENERATION_JOIN"),
        })

    owner_rows = []
    summary = []
    grouped = defaultdict(list)
    for row in spans:
        grouped[row["operation"]].append(row)
    for operation, records in sorted(grouped.items()):
        times = [r["start_ns"] for r in records]
        deltas = [b - a for a, b in zip(times, times[1:])]
        calls_per_second = ((len(records) - 1) * 1e9 / (times[-1] - times[0])
                            if len(times) > 1 and times[-1] > times[0] else 0.0)
        def percentile(values, fraction):
            if not values:
                return ""
            ordered = sorted(values)
            return ordered[max(0, math.ceil(fraction * len(ordered)) - 1)]
        summary.append({"operation": operation, "calls": len(records),
                        "calls_per_second": f"{calls_per_second:.6f}",
                        "interval_p50_ns": percentile(deltas, .50),
                        "interval_p90_ns": percentile(deltas, .90),
                        "interval_p99_ns": percentile(deltas, .99),
                        "interval_max_ns": max(deltas, default="")})
        for row in records:
            owner_rows.append({**row, "calls_per_second": f"{calls_per_second:.6f}"})

    gui_lifecycle = []
    for e in events:
        if (e["component"] == 21 and e["reason"] in (4, 5, 6, 16)) or \
                (e["component"] == 9 and 250 <= e["reason"] <= 262) or \
                e["component"] == 13:
            gui_lifecycle.append({"seq": e["seq"], "mono_ns": e["mono_ns"],
                                  "component": COMPONENTS.get(e["component"], e["component"]),
                                  "event": EVENTS.get(e["event"], "unknown"),
                                  "reason": e["reason"], "result": e["result"],
                                  "application_iteration": e["facts"][1]
                                      if e["component"] == 21 else "",
                                  "gui_generation_or_content": e["facts"][7]
                                      if e["component"] == 9 and e["reason"] in (251, 252, 255, 256, 260, 261)
                                      else "",
                                  "source": f"{e['facts'][0]}:{e['facts'][1]}:{e['facts'][2]}"
                                      if e["component"] == 13 else "",
                                  "facts": ":".join(str(v) for v in e["facts"]),
                                  "identity_join": "APPLICATION_ITERATION" if e["component"] == 21 else
                                                  "VULKAN_OWNERSHIP_IDENTITY" if e["component"] == 9 else
                                                  "VIDEO_COMPOSITION_IDENTITY"})

    presentation_rows = []
    for c in commits:
        attempt = attempt_by_feedback.get(c["feedback_id"]) if c["feedback_id"] else None
        app_spans = starts_by_iteration.get(c["application_iteration"], [])
        present = next((r for r in app_spans if r["operation"] == "PRESENT_RENDER"), None)
        presentation_rows.append({
            "commit_identity": c["commit_identity"], "commit_mono_ns": c["mono_ns"],
            "application_iteration": c["application_iteration"],
            "surface_generation": c["surface_generation"], "feedback_id": c["feedback_id"],
            "present_render_operation": present["operation_id"] if present else "",
            "present_render_start_ns": present["start_ns"] if present else "",
            "native_attempt_ns": attempt.get("native_attempt_mono_ns", "") if attempt else "",
            "source": (f"{attempt['source_epoch']}:{attempt['source_sequence']}:{attempt['timeline_generation']}"
                       if attempt and attempt.get("source_epoch") else ""),
            "swapchain_image": (f"{attempt.get('swapchain_generation','')}:{attempt.get('image_index','')}:{attempt.get('image_generation','')}"
                                if attempt else ""),
            "feedback_outcome": attempt.get("feedback_outcome", "") if attempt else "",
            "join_quality": "EXACT_FEEDBACK_ID" if attempt else
                           "EXACT_APP_ITERATION_ONLY;NO_NATIVE_FEEDBACK_JOIN",
        })

    candidate_rows = []
    for e in events:
        if (e["component"] == 22 and e["reason"] in (4, 5)) or \
                (e["component"] == 6 and e["reason"] in (264, 290, 291, 292, 293, 294, 295, 296, 297)):
            f = e["facts"]
            is_build = e["component"] == 22 and e["reason"] == 4
            is_arm = e["component"] == 22 and e["reason"] == 5
            candidate_rows.append({"seq": e["seq"], "mono_ns": e["mono_ns"],
                                   "component": COMPONENTS.get(e["component"]),
                                   "event": EVENTS.get(e["event"], "unknown"),
                                   "reason": e["reason"], "result": e["result"],
                                   "candidate_owner": f[9] if is_build else f[2] if is_arm else f[0],
                                   "runtime_generation": f[10] if is_build else f[3] if is_arm else f[1],
                                   "target_generation": f[11] if is_build else f[4] if is_arm else "",
                                   "coordinator_lifetime": f[6] if is_arm else "",
                                   "coordinator_transition": f[7] if is_arm else "",
                                   "arm_predicate_mask": f[11] if is_arm else "",
                                   "source_witness_or_selected":
                                       f"{f[8]}:{f[9]}:{f[10]}" if is_arm else
                                       f"{f[0]}:{f[1]}:{f[2]}" if e["component"] == 6 else "",
                                   "facts": ":".join(str(v) for v in f),
                                   "identity_join": "CANDIDATE_RUNTIME_TARGET" if e["component"] == 22 else
                                                   "FIRST_PRESENT_CORRIDOR_IDENTITY"})

    intent_rows = []
    intent_records = defaultdict(list)
    for e in output_events:
        if e["reason"] in (1, 2, 3):
            intent = e["facts"][1]
            intent_records[intent].append(e)
    for intent, records in sorted(intent_records.items()):
        for e in records:
            f = e["facts"]
            intent_rows.append({"intent_generation": intent, "seq": e["seq"],
                                "mono_ns": e["mono_ns"],
                                "event": GUI_OUTPUT_REASONS.get(e["reason"]),
                                "result": e["result"],
                                "source": f"{f[2]}:{f[3]}:{f[4]}",
                                "runtime_owner": f[5] if e["reason"] != 1 else "",
                                "runtime_generation": f[6] if e["reason"] != 1 else "",
                                "target_generation": f[7] if e["reason"] != 1 else "",
                                "target_drawable": f[8] if e["reason"] != 1 else "",
                                "policy_identity_or_predicate": f[9],
                                "resource_generation": f[10], "resource_state_or_mask": f[11],
                                "predicate_name": PREPARATION_PREDICATES.get(f[9] & 0xffff, "")
                                    if e["reason"] == 3 else "",
                                "facts": ":".join(str(v) for v in f)})

    generic_present_rows = build_generic_sdr_present_decisions(events)
    generic_by_iteration = defaultdict(list)
    for row in generic_present_rows:
        if row["application_iteration"] != "":
            generic_by_iteration[str(row["application_iteration"])].append(row)

    blocked_rows = []
    for e in output_events:
        if e["reason"] == 6:
            f = e["facts"]
            matching_generic = generic_by_iteration.get(str(f[1]), [])
            latest_generic = matching_generic[-1] if matching_generic else {}
            blocked_rows.append({"seq": e["seq"], "mono_ns": e["mono_ns"],
                                 "application_iteration": f[1], "runtime_owner": f[2],
                                 "runtime_generation": f[3], "active_target_generation": f[4],
                                 "preparing_target_generation": f[5], "pending_mask": f[6],
                                 "pq_readiness": f[7], "present_disposition": f[8],
                                 "callback_generation": f[9], "feedback_id": f[10],
                                 "first_blocker": e["result"], "next_legal_edge": f[11],
                                 "known_pending": "recipe,candidate,pq,callback,feedback,retirement,fpa,commit",
                                 "not_observed_by_this_snapshot": "gui_output_lease,acquired_wsi_image,gui_content_owner",
                                 "generic_sdr_opportunity": latest_generic.get("opportunity_identity", ""),
                                 "generic_sdr_publication_generation": latest_generic.get("publication_generation", ""),
                                 "generic_sdr_output_handle": latest_generic.get("output_handle", ""),
                                 "generic_sdr_acquired_image": latest_generic.get("acquired_image", ""),
                                 "generic_sdr_present_release_state": latest_generic.get("present_release_state", ""),
                                 "generic_sdr_coordinator_state": latest_generic.get("coordinator_state", ""),
                                 "generic_sdr_executor_state": latest_generic.get("executor_state", ""),
                                 "generic_sdr_blocker": latest_generic.get("first_failed_predicate", ""),
                                 "generic_sdr_next_edge": latest_generic.get("next_legal_edge", ""),
                                 "generic_sdr_present_release_dependency": latest_generic.get("present_release_dependency", ""),
                                 "generic_sdr_present_release_image_facts": latest_generic.get("present_release_image_facts", "NOT_RECORDED"),
                                 "generic_sdr_coordinator_pending": latest_generic.get("coordinator_pending_before", ""),
                                 "generic_sdr_executor_pending": latest_generic.get("executor_pending_before", ""),
                                 "generic_sdr_native_submit_attempted": latest_generic.get("native_submit_attempted", ""),
                                 "generic_sdr_gui_transaction_identity": latest_generic.get("gui_transaction_identity", "NOT_RECORDED_BY_GENERIC_SDR_BOUNDARY"),
                                 "generic_sdr_gui_lease_identity": latest_generic.get("gui_lease_identity", "NOT_RECORDED_BY_GENERIC_SDR_BOUNDARY"),
                                 "generic_sdr_gui_content_generation": latest_generic.get("gui_content_generation", "NOT_RECORDED"),
                                 "generic_sdr_acquired_image_identity": latest_generic.get("acquired_image", "NOT_RECORDED"),
                                 "generic_sdr_feedback_outstanding": latest_generic.get("outstanding_feedback_count", "NOT_RECORDED"),
                                 "generic_sdr_callback_outstanding": latest_generic.get("callback_outstanding", "NOT_RECORDED"),
                                 "generic_sdr_recipe_state": "NO_EXACT_RECIPE_OWNER_FIELD_IN_PRESENTATION_SNAPSHOT",
                                 "generic_sdr_runtime_target_state": latest_generic.get("target_preflight_gate", "NOT_RECORDED"),
                                 "facts": ":".join(str(v) for v in f)})

    recipe_rows = []
    for e in events:
        if e["component"] == 12 and e["reason"] in (1, 2, 3, 4, 5):
            recipe_rows.append({"seq": e["seq"], "mono_ns": e["mono_ns"],
                                "event": EVENTS.get(e["event"], "unknown"),
                                "comparison_or_wait_code": e["result"],
                                "stage": e["reason"], "facts": ":".join(str(v) for v in e["facts"]),
                                "exact_identity_join": "OUTPUT_ENVIRONMENT_EVENT_FACTS",
                                "recipe_wait_reason": RECIPE_WAIT_REASONS.get(e["result"], "")
                                    if e["reason"] in (4, 5) else ""})
    wayland_rows = []
    for e in events:
        if e["component"] == 6 and e["reason"] in (112, 113, 114, 115, 116, 117, 118, 119, 120, 121, 122, 297, 298, 299, 300, 301, 302, 303, 304, 305, 306, 307, 308, 309, 310, 314, 315, 317, 318, 320, 321, 322, 323, 324, 325, 326, 327, 329, 330, 331, 332, 333, 334, 335, 336, 337, 342, 344, 345, 346, 347):
            wayland_rows.append({"seq": e["seq"], "mono_ns": e["mono_ns"],
                                 "event": EVENTS.get(e["event"], "unknown"),
                                 "reason": e["reason"], "result": e["result"],
                                 "application_iteration": (e["facts"][4] if e["reason"] == 118
                                                           else e["facts"][11] if e["reason"] == 302
                                                           else e["facts"][2] if e["reason"] == 297 else ""),
                                 "callback_or_commit_or_feedback": e["facts"][0] if e["reason"] in (113, 114, 115, 116, 118) else "",
                                 "facts": ":".join(str(v) for v in e["facts"]),
                                 "protocol_object_identity": "INTERNAL_TRACE_ID;NOT_WAYLAND_OBJECT_ID"})
    semantic_presentation_rows = build_gui_semantic_presentation(
        events, navigation_rows, navigation_target_rows, native_attempts, input_rows)
    key_stage_rows = []
    for span in spans:
        if span["reason"] != 37:
            continue
        values = [int(value) if value else 0 for value in span["facts"].split(":")]
        values += [0] * (9 - len(values))
        phase_names = {1: "KEY_RELEASE_HANDLER", 2: "ON_KEY_UP_HANDLE_KEY",
                       3: "ACTION_EXECUTION"}
        key_stage_rows.append({
            "input_identity": values[0], "phase": phase_names.get(values[1], "UNKNOWN"),
            "phase_code": values[1], "ordinal_or_action_id": values[2],
            "handler_or_window": values[3], "key_or_focus": values[4],
            "vkey_or_modifiers": values[5], "operation_id": span["operation_id"],
            "application_iteration": span["application_iteration"],
            "start_seq": span["start_seq"], "end_seq": span["end_seq"],
            "duration_ns": span["duration_ns"], "result": span["result"],
            "identity_quality": "EXACT_INPUT_ID_AND_NESTED_STAGE" if values[0] else
                                "NO_INPUT_ID",
        })
    for event in app_events:
        if event["reason"] != 38:
            continue
        f = event["facts"]
        key_stage_rows.append({
            "input_identity": "", "phase": "HANDLER_REGISTERED" if event["result"] else
                              "HANDLER_UNREGISTERED", "phase_code": 4,
            "ordinal_or_action_id": f[1], "handler_or_window": f[0],
            "key_or_focus": f[2], "vkey_or_modifiers": f[3],
            "operation_id": "", "application_iteration": "", "start_seq": event["seq"],
            "end_seq": event["seq"], "duration_ns": "", "result": event["result"],
            "identity_quality": "PROCESS_LOCAL_HANDLER_IDENTITY",
        })
    key_stage_rows.sort(key=lambda row: (int(row["start_seq"]), row["phase_code"]))
    return {"gui_input_to_physical": input_rows,
            "gui_navigation_mutations": navigation_rows,
            "gui_navigation_target_chain": navigation_target_rows,
            "gui_navigation_snapshot_bindings": navigation_snapshot_rows,
            "gui_semantic_presentation": semantic_presentation_rows,
            "owner_pacing": owner_rows,
            "owner_pacing_summary": summary,
            "application_render_waits": build_application_render_waits(events),
            "application_process_operations": build_application_process_operations(events),
            "input_key_release_stages": key_stage_rows,
            "gui_transaction_lifecycle": gui_lifecycle,
            "wayland_gui_presentation": presentation_rows,
            "candidate_lifecycle": candidate_rows,
            "preparation_intent_lifecycle": intent_rows,
            "blocked_work": blocked_rows, "output_recipe_lifecycle": recipe_rows,
        "generic_sdr_present_decision": generic_present_rows,
        "generic_sdr_progression_chain": build_generic_sdr_progression_chain(events),
        "generic_sdr_gui_returns": build_generic_sdr_gui_returns(events),
        "generic_sdr_gui_internal_returns": build_generic_sdr_gui_internal_returns(events),
        "gui_resolver_pending_binding": build_gui_resolver_pending_binding(events),
        "owner_opportunities": build_owner_opportunities(events),
        "gui_composition_chain": build_gui_composition_chain(events),
        "wsi_image_lifecycle": build_wsi_image_lifecycle(events),
        "generic_sdr_composition_lifecycle": build_generic_sdr_composition_lifecycle(events),
            "wayland_events": wayland_rows}


def build_generic_sdr_present_decisions(events):
    """Join generic SDR decisions without conflating publication and handle identities."""
    caller, runtime, coordinator, publication = {}, {}, {}, {}
    current_handles, last_presented_handles, reconciles, validation = {}, {}, {}, {}
    owner_early_gates, target_early_gates = {}, {}
    sdr_publications = {}
    composition_by_output = {}
    composition_details = {}
    executor_events = defaultdict(list)
    feedback_events = {}
    feedback_associations, commit_events, frame_callback_links = {}, {}, {}
    wsi_entered, wsi_returns, acquire_entered, acquire_returns = set(), {}, set(), {}
    acquire_vk_events = {}
    coordinator_details = {}
    validation_details, validation_extent_details, routes, release_images = {}, {}, {}, {}
    target_preflight_details = {}
    owner_entries, owner_selection, owner_stops, coordinator_next_edges = {}, {}, {}, {}
    runtime_progress = defaultdict(list)
    output_owner_snapshots, stop_dependency_snapshots = {}, {}
    for e in events:
        f = e["facts"]
        if e["component"] == 5 and e["reason"] == 312:
            handle = tuple(f[4:8])
            sdr_publications[handle] = e
            continue
        if e["component"] == 13 and e["reason"] == 311:
            composition_by_output[tuple(f[8:12])] = e
            continue
        if e["component"] == 13 and e["reason"] == 313:
            composition_details[str(f[0])] = e
            continue
        if e["component"] != 6:
            continue
        if e["reason"] == 342 and f[0]:
            coordinator_next_edges[f[0]] = e
            continue
        if e["reason"] == 101 and f[11]:
            acquire_vk_events[f[11]] = e
            continue
        if e["reason"] == 322 and f[0]:
            owner_entries[f[0]] = e
            continue
        if e["reason"] == 323 and f[0]:
            owner_selection[f[0]] = e
            continue
        if e["reason"] == 326 and f[0]:
            owner_stops[f[0]] = e
            continue
        if e["reason"] == 334 and f[0]:
            output_owner_snapshots[f[0]] = e
            continue
        if e["reason"] == 335 and f[0]:
            stop_dependency_snapshots[f[0]] = e
            continue
        if e["reason"] in (324, 325) and f[0]:
            runtime_progress[f[0]].append(e)
            continue
        if e["reason"] == 318:
            feedback_events[f[0]] = e
            continue
        if e["reason"] == 317:
            feedback_associations[f[0]] = e
            continue
        if e["reason"] == 332:
            frame_callback_links[f[0]] = e
            continue
        if e["reason"] == 118 and len(f) > 5 and f[5]:
            commit_events[f[5]] = e
            continue
        if e["reason"] == 119 and f[0]:
            owner_early_gates[f[0]] = e
            continue
        if e["reason"] == 120 and f[11]:
            target_early_gates[f[11]] = e
            continue
        if e["reason"] == 333 and f[0]:
            target_preflight_details[f[0]] = e
            continue
        if e["reason"] == 297:
            caller[f[0]] = e
        elif e["reason"] == 300:
            runtime[f[0]] = e
        elif e["reason"] == 298:
            coordinator[f[0]] = e
        elif e["reason"] == 299:
            publication[f[0]] = e
        elif e["reason"] == 301:
            (current_handles if e["result"] == 1 else last_presented_handles)[f[0]] = e
        elif e["reason"] == 302:
            reconciles[f[0]] = e
        elif e["reason"] in (304, 305):
            executor_events[f[0]].append(e)
        elif e["reason"] == 303:
            validation[f[0]] = e
        elif e["reason"] == 314:
            validation_details[f[0]] = e
        elif e["reason"] == 315:
            validation_extent_details[f[0]] = e
        elif e["reason"] == 320:
            routes[f[0]] = e
        elif e["reason"] == 321:
            release_images[f[0]] = e
        elif e["reason"] == 310:
            coordinator_details[f[0]] = e
        elif e["reason"] == 307:
            wsi_entered.add(f[0])
        elif e["reason"] == 306:
            wsi_returns[f[0]] = e
        elif e["reason"] == 308:
            acquire_entered.add(f[0])
        elif e["reason"] == 309:
            acquire_returns[f[0]] = e

    rows = []
    for opportunity, call in sorted(caller.items(), key=lambda item: item[1]["mono_ns"]):
        f = call["facts"]
        r = runtime.get(opportunity)
        c = coordinator.get(opportunity)
        p = publication.get(opportunity)
        current_handle = current_handles.get(opportunity)
        last_presented = last_presented_handles.get(opportunity)
        reconcile = reconciles.get(opportunity)
        rf = r["facts"] if r else [0] * 12
        cf = c["facts"] if c else [0] * 12
        pf = p["facts"] if p else [0] * 12
        chf = current_handle["facts"] if current_handle else [0] * 12
        lhf = last_presented["facts"] if last_presented else [0] * 12
        qf = reconcile["facts"] if reconcile else [0] * 12
        gate = GENERIC_SDR_RUNTIME_GATES.get(r["result"], "RUNTIME_GATE_NOT_RECORDED") if r else "RUNTIME_PATH_NOT_ENTERED"
        blocker = GENERIC_SDR_BLOCKERS.get(c["result"], "COORDINATOR_RESULT_NOT_RECORDED") if c else gate
        if blocker in ("NONE", "DISPATCHED_TO_SDR_COORDINATOR"):
            failed = ""
            next_edge = "NEXT_NORMAL_OWNER_OPPORTUNITY_OR_NEW_GUI_PUBLICATION"
            edge_kind = "NOT_BLOCKED_BY_COORDINATOR"
        elif blocker in ("NO_PUBLICATION",) or gate == "NO_PRESENTATION_GRAPH_OR_CURRENT_PUBLICATION":
            failed = blocker if c else gate
            next_edge = "NEW_COMPLETED_SDR_PUBLICATION_OR_RUNTIME_GRAPH"
            edge_kind = "DEPENDENCY_NOT_JOINED;NO_WAIT_IN_THIS_CALL"
        elif blocker in ("EXECUTOR_NOT_WAITING_FOR_RELEASE", "CURRENT_OUTPUT_ALREADY_PRESENTED",
                         "DRAIN_DOES_NOT_START_NEW_PRESENTATION") or gate in (
                             "CURRENT_OUTPUT_ALREADY_PRESENTED", "DRAIN_DOES_NOT_START_NEW_PRESENTATION"):
            failed = blocker if c else gate
            next_edge = "NEW_PUBLICATION_OR_EXISTING_OWNER_RELEASE_TRANSITION"
            edge_kind = "OWNER_OR_NEW_INPUT_DEPENDENCY"
        elif blocker in ("EXECUTOR_PENDING", "COMPLETION_PENDING", "ACQUIRE_PENDING",
                         "ACQUIRE_RELEASE_PENDING", "ACQUIRE_CANCEL_PENDING"):
            failed = blocker
            next_edge = "EXACT_COMPLETION_OR_ACQUIRE_FENCE_EVENT"
            edge_kind = "GENUINELY_ASYNCHRONOUS"
        elif blocker == "ACQUIRE_NOT_READY":
            failed = blocker
            next_edge = "NEXT_WSI_ACQUIRE_READINESS_OBSERVATION"
            edge_kind = "ASYNCHRONOUS_WSI_READINESS"
        elif blocker == "ACQUIRE_RELEASE_READY":
            failed = blocker
            next_edge = "OWNER_RETRY_OF_RETAINED_ACQUIRED_IMAGE"
            edge_kind = "OWNER_PROGRESSION;IMAGE_REMAINS_OWNED"
        else:
            failed = blocker
            next_edge = "REVALIDATE_EXACT_PUBLICATION_OR_TARGET"
            edge_kind = "SYNCHRONOUS_REJECTION_OR_IDENTITY_CHANGE"
        pubgen = pf[1] if p else rf[4]
        handle = (f"pool={chf[2]},slot={chf[3]},slotGeneration={chf[4]},"
                  f"targetGeneration={chf[5]},imageGeneration={chf[6]}") if current_handle else ""
        last_handle = (f"pool={lhf[2]},slot={lhf[3]},slotGeneration={lhf[4]},"
                       f"targetGeneration={lhf[5]},imageGeneration={lhf[6]}") if last_presented else ""
        acquired = f"index={cf[7]},imageGeneration={cf[8]}" if c and cf[8] else ""
        executor_detail = [e for e in executor_events.get(opportunity, []) if e["reason"] == 304]
        executor_detail = executor_detail[-1] if executor_detail else None
        ef = executor_detail["facts"] if executor_detail else [0] * 12
        acquire_vk = acquire_vk_events.get(opportunity)
        cdf = coordinator_details[opportunity]["facts"] if opportunity in coordinator_details else [0] * 12
        owner_gate = owner_early_gates.get(opportunity)
        target_gate = target_early_gates.get(opportunity)
        target_detail = target_preflight_details.get(opportunity)
        route_event = routes.get(opportunity)
        route_facts = route_event["facts"] if route_event else [0] * 12
        release_image_event = release_images.get(opportunity)
        owner_entry = owner_entries.get(opportunity)
        owner_select = owner_selection.get(opportunity)
        owner_stop = owner_stops.get(opportunity)
        output_owner = output_owner_snapshots.get(opportunity)
        stop_dependencies = stop_dependency_snapshots.get(opportunity)
        coordinator_edge = coordinator_next_edges.get(opportunity)
        coordinator_edge_facts = coordinator_edge["facts"] if coordinator_edge else [0] * 12
        if not c:
            if owner_gate:
                failed = GENERIC_SDR_OWNER_GATES.get(owner_gate["result"], "OWNER_GATE_UNKNOWN")
                next_edge = "REQUIRED_RUNTIME_OWNER_STATE_TRANSITION"
                edge_kind = "RUNTIME_OWNER_GATE"
            elif target_gate and target_gate["result"] != 9:
                failed = GENERIC_SDR_TARGET_GATES.get(target_gate["result"], "UNKNOWN_TARGET_GATE")
                next_edge = "EXACT_TARGET_OR_WAYLAND_RECONSTRUCTION"
                edge_kind = "TARGET_IDENTITY_OR_READINESS"
            elif route_event and route_event["result"] != 6:
                failed = GENERIC_SDR_PRESENT_ROUTES.get(route_event["result"], "PRESENT_RENDER_ROUTE_UNKNOWN")
                next_edge = "ROUTE_SPECIFIC_OWNER_OR_RUNTIME_SELECTION"
                edge_kind = "SYNCHRONOUS_ROUTE_GATE"
            elif route_event and not r:
                failed = "GENERIC_SDR_COORDINATOR_NOT_ENTERED_AFTER_ROUTE_SNAPSHOT"
                next_edge = "PRESENT_RENDER_BRANCH_BEFORE_RUNTIME_COORDINATOR"
                edge_kind = "SYNCHRONOUS_CALL_PATH"
        owner_gate_facts = owner_gate["facts"] if owner_gate else [0] * 12
        publication_event = sdr_publications.get(tuple(chf[2:6])) if current_handle else None
        publication_facts = publication_event["facts"] if publication_event else [0] * 12
        composition_lease = composition_by_output.get(tuple(chf[2:6])) if current_handle else None
        composition_fact = composition_lease["facts"] if composition_lease else [0] * 12
        composition = composition_details.get(str(composition_fact[0])) if composition_lease else None
        composition_facts = composition["facts"] if composition else [0] * 12
        vdf = validation_details[opportunity]["facts"] if opportunity in validation_details else [0] * 12
        vef = validation_extent_details[opportunity]["facts"] if opportunity in validation_extent_details else [0] * 12
        feedback = feedback_events.get(opportunity)
        feedback_facts = feedback["facts"] if feedback else [0] * 12
        feedback_association = feedback_associations.get(opportunity)
        frame_callback_link = frame_callback_links.get(opportunity)
        associated_commit = commit_events.get(opportunity)
        release_dependency = (f"acquireSemaphore=0x{pf[10]:x};acquireFence=0x{pf[11]:x}"
                              if p and (pf[10] or pf[11]) else "NO_ACQUIRED_RELEASE_OBJECT_RECORDED")
        rows.append({
            "opportunity_identity": opportunity,
            "timestamp_ns": call["mono_ns"],
            "present_render_start_ns": f[1],
            "application_iteration": f[2],
            "runtime_owner": f[3], "runtime_generation": f[4],
            "surface_generation": f[5], "drawable_generation": f[6],
            "target_generation": f[7], "feedback_identity": f[8],
            "feedback_outcome": ("PRESENTED" if feedback and feedback["result"] == 0 else
                                 "DISCARDED" if feedback and feedback["result"] == 1 else
                                 "OUTSTANDING_OR_NOT_RECORDED"),
            "feedback_event_seq": feedback["seq"] if feedback else "",
            "feedback_arrival_ns": feedback_facts[2] if feedback else "",
            "feedback_presented_timestamp_ns": feedback_facts[3] if feedback else "",
            "feedback_refresh_interval_ns": feedback_facts[4] if feedback else "",
            "feedback_compositor_sequence": feedback_facts[5] if feedback else "",
            "feedback_presentation_clock_id": feedback_facts[7] if feedback else "",
            "feedback_clock_known": feedback_facts[11] if feedback else "NOT_RECORDED",
            "callback_generation": f[9], "callback_outstanding": bool(f[11] & 1),
            "frame_callback_pacing_link": (":".join(str(v) for v in frame_callback_link["facts"])
                                             if frame_callback_link else "NOT_RECORDED"),
            "outstanding_feedback_count": f[10],
            "surface_commit_identity": associated_commit["facts"][0] if associated_commit else "NOT_RECORDED_FOR_THIS_OPPORTUNITY",
            "feedback_association": ("ASSOCIATED" if feedback_association and feedback_association["result"] == 1 else
                                     "ASSOCIATION_REJECTED" if feedback_association else "NOT_ATTEMPTED_OR_NOT_RECORDED"),
            "feedback_association_facts": ":".join(str(v) for v in feedback_association["facts"]) if feedback_association else "",
            "disposition": call["result"],
            "runtime_gate": gate,
            "publication_generation": pubgen,
            "publication_state": "CURRENT" if (p or current_handle) else "NO_CURRENT_OR_NOT_RECORDED",
            "gui_transaction_identity": (
                f"mode={composition_facts[1]};source={composition_facts[2]}:{composition_facts[3]}:{composition_facts[4]};"
                f"ticket={composition_facts[5]}:{composition_facts[6]}"
                if composition else "NO_EXACT_OUTPUT_HANDLE_JOIN"),
            "gui_content_generation": composition_facts[7] if composition else "NOT_JOINED",
            "gui_lease_identity": (
                f"pool={composition_facts[8]},slot={composition_facts[9]},"
                f"slotGeneration={composition_facts[10]},targetGeneration={composition_facts[11]}"
                if composition else "NO_EXACT_OUTPUT_HANDLE_JOIN"),
            "publication_available_seq": publication_event["seq"] if publication_event else "NOT_RECORDED",
            "publication_available_ns": publication_event["mono_ns"] if publication_event else "NOT_RECORDED",
            "publication_event": EVENTS.get(publication_event["event"], "unknown") if publication_event else "NOT_RECORDED",
            "publication_event_facts": ":".join(str(v) for v in publication_facts) if publication_event else "",
            "owner_early_gate": GENERIC_SDR_OWNER_GATES.get(owner_gate["result"], "UNKNOWN") if owner_gate else "NOT_RECORDED",
            "owner_early_gate_facts": ":".join(str(v) for v in owner_gate_facts) if owner_gate else "",
            "present_render_route": GENERIC_SDR_PRESENT_ROUTES.get(route_event["result"], "UNKNOWN") if route_event else "NOT_RECORDED",
            "present_render_route_facts": ":".join(str(v) for v in route_facts) if route_event else "",
            "target_preflight_gate": (GENERIC_SDR_TARGET_GATES.get(target_gate["result"], "UNKNOWN_TARGET_GATE")
                                      if target_gate else "NOT_RECORDED"),
            "target_preflight_facts": ":".join(str(v) for v in target_gate["facts"]) if target_gate else "",
            "target_preflight_expected_observed": (":".join(str(v) for v in target_detail["facts"])
                                                     if target_detail else "NOT_RECORDED"),
            "output_handle": handle,
            "last_presented_handle": last_handle,
            "last_presented_equals_current": bool(r and rf[10]),
            "coordinator_state": "PENDING" if (r and rf[11]) or (c and cf[5]) else "NOT_PENDING_OR_NOT_OBSERVED",
            "coordinator_pending_before": bool(c and cf[5]),
            "coordinator_pending_after": bool(c and cf[9]),
            "executor_state": ef[2] if executor_detail else (cf[2] if c else "NOT_INVOKED"),
            "executor_state_before": ef[1] if executor_detail else "NOT_RECORDED",
            "executor_state_after": ef[2] if executor_detail else "NOT_RECORDED",
            "executor_pending_before": bool(c and cf[5]),
            "executor_pending_after": bool(c and cf[9]),
            "present_release_state": "WAITING" if c and cf[6] else "NOT_WAITING_OR_NOT_OBSERVED",
            "present_release_dependency": release_dependency,
            "present_release_image_facts": (":".join(str(v) for v in release_image_event["facts"])
                                              if release_image_event else "NOT_RECORDED"),
            "acquire_result_status": ef[2] if executor_detail else "NOT_INVOKED",
            "acquire_attempted": opportunity in acquire_entered,
            "acquire_status": acquire_returns[opportunity]["result"]
                if opportunity in acquire_returns else "NOT_RECORDED",
            "acquire_vk_result": acquire_vk["result"] if acquire_vk else "NOT_RECORDED",
            "acquire_result_facts": ":".join(str(v) for v in acquire_returns[opportunity]["facts"])
                if opportunity in acquire_returns else "",
            "acquired_image": acquired,
            "acquire_semaphore_identity": pf[10] if p else "",
            "acquire_fence_identity": pf[11] if p else "",
            "native_submit_attempted": bool(c and cf[10]),
            "native_submit_vk_result": cf[11] if c else "",
            "native_submit_outcome": ("ACCEPTED" if c and cf[10] and cf[11] == 0 else
                                      "REJECTED" if c and cf[10] else "NOT_ATTEMPTED"),
            "native_wsi_call_entered": opportunity in wsi_entered,
            "native_wsi_call_return": wsi_returns[opportunity]["result"]
                if opportunity in wsi_returns else "NOT_RECORDED",
            "reconcile_result": reconcile["result"] if reconcile else "NOT_OBSERVED_IN_ITERATION",
            "reconcile_executor_state_before": qf[2] if reconcile else "",
            "reconcile_executor_state_after": qf[3] if reconcile else "",
            "reconcile_acquired_image": f"index={qf[8]},imageGeneration={qf[9]}" if reconcile and qf[9] else "",
            "coordinator_executor_snapshot": ":".join(str(v) for v in cdf) if opportunity in coordinator_details else "NOT_RECORDED",
            "first_failed_predicate": failed,
            "next_legal_edge": next_edge,
            "edge_classification": edge_kind,
            "exact_coordinator_blocker": blocker,
            "validation_first_predicate": (GENERIC_SDR_BLOCKERS.get(
                validation[opportunity]["result"], "UNKNOWN_VALIDATION_RESULT")
                if opportunity in validation and validation[opportunity]["result"]
                else "NONE" if opportunity in validation else "NOT_VALIDATED_OR_NOT_RECORDED"),
            "validation_target_context_publication_facts": ":".join(str(v) for v in vdf) if opportunity in validation_details else "NOT_RECORDED",
            "validation_extent_format_realization_facts": ":".join(str(v) for v in vef) if opportunity in validation_extent_details else "NOT_RECORDED",
            "raw_runtime_gate_facts": ":".join(str(v) for v in rf) if r else "",
            "raw_coordinator_facts": ":".join(str(v) for v in cf) if c else "",
            "raw_publication_facts": ":".join(str(v) for v in pf) if p else "",
            "owner_entry_facts": ":".join(str(v) for v in owner_entry["facts"]) if owner_entry else "NOT_RECORDED",
            "runtime_selection_facts": ":".join(str(v) for v in owner_select["facts"]) if owner_select else "NOT_RECORDED",
            "runtime_progress_facts": " || ".join(
                f"reason={e['reason']};result={e['result']};facts=" + ":".join(str(v) for v in e["facts"])
                for e in runtime_progress.get(opportunity, [])) or "NOT_RECORDED",
            "owner_stop_reason": owner_stop["result"] if owner_stop else "OWNER_STOP_NOT_RECORDED",
            "owner_stop_facts": ":".join(str(v) for v in owner_stop["facts"]) if owner_stop else "NOT_RECORDED",
            "owner_output_snapshot": ":".join(str(v) for v in output_owner["facts"]) if output_owner else "NOT_RECORDED",
            "owner_stop_dependencies": ":".join(str(v) for v in stop_dependencies["facts"]) if stop_dependencies else "NOT_RECORDED",
            "coordinator_return_edge": (f"function={coordinator_edge_facts[1]};blocker={coordinator_edge_facts[4]};"
                                         f"before={coordinator_edge_facts[5]};after={coordinator_edge_facts[6]};"
                                         f"dependencyToken={coordinator_edge_facts[9]};nextEdge={coordinator_edge_facts[10]};"
                                         f"async={coordinator_edge_facts[11]}"
                                         if coordinator_edge else "NOT_RECORDED"),
        })
    return rows


def build_generic_sdr_progression_chain(events):
    """Emit one row per recorded transition, ordered by exact opportunity/sequence."""
    relevant = {119, 120, 297, 298, 299, 300, 301, 302, 303, 304, 305, 306, 307, 308, 309, 310, 314, 315, 317, 320, 321, 322, 323, 324, 325, 326, 327, 329, 330, 331, 332, 333, 334, 335, 336, 337, 342}
    grouped = defaultdict(list)
    opportunity_by_iteration = {}
    for e in events:
        if e["component"] == 6 and e["reason"] == 297:
            opportunity_by_iteration[str(e["facts"][2])] = e["facts"][0]
    for e in events:
        if e["component"] != 6 or e["reason"] not in relevant:
            continue
        f = e["facts"]
        opportunity = f[11] if e["reason"] == 120 else f[0]
        if e["reason"] == 119:
            opportunity = f[0]
        if e["reason"] == 302 and opportunity == 0:
            opportunity = opportunity_by_iteration.get(str(f[11]), 0)
        if opportunity:
            grouped[opportunity].append(e)
    rows = []
    for opportunity, records in grouped.items():
        records.sort(key=lambda e: e["seq"])
        iteration = next((e["facts"][2] for e in records if e["reason"] == 297), "")
        for ordinal, e in enumerate(records):
            f = e["facts"]
            rows.append({
                "opportunity_identity": opportunity,
                "ordinal": ordinal,
                "seq": e["seq"],
                "mono_ns": e["mono_ns"],
                "application_iteration": iteration,
                "component": e["component"],
                "function": _GENERIC_SDR_TRANSITION_FUNCTION.get(e["reason"], "SOURCE_EVENT"),
                "state_before": f[5] if e["reason"] == 342 else
                                f[1] if e["reason"] in (304, 305, 298, 302) else "NOT_IN_EVENT_SCHEMA",
                "attempted_edge": _GENERIC_SDR_TRANSITION_EDGE.get(e["reason"], f"REASON_{e['reason']}"),
                "result": e["result"],
                "state_after": f[6] if e["reason"] == 342 else
                               f[2] if e["reason"] in (304, 305, 298, 302) else "NOT_IN_EVENT_SCHEMA",
                "synchronous_asynchronous": ("ASYNC" if f[11] else "SYNC") if e["reason"] == 342 else
                                              _GENERIC_SDR_TRANSITION_SYNC.get(e["reason"], "UNCLASSIFIED"),
                "dependency_identity": (f"token={f[9]};blocker={f[4]}" if e["reason"] == 342 else
                                        ":".join(str(v) for v in f[:4])),
                "next_legal_edge": (f"EDGE_{f[10]}" if e["reason"] == 342 else
                                    "SEE_EXACT_EVENT_FACTS;NOT_RECORDED_BY_THIS_EVENT"
                                    if e["reason"] not in (326, 328) else "OWNER_STOP_SNAPSHOT"),
                "facts": ":".join(str(v) for v in f),
            })
    rows.sort(key=lambda row: (row["mono_ns"], row["opportunity_identity"], row["ordinal"]))
    return rows


def build_generic_sdr_gui_returns(events):
    """Exact status/state result emitted by the generic GUI bridge boundaries."""
    sites = {1: "BEGIN_FRAME", 2: "MATERIALIZE_INITIAL_CONTENT", 3: "CONSUME_DRAW_ITEM",
             4: "END_FRAME", 5: "CANCEL_FRAME", 6: "POLL",
             7: "RELEASE_UNPRESENTED_CONTENT_LEASE", 8: "OBSERVE_RETAINABLE_CURRENT_CONTENT",
             9: "RELEASE_RETAINED_CURRENT_CONTENT", 10: "ACQUIRE_CURRENT_LEASE",
             11: "TAKE_COMPLETED_LEASE", 12: "TAKE_COMPLETED_TARGET",
             13: "CONSUME_FULL_RECONSTRUCTION_REQUEST", 14: "HAS_CURRENT_CONTENT",
             15: "HAS_DEFINED_CONTENT"}
    bridge_edges = {
        1: {1: "CONSUME_DRAW_ITEMS", 2: "REPAIR_EXECUTOR_OR_TARGET"},
        2: {1: "CONSUME_DRAW_ITEMS", 2: "REPAIR_EXECUTOR_OR_TARGET", 3: "NO_COMPOSITION_NEEDED",
            4: "POLL_INITIAL_MATERIALIZATION"},
        3: {1: "CONTINUE_DRAW_STREAM", 2: "REPAIR_OR_REBUILD_DRAW_ITEM"},
        4: {2: "POLL_EXACT_GUI_COMPLETION", 4: "POLL_EXACT_GUI_COMPLETION"},
        5: {1: "BEGIN_NEXT_GUI_FRAME", 2: "REPAIR_OR_CONTAIN_CANCEL"},
        6: {1: "OWNER_MAY_CONTINUE", 4: "POLL_EXACT_GUI_COMPLETION"},
        7: {1: "CONTINUE_AFTER_LEASE_RELEASE", 2: "REPAIR_EXACT_LEASE"},
        8: {1: "RETAIN_EXACT_CURRENT_CONTENT", 2: "REACQUIRE_OR_REQUALIFY_CONTENT"},
        9: {1: "CONTINUE_AFTER_RETAINED_LEASE_RELEASE", 2: "REPAIR_EXACT_LEASE"},
        10: {1: "USE_ACQUIRED_CURRENT_CONTENT", 2: "MATERIALIZE_OR_WAIT_FOR_CONTENT"},
        11: {1: "USE_COMPLETED_LEASE", 2: "USE_CURRENT_CONTENT_OR_POLL_COMPLETION",
             3: "BEGIN_OR_PROGRESS_GUI_TARGET_PRODUCTION", 4: "POLL_EXACT_GUI_COMPLETION"},
        12: {1: "USE_COMPLETED_TARGET", 2: "OWNER_TARGET_ADMISSION_REQUIRED",
             4: "POLL_EXACT_GUI_COMPLETION"},
        13: {1: "RECONSTRUCT_GUI_TARGET", 2: "CONTINUE_NORMAL_GUI_PATH"},
        14: {1: "CONSUME_CURRENT_CONTENT", 2: "MATERIALIZE_OR_WAIT_FOR_CONTENT"},
        15: {1: "CONSUME_DEFINED_CONTENT", 2: "MATERIALIZE_OR_WAIT_FOR_CONTENT"},
    }
    bridge_expected = {
        1: "SUCCESS", 2: "SUCCESS_OR_NO_WORK", 3: "RECORDED", 4: "SUCCESS",
        5: "SUCCESS", 6: "RECORDED_OR_COMPLETE", 7: "ACQUIRED",
        8: "RETAINABLE_IDENTITY", 9: "ACQUIRED", 10: "CURRENT_CONTENT_LEASE",
        11: "COMPLETED_LEASE", 12: "COMPLETED_TARGET", 13: "BOOLEAN_RESULT",
        14: "BOOLEAN_RESULT", 15: "BOOLEAN_RESULT",
    }
    frame_status = {0: "SUCCESS", 1: "INVALID_EXECUTOR", 2: "TARGET_NOT_READY",
                    3: "INVALID_EXECUTION_DOMAIN", 4: "INVALID_STATE",
                    5: "UNSUPPORTED_BLEND_POLICY", 6: "COMMAND_BEGIN_FAILED",
                    7: "COMMAND_END_FAILED", 8: "SUBMISSION_FAILED", 9: "DRAW_FAILED",
                    10: "GEOMETRY_CAPACITY_EXHAUSTED", 11: "LAYOUT_TRANSITION_FAILED",
                    12: "NO_WORK"}
    consumer_status = {0: "RECORDED", 1: "INCOMPLETE", 2: "PENDING", 3: "UNSUPPORTED",
                       4: "SOURCE_UNAVAILABLE", 5: "FAILED", 6: "CONTAINED"}
    target_status = {0: "ACQUIRED", 1: "NO_SLOT_AVAILABLE", 2: "INVALID_POOL",
                     3: "INVALID_LEASE", 4: "CONTENT_INCOMPLETE",
                     5: "PIXEL_PROBE_PENDING", 6: "CONTAINED"}
    rows = []
    for event in events:
        if event["component"] != 22 or event["reason"] != 343:
            continue
        f = event["facts"]
        result_names = (frame_status if f[1] in (1, 2, 4, 5) else
                        consumer_status if f[1] in (3, 6) else
                        target_status if f[1] in (7, 9) else {})
        result_name = result_names.get(f[2], "TRUE" if f[2] == 1 else
                                       "FALSE" if f[2] == 0 else
                                       "OPTIONAL_UNAVAILABLE" if f[2] == (1 << 64) - 1 else
                                       "ENUM_VALUE")
        rows.append({
            "seq": event["seq"], "mono_ns": event["mono_ns"],
            "diagnostic_opportunity_identity": f[0],
            "origin_opportunity_unavailable": bool(f[11] & 2) or (f[0] == 0 and bool(f[11] & 1)),
            "async_origin_opportunity_unavailable": bool(event["result"] & 8),
            "opportunity_identity_unavailable": f[0] == 0,
            "source_component": "VulkanGuiFrameBridge",
            "function": sites.get(f[1], "UNKNOWN_SITE"),
            "state_before": f[3], "attempted_transition": sites.get(f[1], "UNKNOWN_SITE"),
            "exact_result": f[2], "result_name": result_name,
            "expected": bridge_expected.get(f[1], "UNMAPPED_EXPECTATION"),
            "observed": result_name, "state_after": f[4], "pool_present": bool(f[5] & 1),
            "pool_slot_availability_source": "event347 per-slot rows; bridge field is object presence only",
            "gui_lease_valid": bool(f[5] & 2), "pending_work": f[7],
            "current_content_available": bool(f[5] & 4),
            "defined_content_available": bool(f[5] & 8),
            "next_legal_edge_available_now": ("NO" if event["result"] & 3 == 1 else
                                               "YES" if event["result"] & 3 == 2 else "UNKNOWN"),
            "next_edge_availability_unknown": event["result"] & 3 == 0,
            "availability_missing_fact": ({0: "NONE; availability is known",
                                            1: "NO_SLOT_AVAILABLE; consult event347 per-slot state and completion dependencies",
                                            2: "Downstream executor/pool return is the exact failed prerequisite",
                                            3: "Bridge predicate failed; caller must supply/re-establish the named prerequisite",
                                            4: "No side-effect-free GUI target-acquisition readiness query exists at this bridge return",
                                            5: "No completed draw target is held; caller-side target admission has not run at this return"}
                                           .get(f[6], "UNMAPPED_MISSING_FACT")),
            "dependency_identity": (f"completionToken={f[8]};targetGeneration={f[9]}"
                                    if f[7] and f[8] != (1 << 64) - 1 and
                                    f[9] != (1 << 64) - 1 else
                                    "ASYNC_DEPENDENCY_IDENTITY_UNAVAILABLE_BY_BRIDGE" if f[7]
                                    else "NONE_REPORTED"),
            "next_legal_edge": bridge_edges.get(f[1], {}).get(f[10], f"UNMAPPED_BRIDGE_EDGE_{f[10]}"),
            "edge_available_now": "NO;PENDING_ASYNC_DEPENDENCY" if event["result"] & 3 == 1 else
                                  "UNKNOWN;SEE_AVAILABILITY_MISSING_FACT" if event["result"] & 3 == 0 else "YES",
            "requires_asynchronous_dependency": bool(f[11] & 1),
            "dependency_type": "GUI_GPU_COMPLETION" if f[11] & 1 else "NONE_OR_SYNCHRONOUS",
            "owner_stop_reason": "BRIDGE_RETURNED_STATUS_TO_CALLER",
            "facts": ":".join(str(v) for v in f),
        })
    return rows


def build_generic_sdr_gui_internal_returns(events):
    """Return-site provenance for GUI executor, consumer and pool internals."""
    executor_sites = {
        100: "BEGIN_MISSING_DEPENDENCY", 101: "BEGIN_NOT_READY", 102: "BEGIN_CONTEXT_OR_LAYOUT_MISMATCH",
        103: "BEGIN_API_MISSING", 104: "BEGIN_COMMAND_FAILED", 105: "BEGIN_LAYOUT_BARRIER_FAILED",
        106: "BEGIN_RECORDING", 200: "DRAW_NOT_RECORDING_OR_INVALID_LEASE", 201: "DRAW_CONTEXT_MISMATCH",
        202: "DRAW_UNSUPPORTED_BLEND", 203: "DRAW_GEOMETRY_RESERVATION_FAILED",
        204: "DRAW_RECORD_FAILED", 205: "DRAW_RECORDED", 300: "END_NOT_RECORDING",
        301: "END_EMPTY_CANCEL_FAILED", 302: "END_NO_WORK", 303: "END_API_MISSING",
        304: "END_LAYOUT_BARRIER_FAILED", 305: "END_COMMAND_FAILED", 306: "END_SUBMIT_FAILED",
        307: "END_SUBMITTED", 400: "POLL_INVALID_TRANSACTION", 401: "POLL_GPU_PENDING",
        402: "POLL_LAYOUT_COMMIT_FAILED", 403: "POLL_GEOMETRY_COMPLETION_FAILED",
        404: "POLL_COMPLETE", 405: "POLL_CONTAINED", 500: "CANCEL_READY_NOOP",
        501: "CANCEL_ABORT_FAILED", 502: "CANCEL_COMPLETE", 600: "TAKE_TARGET_NOT_READY",
        601: "TAKE_TARGET", 700: "TAKE_COMPLETED_TARGET_INVALID", 701: "TAKE_COMPLETED_TARGET",
        900: "GEOMETRY_ARENA_CREATE_FAILED", 901: "GEOMETRY_ARENA_CONTAINER_ALLOCATION_FAILED",
        902: "GEOMETRY_RESERVE_EXISTING_ARENA", 903: "GEOMETRY_CAPACITY_LIMIT_REACHED",
        904: "GEOMETRY_SUCCESSOR_ARENA_CREATE_FAILED",
        905: "GEOMETRY_SUCCESSOR_ARENA_CONTAINER_ALLOCATION_FAILED",
        906: "GEOMETRY_RESERVE_SUCCESSOR_ARENA",
    }
    consumer_sites = {
        100: "INITIAL_BEGIN_POOL_ACQUIRE_FAILED", 101: "INITIAL_BEGIN_RESULT", 102: "BEGIN_RESULT",
        103: "BEGIN_POOL_ACQUIRE_FAILED", 104: "BEGIN_POOL_RESULT", 200: "END_ALREADY_ENDED",
        201: "END_EXECUTOR_RESULT", 202: "END_NO_WORK_POOL_CANCEL", 203: "END_EXECUTOR_FAILURE",
        204: "END_POOL_MARK_PENDING_FAILED", 205: "END_POOL_MARK_PENDING", 300: "CANCEL_ALREADY_ENDED",
        301: "CANCEL_EXECUTOR_FAILED", 302: "CANCEL_COMPLETE", 303: "CANCEL_POOL_ALREADY_ENDED",
        304: "CANCEL_POOL_EXECUTOR_FAILED", 305: "CANCEL_POOL_RELEASE_FAILED", 306: "CANCEL_POOL_COMPLETE",
        400: "POLL_GPU_PENDING", 401: "POLL_GPU_COMPLETE", 402: "POLL_GPU_FAILED",
        403: "POLL_INCOMPLETE_FRAME", 404: "POLL_RESOLVER_PENDING", 405: "POLL_RESOLVER_CONTAINED",
        406: "POLL_RESOLVER_FAILED", 407: "POLL_READY", 500: "POLL_POOL_NOT_COMPLETED",
        501: "POLL_PIXEL_PROBE_PENDING", 502: "POLL_CONTENT_INCOMPLETE", 503: "POLL_POOL_CONTAINED",
        504: "POLL_POOL_COMPLETE", 600: "TAKE_INCOMPLETE_RETIRED", 601: "TAKE_COMPLETED_TARGET",
    }
    draw_sites = {
        1: "EXECUTOR_NOT_RECORDING", 2: "DIFFUSE_UNSUPPORTED", 3: "HDR_BLEND_UNSUPPORTED",
        4: "NONFINITE_VERTEX", 5: "ZERO_ALPHA_NOOP", 6: "TEXTURE_POINTER_ABSENT",
        7: "SOURCE_COLOR_DOMAIN_UNQUALIFIED", 8: "RESOLVER_INVALID_SOURCE",
        9: "RESOLVER_PENDING", 10: "RESOLVER_UNSUPPORTED", 11: "RESOLVER_CONTAINED",
        12: "RESOLVER_FAILED_PRE_ISSUE", 13: "RESOLVED_LEASE_INVALID",
        14: "SNAPSHOT_COLOR_DOMAIN_MISMATCH", 15: "GEOMETRY_CAPACITY_EXHAUSTED",
        16: "RECORD_DRAW_FAILED", 17: "RESOLVER_STATUS",
    }
    executor_edges = {
        100: "REPAIR_EXECUTOR_TARGET_PIPELINE_COMMAND_POOL_OR_COMPLETION_BINDING",
        101: "OWNER_REENTER_AFTER_EXECUTOR_BECOMES_READY",
        102: "RESTORE_EXACT_EXECUTION_CONTEXT_OR_IMAGE_LAYOUT",
        103: "RESTORE_REQUIRED_RENDERING_ENTRY_POINTS",
        104: "COMMAND_POOL_BEGIN_SUCCESS_REQUIRED", 105: "REPAIR_TARGET_LAYOUT_BARRIER",
        106: "RECORD_DRAW_OR_END_FRAME", 200: "BEGIN_VALID_FRAME_AND_VALID_TEXTURE_LEASE",
        201: "SUPPLY_EXACT_CONTEXT_LEASE", 202: "SELECT_SUPPORTED_BLEND_POLICY",
        203: "RELEASE_GEOMETRY_ARENA_CAPACITY_OR_REPAIR_ALLOCATION",
        204: "REPAIR_DRAW_INPUT_OR_NATIVE_DRAW_PREREQUISITE",
        205: "RECORD_NEXT_DRAW_OR_END_FRAME", 300: "BEGIN_RECORDING_FRAME",
        301: "COMMAND_ABORT_SUCCESS_REQUIRED", 302: "OWNER_MAY_BEGIN_NEXT_FRAME",
        303: "RESTORE_END_RENDERING_ENTRY_POINT", 304: "REPAIR_TARGET_LAYOUT_TRANSITION",
        305: "COMMAND_POOL_END_SUCCESS_REQUIRED", 306: "RESOLVE_SUBMISSION_OUTCOME",
        307: "POLL_EXACT_COMPLETION_TOKEN", 400: "RETRY_POLL_WITH_EXACT_TRANSACTION",
        401: "EXACT_GPU_COMPLETION_TOKEN_SIGNAL", 402: "REPAIR_RECORDED_TARGET_LAYOUT",
        403: "REPAIR_GEOMETRY_COMPLETION_OWNERSHIP", 404: "TAKE_COMPLETED_TARGET",
        405: "RUNTIME_CONTAINMENT_OR_RECONSTRUCTION", 500: "OWNER_MAY_REUSE_READY_EXECUTOR",
        501: "COMMAND_ABORT_SUCCESS_OR_CONTAINMENT", 502: "OWNER_MAY_BEGIN_NEXT_FRAME",
        600: "WAIT_FOR_EXECUTOR_COMPLETION_OR_TARGET_INSTALL", 601: "INSTALL_TARGET_IN_POOL",
        700: "REACH_COMPLETED_VALID_TARGET_STATE", 701: "POOL_ADOPTS_COMPLETED_TARGET",
        900: "CREATE_OR_REPAIR_GEOMETRY_ARENA", 901: "RELEASE_MEMORY_OR_RECREATE_ARENA",
        902: "RECORD_DRAW_IF_RESERVATION_SUCCEEDED", 903: "CONTENT_EXCEEDS_MAXIMUM_ARENA_CAPACITY",
        904: "CREATE_SUCCESSOR_GEOMETRY_ARENA", 905: "RELEASE_MEMORY_OR_RETRY_SUCCESSOR_ALLOCATION",
        906: "RECORD_DRAW_IF_SUCCESS;OTHERWISE_REPAIR_ALLOCATION",
    }
    consumer_edges = {
        100: "POOL_TARGET_BECOMES_ACQUIRABLE", 101: "BEGIN_FRAME_OR_OWNER_DRAW_EDGE",
        102: "REPAIR_EXECUTOR_PREREQUISITE", 103: "POOL_TARGET_BECOMES_ACQUIRABLE",
        104: "BEGIN_FRAME_OR_OWNER_DRAW_EDGE", 200: "END_FRAME_OR_CANCEL_EDGE",
        201: "RECONCILE_EXECUTOR_RESULT", 202: "POOL_CANCEL_COMPLETES",
        203: "REPAIR_FRAME_BEFORE_RETRY", 204: "POOL_MARKS_EXACT_TRANSACTION_PENDING",
        205: "POLL_EXACT_COMPLETION_TOKEN", 300: "END_OR_BEGIN_FRAME_EDGE",
        301: "EXECUTOR_CANCEL_OR_CONTAINMENT", 302: "POOL_MAY_REUSE_CANCELLED_TARGET",
        303: "END_OR_BEGIN_FRAME_EDGE", 304: "EXECUTOR_CANCEL_OR_CONTAINMENT",
        305: "POOL_CANCEL_COMPLETES", 306: "POOL_MAY_REUSE_CANCELLED_TARGET",
        400: "EXACT_GPU_COMPLETION_TOKEN_SIGNAL", 401: "POOL_RECONCILES_COMPLETED_TARGET",
        402: "RUNTIME_CONTAINMENT_OR_RECONSTRUCTION", 403: "RECOMPOSE_COMPLETE_GUI_CONTENT",
        404: "TEXTURE_RESOLVER_SOURCE_READINESS", 405: "RESOLVER_CONTAINMENT_OR_RECONSTRUCTION",
        406: "REPAIR_TEXTURE_RESOLVER_SOURCE", 407: "POOL_COMPLETION_OR_NEXT_GUI_OWNER_EDGE",
        500: "EXECUTOR_REACHES_COMPLETED_STATE", 501: "PIXEL_PROBE_COMPLETION_TOKEN_SIGNAL",
        502: "RECOMPOSE_COMPLETE_CONTENT", 503: "POOL_CONTAINMENT_OR_RECONSTRUCTION",
        504: "CONSUMER_MAY_USE_PUBLISHED_CONTENT", 600: "MATERIALIZATION_COMPLETE_AND_TARGET_TAKE",
        601: "POOL_ADOPTS_COMPLETED_TARGET",
    }
    rows = []
    for e in events:
        if e["component"] != 22 or e["reason"] not in (344, 345, 346, 347):
            continue
        f = e["facts"]
        reason = e["reason"]
        if reason == 344:
            component, sites = "VulkanGuiFrameExecutor", executor_sites
            opp, site, status, before, after = f[:5]
            target, sequence, token, predicate, expected, observed, edge = f[5:12]
            availability = e["result"] & 3
            asynchronous = bool(e["result"] & 4)
            identity = f"targetGeneration={target};sequence={sequence};completionToken={token}"
            edge = executor_edges.get(site, f"UNMAPPED_EXECUTOR_EDGE_{edge}")
        elif reason == 345:
            component, sites = "VulkanGuiConsumer", draw_sites
            opp, site, status, before, after = f[:5]
            frame_generation, target, token, source_id, source_gen, snapshot, item_resolver = f[5:12]
            predicate = draw_sites.get(site, f"DRAW_PREDICATE_{site}")
            expected = {1: "executor_state=RECORDING", 2: "diffuse_texture_absent_or_supported",
                        3: "blend_policy_supported", 4: "all_vertex_components_finite",
                        5: "zero_alpha_is_materialized_noop", 6: "texture_pointer_present",
                        7: "source_color_domain_matches_Kodi_GUI_convention",
                        8: "resolver_source_valid", 9: "resolver_status=READY",
                        10: "resolver_source_supported", 11: "resolver_not_contained",
                        12: "resolver_did_not_fail_pre_issue", 13: "resolved_lease_valid",
                        14: "snapshot_source_color_domain_matches", 15: "geometry_capacity_available",
                        16: "draw_record_status=SUCCESS", 17: "resolver_status_mapped"}.get(
                            site, "UNMAPPED_EXPECTATION")
            observed = f"consumerStatus={status};resolverStatus={item_resolver & 0xffff};itemOrdinal={item_resolver >> 16}"
            edge = ({5: "CONTINUE_DRAW_STREAM_ZERO_ALPHA_NOOP",
                     9: "TEXTURE_RESOLVER_SOURCE_READINESS"}.get(
                         site, "REBUILD_MATERIALIZATION_WITH_VALID_DRAW_INPUT"))
            availability = e["result"] & 3
            asynchronous = status == 2
            identity = (f"frameGeneration={frame_generation};targetGeneration={target};"
                        f"completionToken={token};source={source_id}:{source_gen};snapshot={snapshot};"
                        f"itemResolver={item_resolver}")
        elif reason == 346:
            component, sites = "VulkanGuiConsumer", {}
            opp, site, status, before, after, target, sequence, token, predicate, expected, observed, edge = f
            availability = e["result"] & 3
            asynchronous = bool(e["result"] & 4)
            identity = f"targetGeneration={target};sequence={sequence};completionToken={token}"
            edge = consumer_edges.get(site, f"UNMAPPED_CONSUMER_EDGE_{edge}")
        else:
            component, sites = "VulkanGuiTargetPool", {}
            opp, site, status, before, after, pool_gen, slot, slot_gen, target, token, content_gen, packed = f
            predicate, expected, observed, edge = ((packed >> 48) & 0xffff,
                                                    (packed >> 32) & 0xffff,
                                                    (packed >> 16) & 0xffff,
                                                    packed & 0xffff)
            sites = {100: "ACQUIRE_INSTALL_TARGET_FAILED", 101: "ACQUIRE_SLOT",
                     102: "ACQUIRE_NO_SLOT", 200: "COMPLETE_RELEASE_LEASE_FAILED",
                     201: "COMPLETE_PIXEL_PROBE_STATE_MISSING", 202: "COMPLETE_PIXEL_PROBE_PENDING",
                     203: "COMPLETE_PIXEL_PROBE_COMPLETION_UNAVAILABLE",
                     204: "COMPLETE_PIXEL_PROBE_FAILED", 205: "COMPLETE_OUTPUT_MISMATCH",
                     206: "COMPLETE_CONTENT_INCOMPLETE", 207: "PIXEL_PROBE_SUBMITTED_PENDING",
                     208: "PIXEL_PROBE_COMPLETION_UNAVAILABLE",
                     209: "PIXEL_PROBE_CONTAINED", 210: "CONTENT_GENERATION_EXHAUSTED",
                     211: "CONSUMER_LEASE_CAPACITY_EXHAUSTED",
                     212: "CONSUMER_LEASE_CAPACITY_EXHAUSTED",
                     213: "COMPLETE_PUBLISHED", 214: "COMPLETE_NO_MATCHING_SLOT",
                     300: "MARK_GUI_PENDING", 301: "MARK_GUI_PENDING_NO_MATCH",
                     302: "CANCEL_EXECUTOR_FAILED", 303: "CANCEL_TARGET_NOT_RETURNED",
                     304: "CANCEL_COMPLETE", 305: "CANCEL_NO_GUI_OWNED_SLOT",
                     400: "RELEASE_UNCONSUMED_INVALID_LEASE", 401: "RELEASE_UNCONSUMED_COMPLETE",
                     430: "RELEASE_RETAINED_INVALID_QUALIFICATION",
                     410: "RECORD_CONSUMER_USE_INVALID_TOKEN_OR_LEASE",
                     411: "RECORD_CONSUMER_USE_NON_MONOTONIC_TOKEN",
                     412: "RECORD_CONSUMER_USE_ACCEPTED",
                     420: "FINISH_CONSUMER_USE_INVALID_COMPLETION",
                     421: "FINISH_CONSUMER_USE_ACCEPTED",
                     431: "RELEASE_RETAINED_QUALIFIED", 440: "RETAINABLE_CONTENT_REJECTED",
                     107: "CURRENT_CONTENT_SLOT_PROTECTED", 108: "SLOT_TARGET_ABSENT",
                     106: "EMPTY_POOL_NO_CANDIDATE_SLOT"}
            availability = e["result"] & 3
            asynchronous = bool(e["result"] & 4)
            identity = (f"pool={pool_gen};slot={slot};slotGeneration={slot_gen};"
                        f"targetGeneration={target};"
                        + (f"slotStateCountsPacked={content_gen};" if slot == (1 << 64) - 1
                           else f"contentGeneration={content_gen};")
                        + (f"consumerLeaseIdentity={token}" if site in
                           (400, 401, 410, 411, 412, 420, 421, 430, 431, 440)
                           else f"completionToken={token}"))
            pool_edges = {100: "RETURN_TARGET_TO_POOL_OR_RECONSTRUCT_TARGET",
                          101: "GUI_EXECUTOR_MAY_RECORD", 102: "WAIT_FOR_ELIGIBLE_SLOT_STATE",
                          200: "EXACT_UNCONSUMED_LEASE_RELEASE", 201: "REPAIR_PIXEL_PROBE_STATE",
                          202: "PIXEL_PROBE_COMPLETION_SIGNAL", 203: "EXACT_PROBE_COMPLETION_EVIDENCE",
                          204: "RECONSTRUCT_CONTAINED_TARGET", 205: "REPAIR_EXECUTOR_OUTPUT_IDENTITY",
                          206: "RECOMPOSE_COMPLETE_CONTENT", 207: "PIXEL_PROBE_COMPLETION_SIGNAL",
                          208: "EXACT_PROBE_COMPLETION_EVIDENCE", 209: "RECONSTRUCT_CONTAINED_TARGET",
                          210: "RECONSTRUCT_POOL_CONTENT_GENERATION_IDENTITY",
                          211: "CONTENT_GENERATION_IDENTITY_CAPACITY", 212: "CONSUMER_LEASE_CAPACITY_RELEASE",
                          213: "LEASE_CONSUMER_MAY_READ_PUBLISHED_CONTENT", 214: "MATCHING_TRANSACTION_OR_COMPLETION",
                          300: "POLL_EXACT_GUI_COMPLETION", 301: "MATCHING_GUI_TRANSACTION_OR_TARGET",
                          302: "EXECUTOR_CANCEL_SUCCESS", 303: "EXECUTOR_RETURNS_READY_TARGET",
                          304: "POOL_TARGET_REUSABLE", 305: "GUI_OWNED_SLOT_AVAILABLE",
                          102: "SLOT_STATE_RELEASE_OR_COMPLETION_EDGE",
                          106: "POOL_TARGET_CONFIGURATION_OR_RECONSTRUCTION",
                          107: "CURRENT_CONTENT_ADVANCES_OR_POOL_POLICY_EDGE",
                          108: "TARGET_RECONSTRUCTION_OR_REPLACEMENT"}
            pool_edges.update({400: "REPAIR_EXACT_GUI_CONTENT_LEASE_STATE",
                               401: "CALLER_MAY_CONTINUE_AFTER_LEASE_RELEASE",
                               430: "REVALIDATE_EXACT_RETAINED_CONTENT_IDENTITY",
                               431: "RELEASE_EXACT_RETAINED_LEASE",
                               410: "REPAIR_EXACT_READ_LEASE_OR_COMPLETION_PROVENANCE",
                               411: "PROVIDE_MONOTONIC_EXACT_COMPLETION_TOKEN",
                               412: "CALLER_MAY_CONTINUE_WITH_RECORDED_READ",
                               420: "PROVIDE_EXACT_RECORDED_COMPLETION",
                               421: "CALLER_MAY_CONTINUE_AFTER_READ_COMPLETION",
                               440: "REPAIR_FIRST_FAILED_RETAINED_CONTENT_PREDICATE"})
            pool_predicates = {
                400: "LEASE_SLOT_CONSUMER_OR_PENDING_STATE",
                401: "EXACT_LEASE_RELEASED",
                402: "LEASE_COMPLETION_ALREADY_RECORDED",
                403: "LEASE_ALREADY_PENDING",
                404: "UNCLASSIFIED_RELEASE_LEASE_STATE",
                410: "READ_SLOT_ABSENT", 411: "READ_CONSUMER_ABSENT",
                412: "READ_ALREADY_PENDING", 413: "COMPLETION_TOKEN_INVALID",
                414: "EXECUTION_CONTEXT_MISMATCH", 415: "COMPLETION_AUTHORITY_CONTEXT_MISMATCH",
                416: "QUEUE_AUTHORITY_MISMATCH", 417: "SEMAPHORE_AUTHORITY_MISMATCH",
                418: "NON_MONOTONIC_COMPLETION_TOKEN",
                210: "CONTENT_GENERATION_IDENTITY_EXHAUSTED",
                420: "FINISH_SLOT_ABSENT", 421: "FINISH_CONSUMER_ABSENT",
                422: "COMPLETION_NOT_RECORDED", 423: "COMPLETION_TOKEN_INVALID",
                430: "RETAINED_IDENTITY_OR_QUALIFICATION_MISMATCH",
                431: "RETAINED_IDENTITY_MATCHED",
                440: "SLOT_OR_CONSUMER_ABSENT", 441: "NOT_CURRENT_CONTENT_SLOT",
                442: "CONTENT_INVALID", 443: "READER_COUNT_NOT_ONE",
                444: "LEASE_COMPLETION_OR_PENDING_STATE", 445: "SLOT_NOT_CONSUMER_OWNED",
                446: "TARGET_NOT_READY", 447: "IMAGE_ABSENT",
                448: "EXECUTION_CONTEXT_MISMATCH", 449: "IMAGE_LAYOUT_MISMATCH",
                450: "WORKING_TARGET_CONTRACT_MISMATCH", 451: "QUALIFICATION_REJECTED"}
            predicate_name = pool_predicates.get(predicate, f"PREDICATE_{predicate}")
            edge = pool_edges.get(site, f"UNMAPPED_POOL_EDGE_{edge}")
        rows.append({
            "seq": e["seq"], "mono_ns": e["mono_ns"], "diagnostic_opportunity_identity": opp,
            "origin_opportunity_unavailable": (opp == 0 or bool(e["result"] & 8)),
            "async_origin_opportunity_unavailable": bool(e["result"] & 8),
            "opportunity_identity_unavailable": opp == 0, "source_component": component,
            "function": sites.get(site, f"RETURN_SITE_{site}"), "return_site": site,
            "returned_status": status, "state_before": before, "state_after": after,
            "predicate": predicate,
            "predicate_name": (predicate_name if reason == 347 else
                               {800: "INSTALL_TARGET_COMPOUND_FAILURE_UNCLASSIFIED",
                                802: "TARGET_NOT_READY", 803: "TARGET_IMAGE_ABSENT",
                                804: "EXECUTION_CONTEXT_MISMATCH", 805: "IMAGE_LAYOUT_UNSUPPORTED",
                                806: "WORKING_TARGET_CONTRACT_MISMATCH",
                                807: "PIPELINE_FORMAT_MISMATCH", 808: "EXECUTOR_STATE_MISMATCH",
                                809: "EXECUTOR_ALREADY_HAS_TARGET", 810: "INPUT_TARGET_ABSENT",
                                811: "PIPELINE_SET_ABSENT", 812: "PIPELINE_SET_INVALID"}
                               .get(predicate, f"PREDICATE_{predicate}")
                               if component == "VulkanGuiFrameExecutor" else f"PREDICATE_{predicate}"),
            "expected": expected, "observed": observed,
            "next_legal_edge": edge, "next_legal_edge_available_now":
                "UNKNOWN" if availability == 0 else "NO" if availability == 1 else "YES",
            "next_edge_availability_unknown": availability == 0,
            "availability_missing_fact": (
                "Per-slot state is exact; join all pending reader identities/tokens from pool ownership events 251/252"
                if reason == 347 and site == 102 and availability == 0 else
                "texture resolver Poll exposes only a status enum; it does not expose operation ID, "
                "origin opportunity, or exact readiness dependency"
                if (reason == 346 and site == 404) or (reason == 345 and site == 9) else
                "owner/caller state not represented at this component boundary"
                if availability == 0 else "NONE; availability is explicit"),
            "requires_async_completion": asynchronous,
            "async_dependency": (f"TEXTURE_RESOLVER_ENTRY_SOURCE={identity}; operation ID is not exposed"
                                 if reason == 345 and site == 9 else
                                 "TEXTURE_RESOLVER_OPERATION_ID_AND_SOURCE_ENTRY_NOT_EXPOSED_BY_POLL"
                                 if reason == 346 and site == 404 else
                                 identity if asynchronous else "NONE"),
            "lease_identity": (str(token) if reason == 347 and site in
                               (400, 401, 410, 411, 412, 420, 421, 430, 431, 440)
                               else "NONE"),
            "identity": identity, "facts": ":".join(str(v) for v in f),
        })
    rows.sort(key=lambda row: (row["mono_ns"], row["diagnostic_opportunity_identity"], row["seq"]))
    return rows


def build_gui_resolver_pending_binding(events):
    """Exact source-scoped reason a submitted upload could not yield a draw dependency lease."""
    admission = {
        1: "CREATED_VALID", 2: "ALREADY_VALID", 3: "EXISTING_BINDING_INVALID",
        4: "UPLOAD_ABSENT", 5: "UPLOAD_NOT_SUBMITTED", 6: "SOURCE_IDENTITY_MISMATCH",
        7: "REQUIRED_OWNER_MISSING", 8: "PENDING_IMAGE_ABSENT",
        9: "SUBMISSION_DEPENDENCY_INVALID",
    }
    create_failure = {
        101: "CREATE_IMAGE_INVALID", 102: "CREATE_EXECUTION_CONTEXT_INVALID",
        103: "CREATE_SOURCE_IDENTITY_INVALID", 104: "CREATE_UPLOAD_GENERATION_INVALID",
        105: "CREATE_DEPENDENCY_INVALID", 106: "CREATE_DEPENDENCY_CONTEXT_MISMATCH",
        107: "CREATE_SAMPLER_CONTEXT_MISMATCH", 108: "CREATE_SAMPLER_BANK_INVALID",
        109: "CREATE_SAMPLER_UNAVAILABLE", 110: "CREATE_DESCRIPTOR_CONTEXT_MISMATCH",
        111: "CREATE_DESCRIPTOR_POOL_INVALID", 112: "CREATE_DESCRIPTOR_POOL_EXHAUSTED",
        113: "CREATE_DESCRIPTOR_ALLOCATION_FAILED", 114: "CREATE_BINDING_ALLOCATION_FAILED",
        115: "CREATE_BINDING_INVALID",
    }
    rows = []
    for event in events:
        if event["component"] != 9 or event["reason"] != 263:
            continue
        f = event["facts"]
        reason = event["result"]
        packed_state = f[4]
        packed_descriptors = f[11]
        capacity = packed_descriptors & 0xffff
        outstanding = (packed_descriptors >> 16) & 0xffff
        native_result = (packed_descriptors >> 32) & 0xffffffff
        rows.append({
            "seq": event["seq"], "mono_ns": event["mono_ns"],
            "owner": f[0], "runtime_generation": f[1], "execution_context_generation": f[2],
            "source_identity": f[3], "admission_result": admission.get(
                reason, create_failure.get(reason, f"UNKNOWN_{reason}")),
            "entry_state": packed_state & 0xffff, "upload_state": (packed_state >> 16) & 0xffff,
            "recording_identity": f[5], "gui_resource_generation": f[6],
            "image_generation": f[7], "dependency_semaphore": f[8],
            "dependency_timeline_value": f[9], "queue_family": (f[10] >> 32) & 0xffffffff,
            "queue_index": f[10] & 0xffffffff, "descriptor_capacity": capacity,
            "descriptor_outstanding": outstanding,
            "descriptor_available": max(0, capacity - outstanding),
            "native_allocation_result": native_result,
            "identity_quality": "EXACT_RESOLVER_SOURCE_AND_SUBMITTED_UPLOAD_DEPENDENCY",
        })
    return rows


_GENERIC_SDR_TRANSITION_FUNCTION = {
    119: "VulkanRuntimeBundle::PresentCompletedNativeFrame",
    120: "VulkanRuntimeBundle::PresentCompletedOutputForPresentationTarget",
    297: "CWinSystemWaylandVulkan::PresentRender",
    298: "VulkanSdrWaylandPresentationCoordinator::Present",
    299: "VulkanSdrWaylandPresentationCoordinator::Present",
    302: "VulkanSdrWaylandPresentationCoordinator::Reconcile",
    303: "VulkanSdrWaylandPresentationCoordinator::ValidateRequest",
    304: "VulkanWaylandPresentationExecutor::Execute",
    305: "VulkanWaylandPresentationExecutor::Reconcile",
    306: "VulkanWaylandFrameLifecycle::Present",
    307: "VulkanWaylandFrameLifecycle::Present",
    308: "VulkanWaylandFrameLifecycle::Acquire",
    309: "VulkanWaylandFrameLifecycle::Acquire",
    310: "VulkanSdrWaylandPresentationCoordinator",
    318: "CWinSystemWaylandVulkan::HandleNativePresentationFeedback",
    322: "CWinSystemWaylandVulkan::PresentRender",
    323: "CWinSystemWaylandVulkan::PresentRender",
    324: "VulkanRuntimeBundle::ProgressNativeFrameWork",
    325: "VulkanRuntimeBundle::ProgressNativeFrameWork",
    326: "CWinSystemWaylandVulkan::PresentRender",
    327: "CWinSystemWaylandVulkan::PresentRender",
    329: "VulkanRuntimeBundle::ProgressNativeFrameWork",
    330: "VulkanRuntimeBundle::ProgressNativeFrameWork",
    331: "VulkanRuntimeBundle::ProgressNativeFrameWork",
    332: "CWinSystemWaylandVulkan::PrepareRuntimeFramePresentation",
    333: "VulkanRuntimeBundle::PresentCompletedOutputForPresentationTarget",
    334: "CWinSystemWaylandVulkan::PresentRender",
    335: "CWinSystemWaylandVulkan::PresentRender",
    336: "VulkanRuntimeFrameCoordinator::Start",
    337: "VulkanRuntimeFrameCoordinator::Reconcile",
    342: "VulkanSdrWaylandPresentationCoordinator::PresentOrReconcile",
}
_GENERIC_SDR_TRANSITION_EDGE = {
    297: "PRESENT_RENDER_DISPOSITION",
    298: "COORDINATOR_PRESENT_RESULT",
    302: "COORDINATOR_RECONCILE_RESULT",
    303: "REQUEST_VALIDATION",
    304: "NATIVE_EXECUTOR_EXECUTE",
    305: "NATIVE_EXECUTOR_RECONCILE",
    306: "WAYLAND_NATIVE_PRESENT_RETURN",
    307: "WAYLAND_NATIVE_PRESENT_ENTER",
    308: "SWAPCHAIN_ACQUIRE_ENTER",
    309: "SWAPCHAIN_ACQUIRE_RETURN",
    322: "OWNER_OPPORTUNITY_ENTRY",
    323: "RUNTIME_SELECTION",
    324: "RUNTIME_PROGRESS_ENTRY",
    325: "RUNTIME_PROGRESS_OWNER_STOP",
    326: "PRESENT_RENDER_OWNER_STOP",
    327: "PRESENT_RENDER_RUNTIME_ENVIRONMENT",
    329: "INITIAL_PROGRESS_GUARD",
    330: "GUI_FRAME_POLL",
    331: "FRAME_COORDINATOR_RECONCILE",
    332: "FRAME_CALLBACK_FEEDBACK_REQUEST_LINK",
    333: "PRESENTATION_TARGET_PREFLIGHT_PREDICATE",
    334: "SDR_CURRENT_AND_LAST_PRESENTED_OUTPUTS",
    335: "OWNER_STOP_DEPENDENCY_SNAPSHOT",
    336: "FRAME_COORDINATOR_START_RESULT",
    337: "FRAME_COORDINATOR_RECONCILE_RESULT",
    342: "EXACT_NEXT_LEGAL_EDGE",
}
_GENERIC_SDR_TRANSITION_SYNC = {
    297: "OWNER_CALL",
    298: "SYNCHRONOUS_CALL",
    302: "POLL_OR_OWNER_TRANSITION",
    304: "SYNCHRONOUS_SUBMISSION_PATH",
    305: "POLL_OR_OWNER_TRANSITION",
    308: "SYNCHRONOUS_ACQUIRE_CALL",
    309: "RESULT_MAY_NAME_ASYNC_DEPENDENCY",
}


def build_owner_opportunities(events):
    starts, selections, runtime_entries, runtime_stops, stops, decisions, sync_edges = {}, {}, {}, {}, {}, {}, {}
    output_snapshots, dependency_snapshots = {}, {}
    video_gui_source, video_gui_capacity, video_gui_generations, video_gui_authority = {}, {}, {}, {}
    for event in events:
        if event["component"] != 6:
            continue
        reason, facts = event["reason"], event["facts"]
        if reason == 322:
            starts[facts[0]] = event
        elif reason == 323:
            selections[facts[0]] = event
        elif reason == 324:
            runtime_entries.setdefault(facts[0], []).append(event)
        elif reason == 325:
            runtime_stops.setdefault(facts[0], []).append(event)
        elif reason == 326:
            stops[facts[0]] = event
        elif reason == 334:
            output_snapshots[facts[0]] = event
        elif reason == 335:
            dependency_snapshots[facts[0]] = event
        elif reason == 344:
            video_gui_source[facts[0]] = event
        elif reason == 345:
            video_gui_capacity[facts[0]] = event
        elif reason == 346:
            video_gui_generations[facts[0]] = event
        elif reason == 347:
            video_gui_authority[facts[0]] = event
        elif reason == 297:
            decisions[facts[0]] = event
    rows = []
    for identity, start in sorted(starts.items(), key=lambda item: item[1]["mono_ns"]):
        f, sf = start["facts"], stops.get(identity, {}).get("facts", [0] * 12)
        selection = selections.get(identity)
        selection_facts = selection["facts"] if selection else [0] * 12
        decision = decisions.get(identity)
        decision_facts = decision["facts"] if decision else [0] * 12
        progress_in = runtime_entries.get(identity, [])
        progress_out = runtime_stops.get(identity, [])
        edge = sync_edges.get(identity)
        output_snapshot = output_snapshots.get(identity)
        dependency_snapshot = dependency_snapshots.get(identity)
        source_snapshot = video_gui_source.get(identity)
        capacity_snapshot = video_gui_capacity.get(identity)
        generation_snapshot = video_gui_generations.get(identity)
        authority_snapshot = video_gui_authority.get(identity)
        progress_stop = progress_out[-1] if progress_out else None
        progress_stop_facts = progress_stop["facts"] if progress_stop else []
        # RUNTIME_PROGRESS_OWNER_STOP packs (result + 1) in bits 0..15 and
        # (Start result + 1) in bits 16..31. A nonzero Start field is the
        # production record that ProgressAccepted actually ran; do not infer
        # an attempt merely from an eligible-looking entry snapshot.
        packed_progress_result = progress_stop_facts[11] if len(progress_stop_facts) > 11 else 0
        start_result_plus_one = (packed_progress_result >> 16) & 0xffff
        rows.append({
            "opportunity_identity": identity, "timestamp_ns": start["mono_ns"],
            "application_iteration": f[2], "callback_generation": f[5],
            "callback_outstanding_entry": f[6], "rendered": f[3], "video_layer": f[4],
            "controller_state_entry": f[7], "runtime_owner_entry": f[8],
            "runtime_generation_entry": f[9], "active_target_generation_entry": f[10],
            "preparing_target_generation_entry": f[11],
            "runtime_selection_flags": selection_facts[1] if selection else "NOT_RECORDED",
            "selected_runtime_owner": selection_facts[7] if selection else "NOT_RECORDED",
            "selected_runtime_generation": selection_facts[8] if selection else "NOT_RECORDED",
            "progress_calls": len(progress_in), "progress_stops": len(progress_out),
            "coordinator_state_exit": sf[7], "gui_executor_state_exit": sf[8],
            "composition_executor_state_exit": sf[9], "sdr_output_executor_state_exit": sf[10],
            "sdr_presenter_pending_exit": sf[11], "native_disposition": decision["result"] if decision else "NOT_RECORDED",
            "owner_stop_reason": stops.get(identity, {}).get("result", "OWNER_STOP_NOT_RECORDED"),
            "pending_flags": sf[4], "synchronous_edge_recorded": bool(edge),
            "synchronous_edge_facts": ":".join(str(v) for v in edge["facts"]) if edge else "NOT_ESTABLISHED",
            "progress_entry_facts": " || ".join(":".join(str(v) for v in e["facts"]) for e in progress_in),
            "progress_stop_facts": " || ".join(":".join(str(v) for v in e["facts"]) for e in progress_out),
            "decision_facts": ":".join(str(v) for v in decision_facts),
            "output_owner_snapshot": (":".join(str(v) for v in output_snapshot["facts"])
                                      if output_snapshot else "NOT_RECORDED"),
            "stop_dependency_snapshot": (":".join(str(v) for v in dependency_snapshot["facts"])
                                         if dependency_snapshot else "NOT_RECORDED"),
            "video_gui_source_snapshot": (":".join(str(v) for v in source_snapshot["facts"])
                                          if source_snapshot else "NOT_RECORDED"),
            "video_gui_capacity_snapshot": (":".join(str(v) for v in capacity_snapshot["facts"])
                                             if capacity_snapshot else "NOT_RECORDED"),
            "video_gui_generation_snapshot": (":".join(str(v) for v in generation_snapshot["facts"])
                                               if generation_snapshot else "NOT_RECORDED"),
            "video_gui_authority_snapshot": (":".join(str(v) for v in authority_snapshot["facts"])
                                              if authority_snapshot else "NOT_RECORDED"),
            "video_gui_start_attempted": start_result_plus_one != 0,
            "video_gui_start_result": (start_result_plus_one - 1
                                        if start_result_plus_one else "NOT_ATTEMPTED_OR_NOT_RECORDED"),
            "video_gui_start_classification": classify_video_gui_owner_snapshot(
                source_snapshot, capacity_snapshot, generation_snapshot, authority_snapshot,
                progress_stop),
        })
    return rows


def classify_video_gui_owner_snapshot(source_event, capacity_event, generation_event,
                                      authority_event=None, progress_stop_event=None):
    """Conservative diagnostic classification; never substitutes for coordinator admission."""
    if not source_event or not capacity_event or not generation_event or not authority_event:
        return "INSUFFICIENT_EVIDENCE"
    if not progress_stop_event or len(progress_stop_event.get("facts", [])) <= 11:
        return "INSUFFICIENT_EVIDENCE"
    s, c, g = source_event["facts"], capacity_event["facts"], generation_event["facts"]
    a = authority_event["facts"]
    if not s[6] or not s[7] or not s[8] or not s[9]:
        return "SOURCE_OR_TICKET_UNQUALIFIED"
    if not s[10] or not g[4] or not g[5]:
        return "GEOMETRY_OR_GUI_UNQUALIFIED"
    if not c[1] or not c[2] or not g[1] or not g[2]:
        return "RUNTIME_OR_GENERATION_UNQUALIFIED"
    if not all(a[1:]):
        return "RUNTIME_OR_GENERATION_UNQUALIFIED"
    # COMPLETE is enum value zero in the runtime coordinator. Production records use +1;
    # UINT64_MAX marks an unavailable pre-progression entry snapshot.
    if c[3] == (1 << 64) - 1:
        return "INSUFFICIENT_EVIDENCE"
    if c[3] != 1:
        return "PENDING_TRANSACTION"
    # Executor status values are recorded +1; COMPLETE is enum value 2 for composition and
    # enum value 2 for SDR output. Pool availability and leases remain independent facts.
    if c[6] != 1 or c[5] != 3:
        return "COMPOSITION_CAPACITY_UNAVAILABLE"
    if c[8] != 1 or c[7] != 3 or c[9] or c[10] or c[11] or g[11]:
        return "SDR_OUTPUT_CAPACITY_UNAVAILABLE"
    packed_progress_result = progress_stop_event["facts"][11]
    if ((packed_progress_result >> 16) & 0xffff) != 0:
        return "START_ATTEMPTED"
    return "ELIGIBLE_NOT_ATTEMPTED"


def build_gui_composition_chain(events):
    """Join the per-opportunity presentation chain; preserve unavailable joins explicitly."""
    composition_links = {}
    for e in events:
        if e["component"] == 13 and e["reason"] == 338 and e["facts"][0]:
            composition_links[e["facts"][0]] = e
    rows = []
    for event in build_generic_sdr_present_decisions(events):
        link = composition_links.get(event["opportunity_identity"])
        lf = link["facts"] if link else [0] * 12
        rows.append({
            "opportunity_identity": event["opportunity_identity"],
            "application_iteration": event["application_iteration"],
            "timestamp_ns": event["timestamp_ns"],
            "source_ticket": event["gui_transaction_identity"],
            "gui_content_generation": event["gui_content_generation"],
            "gui_lease": event["gui_lease_identity"],
            "composition_submission": (f"EXACT_OPPORTUNITY_SOURCE={lf[2]}:{lf[3]}:{lf[4]}_"
                                        f"ticket={lf[5]}:{lf[6]}_content={lf[7]}"
                                        if link else "NOT_EXACTLY_JOINED_TO_PRESENTRENDER_OPPORTUNITY"),
            "composition_completion": ("SUBMISSION_LINKED;COMPLETION_REMAINS_TOKEN_EVENT"
                                       if link else "NOT_EXACTLY_JOINED_TO_PRESENTRENDER_OPPORTUNITY"),
            "sdr_output_submission": event["publication_event"],
            "sdr_output_completion": event["publication_available_seq"],
            "publication_handle": event["output_handle"],
            "presentation_acquire": event["acquire_status"],
            "native_present": event["native_wsi_call_return"],
            "feedback": event["feedback_outcome"],
            "present_release": event["present_release_image_facts"],
            "first_failed_predicate": event["first_failed_predicate"],
            "join_quality": ("EXACT_PRESENT_OPPORTUNITY_AND_COMPOSITION_TRANSACTION"
                             if link else "EXACT_PRESENT_OPPORTUNITY;GUI_COMPOSITION_ONLY_HANDLE_JOIN"),
            "facts": event["raw_coordinator_facts"],
        })
    return rows


def build_wsi_image_lifecycle(events):
    """One row per available acquired-image or present-release lifecycle observation."""
    selected = {101, 304, 305, 306, 307, 308, 309, 321}
    rows = []
    for event in events:
        if event["component"] != 6 or event["reason"] not in selected:
            continue
        facts = event["facts"]
        rows.append({"seq": event["seq"], "mono_ns": event["mono_ns"],
                     "opportunity_identity": facts[0] if event["reason"] != 101 else facts[11],
                     "reason": event["reason"], "event": EVENTS.get(event["event"], "unknown"),
                     "result": event["result"], "image_or_release_identity": ":".join(str(v) for v in facts[:8]),
                     "state_transition": "NOT_ALL_LIFECYCLE_TRANSITIONS_HAVE_EXACT_OPPORTUNITY_ID",
                     "dependency": ":".join(str(v) for v in facts[8:]),
                     "facts": ":".join(str(v) for v in facts)})
    return rows


def build_generic_sdr_publication_lifecycle(events):
    """Exact SDR output-handle publication/rejection lifecycle from its owner."""
    rows = []
    for e in events:
        if e["component"] != 5 or e["reason"] != 312:
            continue
        f = e["facts"]
        rows.append({
            "seq": e["seq"], "mono_ns": e["mono_ns"],
            "application_iteration": f[0], "event": EVENTS.get(e["event"], "unknown"),
            "result": e["result"],
            "output_handle": f"pool={f[4]},slot={f[5]},slotGeneration={f[6]},targetGeneration={f[7]},imageGeneration={f[8]}",
            "output_transform_generation": f[9], "realization_generation": f[10],
            "completion_token": f[11], "output_valid": f[1],
            "publication_already_occupied": f[2], "readers": f[3],
            "owner_fact": "SUCCESSFUL_PUBLICATION" if e["event"] == 12 else
                          "REJECT_INVALID_OUTPUT" if e["result"] == 1 else
                          "REJECT_PUBLICATION_OCCUPIED" if e["result"] == 2 else
                          "REJECT_READERS_OUTSTANDING" if e["result"] == 3 else "UNKNOWN",
            "identity_quality": "EXACT_OUTPUT_HANDLE_AND_GENERATIONS",
            "facts": ":".join(str(v) for v in f),
        })
    return rows


def build_generic_sdr_composition_lifecycle(events):
    """Expose composition admission plus the existing target/submit/completion records."""
    admissions = {}
    outputs = {}
    gui_only_iterations = set()
    for e in events:
        if e["component"] != 13:
            continue
        if e["reason"] == 310:
            admissions[str(e["facts"][0])] = e
            if e["facts"][1] == 0:
                gui_only_iterations.add(str(e["facts"][0]))
        elif e["reason"] == 311:
            outputs[str(e["facts"][0])] = e
    rows = []
    for e in events:
        if e["component"] != 13:
            continue
        f = e["facts"]
        event_name = EVENTS.get(e["event"], "unknown")
        gui_only_admission_event = e["reason"] == 310 and f[1] == 0
        gui_only_output_event = e["reason"] == 311 and str(f[0]) in gui_only_iterations
        gui_only_legacy_event = (
            e["reason"] == 1 and event_name in ("admit", "submit", "complete", "state")
        ) or (e["reason"] == 0 and event_name == "reject" and len(f) > 3 and f[3] == 0) or (
            e["reason"] in (20, 21) and event_name == "defer" and len(f) > 3 and f[3] == 0)
        if not (gui_only_admission_event or gui_only_output_event or gui_only_legacy_event or
                (e["reason"] == 313 and f[1] == 0)):
            continue
        if e["reason"] == 310:
            iteration = f[0]
            source = f"{f[2]}:{f[3]}:{f[4]}"
            gui_target = f"pool={f[7]},slot={f[8]},slotGeneration={f[9]}"
            output_target = "NOT_ACQUIRED_AT_ADMISSION"
            mode = f[1]
            admission = "ACCEPTED" if e["result"] == 0 else "REJECTED"
        elif e["reason"] == 311:
            iteration = f[0]
            source = "SEE_ADMISSION_FOR_ITERATION"
            gui_target = f"pool={f[4]},slot={f[5]},slotGeneration={f[6]},targetGeneration={f[7]}"
            output_target = f"pool={f[8]},slot={f[9]},slotGeneration={f[10]},targetGeneration={f[11]}"
            mode = "SEE_ADMISSION_FOR_ITERATION"
            admission = "OUTPUT_LEASE_ACQUIRED"
        elif e["reason"] == 313:
            iteration = f[0]
            source = f"{f[2]}:{f[3]}:{f[4]}"
            gui_target = f"pool={f[8]},slot={f[9]},slotGeneration={f[10]},targetGeneration={f[11]}"
            output_target = "SEE_EXACT_OUTPUT_LEASE_FOR_APPLICATION_ITERATION"
            mode = f[1]
            admission = "COMPOSITION_TRANSACTION_IDENTITIES"
        else:
            iteration = "NOT_PRESENT_IN_EXISTING_COMPOSITION_EVENT"
            source = f"{f[0]}:{f[1]}:{f[2]}" if len(f) >= 3 else "UNAVAILABLE"
            gui_target = (f"pool={f[3]},slot={f[4]},slotGeneration={f[5]},targetGeneration={f[6]}"
                          if len(f) >= 7 else "NOT_RECORDED")
            output_target = (f"pool={f[7]},slot={f[8]},slotGeneration={f[9]},targetGeneration={f[10]}"
                             if len(f) >= 11 else "NOT_RECORDED")
            mode = e["reason"] - 1 if e["event"] in (2, 3, 4, 5) and e["reason"] in (1, 2, 3) else "IN_FACTS_OR_NOT_RECORDED"
            admission = "LIFECYCLE_EVENT"
        rows.append({"seq": e["seq"], "mono_ns": e["mono_ns"],
                     "event": event_name, "reason": e["reason"],
                     "result": e["result"], "composition_mode": mode, "source": source,
                     "admission": admission, "gui_target": gui_target,
                     "output_target": output_target,
                     "first_failed_predicate": GUI_COMPOSITION_ADMISSION_REASONS.get(e["result"], "NOT_AN_ADMISSION_GATE")
                         if e["reason"] == 310 else "NOT_AN_ADMISSION_GATE",
                     "runtime_or_context_generation": f[11] if e["reason"] in (1, 2, 3) else "SEE_ADMISSION_OR_OUTPUT_RECORD",
                     "application_iteration": iteration,
                     "admission_record_seq": admissions.get(str(iteration), {}).get("seq", ""),
                     "output_lease_record_seq": outputs.get(str(iteration), {}).get("seq", ""),
                     "gui_content_generation": f[7] if e["reason"] == 313 else "NOT_IN_EVENT",
                     "join_quality": "EXACT_APPLICATION_ITERATION_FOR_NEW_RECORDS;LEGACY_EVENTS_SOURCE_TARGET_ONLY",
                     "facts": ":".join(str(v) for v in f)})
    return rows


def build_wayland_output_routes(events):
    """Join output authority and realization to WSI facts by exact generations."""
    selections = {}
    contracts = {}
    wsi_presents = defaultdict(list)
    for event in events:
        if event["component"] != 6:
            continue
        facts = event["facts"]
        # VulkanWaylandSwapchain reason 100 records the exact surface/swapchain generations and
        # VkColorSpaceKHR/VkFormat used by each vkQueuePresentKHR call. It has no runtime-owner
        # field; use the exact resource-generation pair and never a timestamp join.
        if event["reason"] == 100 and event["event"] in (3, 5) and len(facts) >= 8:
            wsi_presents[(facts[0], facts[1])].append(event)
            continue
        if event["event"] != 12:
            continue
        if event["reason"] not in (350, 351) or len(facts) < 12:
            continue
        key = tuple(facts[:4])  # runtime owner/generation + surface/swapchain generation
        if event["reason"] == 350:
            selections[key] = event
        else:
            contracts[key] = event

    route_keys = set(selections) | set(contracts)
    # Preserve recorder-only WSI format evidence even for legacy captures that predate the
    # activation snapshot. These rows explicitly lack runtime-owner mapping; no owner is inferred.
    route_surface_swapchains = {(key[2], key[3]) for key in route_keys}
    route_keys.update((0, 0, surface_generation, swapchain_generation)
                      for surface_generation, swapchain_generation in wsi_presents
                      if (surface_generation, swapchain_generation) not in
                      route_surface_swapchains)

    rows = []
    for key in sorted(route_keys):
        selection = selections.get(key)
        contract = contracts.get(key)
        sf = selection["facts"] if selection else [0] * 12
        cf = contract["facts"] if contract else [0] * 12
        capability_flags = sf[9]
        contract_flags = cf[11]
        present_events = wsi_presents.get((key[2], key[3]), [])
        present_facts = [event["facts"] for event in present_events]
        rows.append({
            "runtime_owner": key[0] if key[0] else "",
            "runtime_generation": key[1] if key[1] else "",
            "surface_generation": key[2], "swapchain_generation": key[3],
            "selection_record": "PRESENT" if selection else "MISSING",
            "selection_seq": selection["seq"] if selection else "",
            "selected_output_global": sf[4] if selection else "",
            "backend_id_fnv1a64": sf[5] if selection else "",
            "display_output_generation": sf[6] if selection else "",
            "environment_display_generation": sf[7] if selection else "",
            "environment_settings_generation": sf[8] if selection else "",
            "display_capability_query_status": capability_flags & 0xFF,
            "supports_hdr10": (capability_flags >> 8) & 1,
            "supports_hlg": (capability_flags >> 9) & 1,
            "effective_kodi_hdr_enabled": (capability_flags >> 10) & 1,
            "policy_snapshot_matches_runtime_environment": (capability_flags >> 11) & 1,
            "hdr_output_preference": (capability_flags >> 16) & 0xFF,
            "output_policy_authority": sf[10] if selection else "",
            "output_policy_generation": sf[11] if selection else "",
            "realized_contract_record": "PRESENT" if contract else "MISSING",
            "contract_seq": contract["seq"] if contract else "",
            "vk_format": cf[4] if contract else "",
            "vk_color_space": cf[5] if contract else "",
            "presentation_signal": cf[6] if contract else "",
            "surface_encoding": cf[7] if contract else "",
            "primaries": cf[8] if contract else "",
            "transfer": cf[9] if contract else "",
            "range": cf[10] if contract else "",
            "channel_depth": contract_flags & 0xFF if contract else "",
            "semantic_authority": (contract_flags >> 8) & 0xFF if contract else "",
            "wsi_color_authority": (contract_flags >> 16) & 0xFF if contract else "",
            "policy_encoding": (contract_flags >> 24) & 0xFF if contract else "",
            "policy_primaries": (contract_flags >> 32) & 0xFF if contract else "",
            "explicit_transfer": (contract_flags >> 40) & 1 if contract else "",
            "explicit_range": (contract_flags >> 41) & 1 if contract else "",
            "opaque_alpha": (contract_flags >> 42) & 1 if contract else "",
            "wsi_join": ("EXACT_SURFACE_SWAPCHAIN_GENERATIONS" if present_events
                         else "NO_MATCHING_WSI_PRESENT_CALL"),
            "wsi_present_call_count": len(present_events),
            "wsi_present_success_count": sum(event["event"] == 3 for event in present_events),
            "wsi_present_reject_count": sum(event["event"] == 5 for event in present_events),
            "wsi_vk_formats": ";".join(str(value) for value in sorted(
                {facts[7] for facts in present_facts})),
            "wsi_vk_color_spaces": ";".join(str(value) for value in sorted(
                {facts[6] for facts in present_facts})),
            "wsi_image_generations": ";".join(str(value) for value in sorted(
                {facts[2] for facts in present_facts})),
            "wsi_image_indices": ";".join(str(value) for value in sorted(
                {facts[3] for facts in present_facts})),
        })
    return rows


def build_video_color_policy_decisions(events):
    """Decode exact VideoColorPolicy inputs and route for each source decision."""
    rows = []
    for event in events:
        if (event["component"] != 2 or event["event"] != 12 or event["reason"] != 503 or
                len(event["facts"]) < 12):
            continue
        f = event["facts"]
        inputs = f[7]
        outcome = f[8]
        disposition = outcome & 0xFF
        execution = (outcome >> 8) & 0xFF
        fallback = (outcome >> 16) & 0xFF
        rows.append({
            "seq": event["seq"], "mono_ns": event["mono_ns"],
            "source_identity": f"{f[0]}:{f[1]}:{f[2]}",
            "source_epoch": f[0], "source_sequence": f[1], "timeline_generation": f[2],
            "renderer_generation": f[3], "display_generation": f[4],
            "settings_generation": f[5], "source_class": VIDEO_SOURCE_CLASSES.get(f[6], "UNKNOWN"),
            "hdr_output_preference": HDR_OUTPUT_PREFERENCES.get(inputs & 0xFF, "UNKNOWN"),
            "display_hdr_enabled": (inputs >> 8) & 1,
            "tone_map_method": VIDEO_TONE_MAP_METHODS.get((inputs >> 16) & 0xFF, "UNKNOWN"),
            "sdr_output_requested": (inputs >> 24) & 1,
            "color_processor_allowed": (inputs >> 25) & 1,
            "can_tone_map_evaluated": (inputs >> 26) & 1,
            "can_tone_map": (inputs >> 27) & 1,
            "policy_disposition": POLICY_DISPOSITIONS.get(disposition, "UNKNOWN"),
            "execution": COLOR_EXECUTION_DISPOSITIONS.get(execution, "UNKNOWN"),
            "safe_fallback_execution": SAFE_FALLBACK_EXECUTIONS.get(fallback, "UNKNOWN"),
            "policy_reason": POLICY_REASONS.get(f[9], "UNKNOWN"),
            "policy_reason_value": f[9], "output_encoding": f[10],
            "processing_tone_map": f[11], "facts": ":".join(str(value) for value in f)})
    return rows


def build_wayland_image_description_presentations(events):
    """Join marshalled description -> WSI attempt -> queuePresent -> exact feedback.

    No timestamp or serial-number-only association is used. The WSI key is
    (surface generation, swapchain generation, present serial); the image-description key
    includes runtime/output-policy/capability and surface/drawable generations.
    """
    attachments = []
    bindings = {}
    binding_details = {}
    wsi = defaultdict(list)
    feedback = defaultdict(list)
    wsi_surface_commits = defaultdict(list)
    for event in events:
        if event["component"] != 6:
            continue
        f = event["facts"]
        if event["reason"] == 352 and event["event"] == 12 and len(f) >= 12:
            attachments.append(event)
        elif event["reason"] == 353 and event["event"] == 12 and len(f) >= 12:
            bindings[(f[0], f[1], f[2], f[3])] = event
        elif event["reason"] == 354 and event["event"] == 12 and len(f) >= 12:
            binding_details[(f[0], f[1], f[2], f[3])] = event
        elif event["reason"] == 100 and event["event"] in (3, 5) and len(f) >= 8:
            # reason 100: surface, swapchain, image, index, serial, context, colorspace, format...
            wsi[(f[0], f[1], f[4])].append(event)
        elif event["reason"] == 318 and event["event"] in (4, 5) and len(f) >= 2:
            feedback[f[1]].append(event)
        elif (event["reason"] == 118 and event["event"] == 3 and event["result"] == 2 and
              len(f) >= 7):
            # Result 2 is the WSI-owned commit correlation schema. Other reason-118 records
            # describe separate Kodi commits whose facts[4] is an application iteration.
            wsi_surface_commits[(f[4], f[1], f[3], f[5], f[6], f[2])].append(event)

    rows = []
    for key, binding in sorted(bindings.items(), key=lambda item: item[1]["seq"]):
        detail = binding_details.get(key)
        a = binding["facts"]
        matching_attachments = []
        if detail:
            b = detail["facts"]
            for attachment in attachments:
                d = attachment["facts"]
                if (attachment["result"] == 1 and
                        a[4] == d[0] and a[5] == d[1] and a[6] == d[2] and a[7] == d[3] and
                        b[4] == d[4] and b[5] == d[5] and b[6] == d[6] and b[7] == d[7] and
                        a[9] == d[8] and b[8] == d[8] and a[10] == d[9] and b[9] == d[9] and
                        a[11] == d[10] and b[10] == d[10] and b[11] == d[11]):
                    matching_attachments.append(attachment)
        present_events = wsi.get((a[2], a[3], a[0]), [])
        feedback_events = feedback.get(a[1], [])
        commit_events = wsi_surface_commits.get((a[1], a[2], a[3], a[4], a[5], a[11]), [])
        description_exact = (binding["result"] == 1 and detail is not None and
                             detail["result"] == 1 and bool(matching_attachments))
        wsi_accepted = bool(present_events and present_events[-1]["event"] == 3)
        rows.append({
            "present_serial": a[0], "feedback_id": a[1],
            "runtime_owner": a[4], "runtime_generation": a[5],
            "output_policy_authority": a[6], "output_policy_generation": a[7],
            "capability_generation": a[8], "surface_generation": a[9],
            "drawable_generation": a[10], "presentation_generation": a[11],
            "swapchain_generation": a[3],
            "description_marshal_record": "MATCHED" if matching_attachments else "MISSING_OR_MISMATCHED",
            "description_marshal_seq": matching_attachments[-1]["seq"] if matching_attachments else "",
            "description_identity_exact": int(description_exact),
            "wsi_present_record": "MATCHED" if present_events else "MISSING",
            "wsi_present_seq": present_events[-1]["seq"] if present_events else "",
            "wsi_call_result": present_events[-1]["result"] if present_events else "",
            "wsi_status": ("QUEUE_PRESENT_ACCEPTED" if present_events and
                           present_events[-1]["event"] == 3 else
                           "QUEUE_PRESENT_REJECTED" if present_events else "NO_QUEUE_PRESENT_RECORD"),
            # Vulkan WSI does not expose the internal Wayland wl_surface.commit request serial.
            # The result-2 reason-118 record is an exact Kodi-local WSI commit correlation;
            # other result variants are intentionally excluded from this identity join.
            "wl_surface_commit_protocol_identity": "NOT_EXPOSED_BY_VULKAN_WSI",
            "wsi_surface_commit_trace_record": "MATCHED" if commit_events else "MISSING",
            "wsi_surface_commit_trace_ids": ";".join(
                str(item["facts"][0]) for item in commit_events),
            "wsi_surface_commit_trace_seqs": ";".join(
                str(item["seq"]) for item in commit_events),
            "commit_relation": ("EXACT_DESCRIPTION_WSI_AND_LOCAL_COMMIT_TRACE;PROTOCOL_SERIAL_UNAVAILABLE"
                                if wsi_accepted and description_exact and commit_events else
                                "ACCEPTED_WSI_OR_EXACT_DESCRIPTION_COMMIT_LINK_MISSING"),
            "separate_kodi_surface_commits_joined": 0,
            "feedback_record": "MATCHED" if feedback_events else "MISSING",
            "feedback_seqs": ";".join(str(row["seq"]) for row in feedback_events),
            "feedback_outcomes": ";".join(
                "PRESENTED" if row["event"] == 4 else "DISCARDED_OR_REJECTED"
                for row in feedback_events),
            "attachment_binding_seq": binding["seq"],
            "binding_details_seq": detail["seq"] if detail else "",
            "timestamp_join_used": False})
    return rows


def build_physical_presentation(events, start_ns=None, end_ns=None):
    """Join compositor timestamps and exact output identity to native attempts."""
    scheduler = {}
    source_tickets = {}
    selected_targets = {}
    selected_targets_by_source_generation = {}
    attempts = {}
    feedback = {}
    duplicate_feedback_ids = 0
    for event in events:
        c, op, reason, f = (event["component"], event["event"], event["reason"],
                            event["facts"])
        if c == 1 and op == 2 and reason == 10 and any(f[:3]):
            source = tuple(f[:3])
            scheduler.setdefault(source, {"current_ns": event["mono_ns"], "handle_index": f[3],
                                          "handle_generation": f[4], "pts_bits": f[5],
                                          "media_time_bits": f[6], "speed_bits": f[7]})
        # Producer completion record: source S/I/G and immutable ticket authority/value.
        if c == 5 and op == 4 and reason == 1 and any(f[:3]) and len(f) >= 10:
            source_tickets[tuple(f[:3])] = (f[8], f[9])
        # Output selection carries exact pool/slot/target generation and feedback ID.
        if c == 11 and op == 2 and reason == 208 and len(f) >= 12 and f[11]:
            target = {"source": tuple(f[:3]), "pool_generation": f[3],
                      "slot": f[4], "slot_generation": f[5],
                      "target_generation": f[6], "candidate": f[7],
                      "runtime_owner": f[8], "execution_context": f[9],
                      "completion_token": f[10]}
            selected_targets[f[11]] = target
            # Profile-local deduplication may retain only the first selection event for
            # one immutable target, whose feedback ID can precede its eventual native use.
            # Recover that join only from exact source + target-generation identity, and
            # refuse it if distinct selected outputs claim the same key.
            key = (target["source"], target["target_generation"])
            previous = selected_targets_by_source_generation.get(key)
            if previous is None:
                selected_targets_by_source_generation[key] = target
            elif any(previous[field] != target[field] for field in (
                    "pool_generation", "slot", "slot_generation", "candidate",
                    "runtime_owner", "execution_context", "completion_token")):
                selected_targets_by_source_generation[key] = None
        if c == 6 and reason in (110, 111) and op == 3:
            feedback_id = f[10] if len(f) > 10 else 0
            if not feedback_id:
                continue
            source = tuple(f[:3]) if any(f[:3]) else selected_targets.get(
                feedback_id, {}).get("source")
            attempts[feedback_id] = {"source": source, "attempt_id": event["seq"],
                                     "submit_ns": event["mono_ns"],
                                     "runtime_owner": f[3], "runtime_generation": f[4],
                                     "target_generation": f[5], "drawable": f[6],
                                     "authority_identity": f[7]}
        if c == 6 and reason == 0 and op in (4, 5) and f and f[0]:
            # Callback records use schema 1. Later owner-thread consumption records have no
            # schema marker and must never overwrite the original callback timestamp.
            if len(f) >= 10 and f[9] == 1:
                if f[0] in feedback:
                    duplicate_feedback_ids += 1
                    continue
                feedback[f[0]] = {"result": event["result"], "authority_identity": f[1],
                                 "callback_event_ns": event["mono_ns"],
                                 "callback_arrival_ns": f[2],
                                 "presented_ns": f[3] if f[8] else "",
                                 "refresh_ns": f[4] if f[8] and f[4] else "",
                                 "sequence": f[5] if f[8] else "",
                                 "flags": f[6], "presentation_clock_id": f[7],
                                 "timestamp_valid": bool(f[8]),
                                 "recorder_clock_id": f[10] if len(f) > 10 else 0,
                                 "presentation_clock_known": bool(f[11]) if len(f) > 11 else False}
            elif f[0] not in feedback:
                feedback[f[0]] = {"result": event["result"],
                                 "authority_identity": f[1] if len(f) > 1 else "",
                                 "callback_event_ns": event["mono_ns"],
                                 "callback_arrival_ns": event["mono_ns"],
                                 "presented_ns": "", "refresh_ns": "", "sequence": "",
                                 "flags": "", "presentation_clock_id": "",
                                 "timestamp_valid": False, "recorder_clock_id": 0,
                                 "presentation_clock_known": False}

    rows = []
    for feedback_id, attempt in attempts.items():
        record = feedback.get(feedback_id, {
            "result": None, "authority_identity": "", "callback_event_ns": "",
            "callback_arrival_ns": "",
            "presented_ns": "", "refresh_ns": "", "sequence": "", "flags": "",
            "presentation_clock_id": "", "timestamp_valid": False,
            "recorder_clock_id": 0, "presentation_clock_known": False})
        source = attempt["source"]
        target = selected_targets.get(feedback_id, {})
        if source is None:
            source = target.get("source")
        if source is None:
            continue
        source = tuple(source)
        target = selected_targets.get(feedback_id, {})
        if not target:
            target = selected_targets_by_source_generation.get(
                (source, attempt["target_generation"])) or {}
        clock_id = record["presentation_clock_id"]
        recorder_clock_id = record["recorder_clock_id"]
        clock_comparable = bool(record["timestamp_valid"] and
                                record["presentation_clock_known"] and
                                recorder_clock_id and clock_id == recorder_clock_id)
        sample = scheduler.get(source, {})
        pts = media = speed = projected = ""
        if sample:
            pts = _double_from_u64(sample["pts_bits"])
            media = _double_from_u64(sample["media_time_bits"])
            speed = _double_from_u64(sample["speed_bits"])
            if math.isfinite(pts) and math.isfinite(media) and math.isfinite(speed) and speed:
                # RenderManager records CDVDClock values in DVD_TIME_BASE units (1e6/s).
                projected = sample["current_ns"] + (pts - media) / 1e6 / speed * 1e9
        presented_ns = record["presented_ns"] if clock_comparable else ""
        rows.append({"source_epoch": source[0], "source_sequence": source[1],
                     "timeline_generation": source[2], "source_pts": pts,
                     "projected_pts_mono_ns": projected,
                     "current_mono_ns": sample.get("current_ns", ""),
                     "render_handle_index": sample.get("handle_index", ""),
                     "render_handle_generation": sample.get("handle_generation", ""),
                     "ticket_authority_generation": source_tickets.get(source, ("", ""))[0],
                     "ticket_identity": source_tickets.get(source, ("", ""))[1],
                     "native_attempt_id": attempt["attempt_id"],
                     "native_submit_mono_ns": attempt["submit_ns"],
                     "feedback_id": feedback_id,
                     "feedback_authority_identity": record["authority_identity"],
                     "feedback_result": ("PRESENTED" if record["result"] == 0 else
                                          "DISCARDED" if record["result"] == 1 else
                                          "NO_FEEDBACK"),
                     "compositor_presented_ns": record["presented_ns"],
                     "presentation_clock_id": clock_id,
                     "presentation_clock_known": record["presentation_clock_known"],
                     "recorder_clock_id": recorder_clock_id,
                     "clock_comparable": clock_comparable,
                     "refresh_interval_ns": record["refresh_ns"],
                     "compositor_sequence": record["sequence"],
                     "presentation_flags": record["flags"],
                     "callback_arrival_mono_ns": record["callback_arrival_ns"],
                     "callback_event_mono_ns": record["callback_event_ns"],
                     "callback_delivery_delay_ns": (record["callback_arrival_ns"] - presented_ns
                         if presented_ns != "" and clock_comparable else ""),
                     "compositor_interval_ns": "", "refresh_count_spacing": "",
                     "source_sequence_delta": "", "source_pts_delta_clock_units": "",
                     "source_skip_count": "", "source_order_classification": "UNKNOWN",
                     "native_submit_phase_ns": (attempt["submit_ns"] - projected
                         if projected != "" else ""),
                     "physical_presentation_phase_ns": (presented_ns - projected
                         if presented_ns != "" and projected != "" else ""),
                     "pool_generation": target.get("pool_generation", ""),
                     "output_slot": target.get("slot", ""),
                     "slot_generation": target.get("slot_generation", ""),
                     "target_generation": target.get("target_generation",
                                                      attempt["target_generation"]),
                     "candidate_generation": target.get("candidate", ""),
                     "target_identity_matches": (target.get("target_generation",
                                                              attempt["target_generation"]) ==
                                                  attempt["target_generation"]
                                                  if target else ""),
                     "selected_output_source_matches": (target.get("source") == source
                                                         if target else ""),
                     "runtime_owner": attempt["runtime_owner"],
                     "runtime_generation": attempt["runtime_generation"],
                     "execution_context": target.get("execution_context", ""),
                     "completion_token": target.get("completion_token", "")})
    if start_ns is not None or end_ns is not None:
        rows = [row for row in rows
                if (row["current_mono_ns"] != "" and
                    (start_ns is None or row["current_mono_ns"] >= start_ns) and
                    (end_ns is None or row["current_mono_ns"] < end_ns)) or
                (row["current_mono_ns"] == "" and
                 (start_ns is None or row["native_submit_mono_ns"] >= start_ns) and
                 (end_ns is None or row["native_submit_mono_ns"] < end_ns))]
    rows.sort(key=lambda row: row["native_submit_mono_ns"])
    presented = [row for row in rows if row["feedback_result"] == "PRESENTED"]
    phases = [row["physical_presentation_phase_ns"] for row in presented
              if row["physical_presentation_phase_ns"] != ""]
    absolute_phases = [abs(value) for value in phases]
    callback_delays = [row["callback_delivery_delay_ns"] for row in presented
                       if row["callback_delivery_delay_ns"] != ""]
    refresh_counts = []
    refresh_intervals = []
    pts_deltas = []
    comparable_presented = sorted((row for row in presented if row["clock_comparable"]),
                                  key=lambda row: row["compositor_presented_ns"])
    source_order_qualified = bool(presented) and len(comparable_presented) == len(presented)
    for previous, current in zip(comparable_presented, comparable_presented[1:]):
        current["compositor_interval_ns"] = (current["compositor_presented_ns"] -
                                             previous["compositor_presented_ns"])
        if previous["compositor_sequence"] != "" and current["compositor_sequence"] != "":
            sequence_delta = current["compositor_sequence"] - previous["compositor_sequence"]
            if sequence_delta < 0:
                sequence_delta &= (1 << 64) - 1
            current["refresh_count_spacing"] = sequence_delta
        if (previous["timeline_generation"] == current["timeline_generation"] and
                previous["source_epoch"] == current["source_epoch"]):
            sequence_delta = current["source_sequence"] - previous["source_sequence"]
            current["source_sequence_delta"] = sequence_delta
            if previous["source_pts"] != "" and current["source_pts"] != "":
                current["source_pts_delta_clock_units"] = (current["source_pts"] -
                                                            previous["source_pts"])
            current["source_skip_count"] = max(0, sequence_delta - 1)
            current["source_order_classification"] = (
                "DUPLICATE" if sequence_delta == 0 else
                "INVERSION" if sequence_delta < 0 else
                "SKIPPED_SOURCE" if sequence_delta > 1 else "NEXT_SOURCE")
    refresh_intervals = [row["refresh_interval_ns"] for row in comparable_presented
                         if row["refresh_interval_ns"] != "" and
                         row["refresh_interval_ns"] > 0]
    source_skips = []
    inversions = 0
    duplicates = 0
    for previous, current in zip(comparable_presented, comparable_presented[1:]):
        if previous["timeline_generation"] == current["timeline_generation"] and \
                previous["source_epoch"] == current["source_epoch"]:
            delta = current["source_sequence"] - previous["source_sequence"]
            if delta == 0:
                duplicates += 1
            elif delta < 0:
                inversions += 1
            elif delta > 1:
                source_skips.append(delta - 1)
            if previous["source_pts"] != "" and current["source_pts"] != "":
                pts_deltas.append(current["source_pts"] - previous["source_pts"])
    physical_interval_values = [current["compositor_presented_ns"] -
                                previous["compositor_presented_ns"]
                                for previous, current in zip(comparable_presented,
                                                             comparable_presented[1:])]
    for previous, current in zip(comparable_presented, comparable_presented[1:]):
        if previous["compositor_sequence"] != "" and current["compositor_sequence"] != "":
            seq_delta = (current["compositor_sequence"] - previous["compositor_sequence"])
            if seq_delta < 0:
                seq_delta &= (1 << 64) - 1
            refresh_counts.append(seq_delta)
    phase_pairs = [(row["projected_pts_mono_ns"], row["physical_presentation_phase_ns"])
                   for row in comparable_presented if row["projected_pts_mono_ns"] != "" and
                   row["physical_presentation_phase_ns"] != ""]
    phase_drift_ppm = ""
    if len(phase_pairs) > 1:
        mean_x = statistics.fmean(x for x, _ in phase_pairs)
        mean_y = statistics.fmean(y for _, y in phase_pairs)
        denominator = sum((x - mean_x) ** 2 for x, _ in phase_pairs)
        if denominator:
            phase_drift_ppm = (sum((x - mean_x) * (y - mean_y)
                                   for x, y in phase_pairs) / denominator) * 1e6
    spacing_counts = defaultdict(int)
    for count in refresh_counts:
        spacing_counts[str(count)] += 1
    summary = {"native_attempt_count": len(rows),
               "native_attempts_with_feedback": sum(row["feedback_result"] != "NO_FEEDBACK"
                                                     for row in rows),
               "presented_feedback_count": len(presented),
               "discarded_feedback_count": sum(row["feedback_result"] == "DISCARDED"
                                               for row in rows),
               "feedback_without_exact_native_attempt": len(set(feedback) - set(attempts)),
               "duplicate_feedback_ids": duplicate_feedback_ids,
               "native_attempt_without_feedback": len(set(attempts) - set(feedback)),
               "clock_comparable_presented": sum(row["clock_comparable"] for row in presented),
               "presentation_phase_ns": _percentiles(phases),
               "absolute_presentation_phase_ns": _percentiles(absolute_phases),
               "callback_delivery_delay_ns": _percentiles(callback_delays),
               "presentation_interval_ns": _percentiles(physical_interval_values),
               "compositor_refresh_interval_ns": _percentiles(refresh_intervals),
               "source_pts_delta_clock_units": _percentiles(pts_deltas),
               "refresh_count_spacing": _percentiles(refresh_counts),
               "refresh_count_spacing_histogram": dict(sorted(spacing_counts.items())),
               "expected_2_or_3_refresh_spacing_count": spacing_counts.get("2", 0) +
                   spacing_counts.get("3", 0),
               "two_or_three_refresh_spacing_fraction": (
                   (spacing_counts.get("2", 0) + spacing_counts.get("3", 0)) /
                   len(refresh_counts) if refresh_counts else ""),
               "source_order_clock_comparable": source_order_qualified,
               "source_skipped_count": sum(source_skips) if source_order_qualified else "",
               "source_order_inversions": inversions if source_order_qualified else "",
               "duplicate_consecutive_sources": duplicates if source_order_qualified else "",
               "physical_phase_unavailable_reason":
                   "presentation and recorder clock IDs differ or exact timestamps are absent"}
    summary["physical_phase_drift_ppm"] = phase_drift_ppm
    summary["selection_window_mono_ns"] = {"start_inclusive": start_ns,
                                           "end_exclusive": end_ns}
    return rows, summary


def build_native_present_attempts(events):
    """Join exact source/feedback attempts to the Vulkan WSI image operation."""
    callbacks = {}
    feedback = {}
    acquires = {}
    present_releases = {}
    acquired_releases = {}
    low_level = []
    for event in events:
        facts = event["facts"]
        if event["component"] == 6 and event["reason"] == 112 and len(facts) >= 12:
            low_level.append(event)
        elif (event["component"] == 6 and event["reason"] == 101 and
              event["event"] in (1, 6) and len(facts) >= 12):
            acquires[(facts[0], facts[1], facts[2], facts[3])] = event
        elif (event["component"] == 6 and event["reason"] in (102, 103, 104, 105) and
              len(facts) >= 8):
            present_releases[(facts[0], facts[1], facts[2], facts[3])] = event
        elif event["component"] == 6 and event["reason"] == 106 and len(facts) >= 9:
            acquired_releases[(facts[3], facts[0], facts[2], facts[1])] = event
        elif event["component"] == 16 and event["reason"] == 243 and len(facts) >= 10:
            key = (*facts[:5],)
            callbacks.setdefault(key, []).append(event)
        elif (event["component"] == 6 and event["reason"] == 0 and
              event["event"] in (4, 5) and facts and facts[0]):
            if len(facts) >= 10 and facts[9] == 1:
                feedback[facts[0]] = event

    rows = []
    for event in low_level:
        f = event["facts"]
        feedback_id = f[5]
        matched = feedback.get(feedback_id)
        acquire = acquires.get((f[7], f[8], f[9], f[10]))
        release = present_releases.get((f[7], f[8], f[10], f[6]))
        acquired_release = acquired_releases.get((f[7], f[8], f[9], f[10]))
        callback_candidates = callbacks.get(tuple(f[:5]), [])
        callback = max((candidate for candidate in callback_candidates
                        if candidate["mono_ns"] <= event["mono_ns"]),
                       key=lambda candidate: candidate["mono_ns"], default=None)
        feedback_facts = matched["facts"] if matched else []
        outcome = ("PRESENTED" if matched and matched["result"] == 0 else
                   "DISCARDED" if matched and matched["result"] == 1 else
                   "NO_FEEDBACK")
        rows.append({
            "event_seq": event["seq"], "native_attempt_mono_ns": event["mono_ns"],
            "submit_outcome": EVENTS.get(event["event"], "UNKNOWN"),
            "vk_result_u32": f[11] & 0xffffffff,
            "source_epoch": f[0], "source_sequence": f[1], "timeline_generation": f[2],
            "ticket_authority_generation": f[3], "ticket_identity": f[4],
            "feedback_id": feedback_id, "vulkan_present_serial": f[6],
            "surface_generation": f[7], "swapchain_generation": f[8],
            "image_index": f[9], "image_generation": f[10],
            "acquire_fence_used": bool((f[11] >> 32) & 1),
            "acquire_semaphore_used": bool((f[11] >> 33) & 1),
            "present_release_fence_required": bool((f[11] >> 34) & 1),
            "acquire_event_seq": acquire["seq"] if acquire else "",
            "acquire_vk_result": acquire["result"] if acquire else "",
            "acquire_sync_identity": acquire["facts"][10] if acquire else "",
            "present_release_event_seq": release["seq"] if release else "",
            "present_release_reason": release["reason"] if release else "",
            "present_release_vk_result": release["result"] if release else "",
            "acquired_image_release_event_seq": acquired_release["seq"]
            if acquired_release else "",
            "acquired_image_release_result": acquired_release["result"]
            if acquired_release else "",
            "surface_commit_identity": "NOT_EXPOSED_BY_VULKAN_WSI",
            "feedback_outcome": outcome,
            "feedback_callback_arrival_ns": feedback_facts[2] if len(feedback_facts) > 2 else "",
            "feedback_event_seq": matched["seq"] if matched else "",
            "frame_callback_wait_event_seq": callback["seq"] if callback else "",
            "frame_callback_wait_ns": callback["facts"][7] if callback else "",
            "frame_callback_object_id": "NOT_EXPOSED",
        })

    by_surface = {}
    for row in rows:
        by_surface.setdefault(row["surface_generation"], []).append(row)
    for surface_rows in by_surface.values():
        surface_rows.sort(key=lambda row: row["native_attempt_mono_ns"])
        for index, row in enumerate(surface_rows):
            feedback_ns = row["feedback_callback_arrival_ns"]
            row["later_attempt_before_feedback"] = (
                any(later["native_attempt_mono_ns"] < feedback_ns
                    for later in surface_rows[index + 1:]) if feedback_ns != "" else "")
    return rows


def build_gui_semantic_presentation(events, navigation_rows, target_rows, native_attempt_rows,
                                   input_rows):
    """Join navigation mutations to GUI snapshot/output/native feedback identities.

    Output provenance is intentionally joined only by immutable target/content identity and
    the publication's exact output identity. Historical traces without the new output-link
    events remain explicitly unjoined; this function never falls back to timestamp proximity.
    """
    content_by_mutation = defaultdict(list)
    publications_by_mutation = defaultdict(list)
    native_by_output = defaultdict(list)
    for event in events:
        facts = event["facts"]
        if event["component"] == 21 and event["reason"] == 25 and facts[9]:
            content_by_mutation[facts[9]].append(event)
        elif event["component"] == 22 and event["reason"] in (101, 102):
            # Publication event: output token/generation + exact output target, GUI target,
            # content generation, and semantic mutation. SDR's output token is the exact
            # completion token because that publication type has no separate generation.
            publications_by_mutation[facts[11]].append(event) if facts[11] else None
        elif event["component"] == 22 and event["reason"] in (103, 104):
            # Native link: publication identity/output target, feedback ID, GUI target/content.
            key = (event["reason"], tuple(facts[:6]), tuple(facts[7:12]))
            native_by_output[key].append(event)

    target_by_mutation = defaultdict(list)
    for row in target_rows:
        mutation = int(row["mutation_identity"] or 0)
        if mutation:
            target_by_mutation[mutation].append(row)
    target_by_content = defaultdict(list)
    for row in target_rows:
        if row["content_generation"] and row["target_identity"]:
            target_by_content[(row["target_identity"], str(row["content_generation"]))].append(row)
    native_feedback = defaultdict(list)
    for row in native_attempt_rows:
        if row.get("feedback_id"):
            native_feedback[int(row["feedback_id"])].append(row)

    events_by_seq = {event["seq"]: event for event in events}
    inputs_by_mutation = defaultdict(list)
    for input_row in input_rows:
        for mutation_id in str(input_row.get("navigation_mutation_ids", "")).split(";"):
            if mutation_id.isdigit() and int(mutation_id):
                inputs_by_mutation[int(mutation_id)].append(input_row)

    def elapsed_ms(start_ns, end_ns):
        if start_ns in (None, "") or end_ns in (None, ""):
            return ""
        try:
            delta = int(end_ns) - int(start_ns)
        except (TypeError, ValueError):
            return ""
        return f"{delta / 1_000_000:.6f}" if delta >= 0 else ""

    rows = []
    for mutation in navigation_rows:
        mutation_id = int(mutation["mutation_identity"] or 0)
        input_id = int(mutation["input_identity"] or 0)
        if not mutation_id or not mutation["selection_changed"]:
            continue
        content = content_by_mutation.get(mutation_id, [])
        target = target_by_mutation.get(mutation_id, [])
        publications = publications_by_mutation.get(mutation_id, [])
        content_event = content[0] if len(content) == 1 else None
        target_row = target[0] if len(target) == 1 else None
        # One immutable GUI snapshot can legitimately back multiple later output frames.
        # Treat those as repeated uses, not an identity collision. Each publication is joined
        # independently to its native-attempt event by the exact output and GUI identity.
        matching_publications = []
        mismatched_publication_identity = False
        if content_event:
            cf = content_event["facts"]
            gui_identity = (cf[3], cf[4], cf[10], cf[5], cf[7])
            for candidate in publications:
                pf = candidate["facts"]
                if len(pf) < 12:
                    continue
                publication_gui_identity = tuple(pf[6:11])
                # The component-22 publication layout ends in content generation then
                # mutation ID; the native-attempt layout omits mutation ID. Compare the
                # authoritative fields, not the event's sequence or timestamp.
                if publication_gui_identity == gui_identity:
                    matching_publications.append(candidate)
                elif candidate["facts"][11] == mutation_id:
                    mismatched_publication_identity = True
        native_by_publication = []
        for candidate in matching_publications:
            pf = candidate["facts"]
            route = 103 if candidate["reason"] == 101 else 104
            key = (route, tuple(pf[:6]), tuple(pf[6:11]))
            attempts = native_by_output.get(key, [])
            native_by_publication.append((candidate, attempts))
        # Prefer a native-submitted exact publication when one exists; otherwise preserve
        # the earliest exact publication as the furthest proven stage.
        native_candidates = [(p, attempts[0]) for p, attempts in native_by_publication
                             if len(attempts) == 1]
        publication, native_event = (native_candidates[0] if native_candidates else
                                     (native_by_publication[0][0], None)
                                     if native_by_publication else (None, None))
        duplicate_native_attempt = any(len(attempts) > 1
                                       for _, attempts in native_by_publication)
        feedback_id = native_event["facts"][6] if native_event else 0
        feedback_rows = native_feedback.get(feedback_id, []) if feedback_id else []
        feedback = feedback_rows[0] if len(feedback_rows) == 1 else None

        duplicate_publication_identity = len({tuple(p["facts"][:6]) for p in matching_publications}) < len(
            matching_publications)
        if (len(content) > 1 or len(target) > 1 or duplicate_publication_identity or
                duplicate_native_attempt):
            classification = "AMBIGUOUS_IDENTITY"
        elif not content:
            classification = "MISSING_IDENTITY_FIELDS"
        elif content_event and not content_event["facts"][9]:
            # The target and its content generation may be exact, but an old recording
            # cannot prove which semantic mutation that snapshot contains.
            classification = "MISSING_IDENTITY_FIELDS"
        elif not target and not matching_publications:
            classification = "EXACT_GUI_COMPLETED_NOT_COMPOSED"
        elif mismatched_publication_identity:
            classification = "EXACT_IDENTITY_MISMATCH"
        elif not matching_publications:
            classification = ("EXACT_COMPOSITION_COMPLETE_NOT_PUBLISHED"
                              if target_row and target_row["composition_join"] ==
                              "EXACT_GUI_TARGET_CONTENT" else
                              "EXACT_GUI_COMPLETED_NOT_COMPOSED")
        elif not native_event:
            classification = "EXACT_OUTPUT_PUBLISHED_NOT_SUBMITTED"
        elif (not target_row or target_row["composition_join"] !=
              "EXACT_GUI_TARGET_CONTENT"):
            classification = "EXACT_OUTPUT_NATIVE_SUBMITTED_COMPOSITION_EVENT_UNRECORDED"
        elif not feedback:
            classification = ("EXACT_NATIVE_SUBMITTED_FEEDBACK_ID_UNAVAILABLE"
                              if feedback_id == 0 else
                              "EXACT_NATIVE_SUBMITTED_FEEDBACK_PENDING")
        elif feedback["feedback_outcome"] == "PRESENTED":
            classification = "EXACT_PRESENTED"
        elif feedback["feedback_outcome"] == "DISCARDED":
            classification = "EXACT_DISCARDED"
        else:
            classification = "EXACT_NATIVE_SUBMITTED_FEEDBACK_PENDING"

        input_candidates = inputs_by_mutation.get(mutation_id, [])
        input_row = input_candidates[0] if len(input_candidates) == 1 else None
        submission_event = events_by_seq.get(int(target_row["submission_seq"])) \
            if target_row and target_row["submission_seq"] else None
        completion_event = events_by_seq.get(int(target_row["completion_seq"])) \
            if target_row and target_row["completion_seq"] else None
        composition_event = events_by_seq.get(int(target_row["composition_seq"])) \
            if target_row and target_row["composition_seq"] else None
        publication_event = publication
        native_time = native_event["mono_ns"] if native_event else ""
        feedback_time = feedback["feedback_callback_arrival_ns"] if feedback else ""
        freshness = "NO_NATIVE_ATTEMPT"
        if native_event:
            nf = native_event["facts"]
            native_gui_key = (nf[7], nf[8], nf[9], nf[10])
            newer_content = [event for event in events
                             if event["component"] == 21 and event["reason"] == 25 and
                             len(event["facts"]) >= 11 and
                             (event["facts"][3], event["facts"][4], event["facts"][10],
                              event["facts"][5]) == native_gui_key and
                             event["facts"][7] > nf[11] and event["seq"] < native_event["seq"]]
            if not newer_content:
                freshness = "NO_NEWER_GUI_CONTENT_RECORDED_BEFORE_NATIVE"
            else:
                newer_keys = {(event["facts"][3], event["facts"][4], event["facts"][10],
                               event["facts"][5], event["facts"][7]) for event in newer_content}
                newer_outputs = [event for event in events
                                 if event["component"] == 22 and event["reason"] in (101, 102) and
                                 len(event["facts"]) >= 11 and
                                 (event["facts"][6], event["facts"][7], event["facts"][8],
                                  event["facts"][9], event["facts"][10]) in newer_keys and
                                 event["seq"] < native_event["seq"]]
                freshness = ("NEWER_GUI_OUTPUT_PUBLISHED_BEFORE_NATIVE_ELIGIBILITY_UNPROVEN"
                             if newer_outputs else
                             "NEWER_GUI_CONTENT_MATERIALIZED_NOT_OUTPUT_READY")
        rows.append({
            "mutation_identity": mutation_id, "input_identity": input_id,
            "application_iteration": mutation["application_iteration"],
            "mutation_seq": mutation["seq"], "mutation_mono_ns": mutation["mono_ns"],
            "selected_before": mutation["selected_before"],
            "selected_after": mutation["selected_after"],
            "classification": classification,
            "coalesced_into_mutation_identity": "",
            "coalescing_snapshot_seq": "",
            "gui_content_generation": content_event["facts"][7] if content_event else "",
            "gui_target_identity": (f"{content_event['facts'][3]}:{content_event['facts'][4]}:"
                                    f"{content_event['facts'][10]}:{content_event['facts'][5]}"
                                    if content_event else ""),
            "gui_target_submit_seq": target_row["submission_seq"] if target_row else "",
            "gui_target_complete_seq": target_row["completion_seq"] if target_row else "",
            "composition_seq": target_row["composition_seq"] if target_row else "",
            "output_publication_seq": publication["seq"] if publication else "",
            "output_publication_count": len(matching_publications),
            "output_publication_seqs": ";".join(str(item["seq"])
                                                 for item in matching_publications),
            "gui_target_completion_join": (target_row["completion_join"]
                                            if target_row else "NOT_RECORDED"),
            "output_target_identity": (":".join(str(v) for v in publication["facts"][1:6])
                                       if publication else ""),
            "native_attempt_seq": native_event["seq"] if native_event else "",
            "native_attempt_count": sum(len(attempts)
                                         for _, attempts in native_by_publication),
            "native_attempt_seqs": ";".join(str(item["seq"])
                                              for _, attempts in native_by_publication
                                              for item in attempts),
            "feedback_id": feedback_id or "",
            "feedback_outcome": feedback["feedback_outcome"] if feedback else "",
            "feedback_event_seq": feedback["feedback_event_seq"] if feedback else "",
            "freshness_at_native_issue": freshness,
            "arrival_to_delivery_ms": elapsed_ms(input_row.get("input_arrival_ns"),
                                                   input_row.get("wayland_delivery_ns"))
                if input_row else "",
            "delivery_to_mutation_ms": elapsed_ms(input_row.get("wayland_delivery_ns"),
                                                    mutation["mono_ns"])
                if input_row else "",
            "mutation_to_gui_submit_ms": elapsed_ms(mutation["mono_ns"],
                                                      submission_event["mono_ns"])
                if submission_event else "",
            "gui_submit_to_completion_observation_ms": elapsed_ms(
                submission_event["mono_ns"], completion_event["mono_ns"])
                if submission_event and completion_event else "",
            "gui_completion_to_composition_ms": elapsed_ms(
                completion_event["mono_ns"], composition_event["mono_ns"])
                if completion_event and composition_event else "",
            "composition_to_publication_ms": elapsed_ms(
                composition_event["mono_ns"], publication_event["mono_ns"])
                if composition_event and publication_event else "",
            "publication_to_native_ms": elapsed_ms(publication_event["mono_ns"], native_time)
                if publication_event and native_time != "" else "",
            "native_to_feedback_ms": elapsed_ms(native_time, feedback_time)
                if native_time != "" and feedback_time != "" else "",
            "mutation_to_feedback_ms": elapsed_ms(mutation["mono_ns"], feedback_time)
                if feedback_time != "" else "",
            "arrival_to_feedback_ms": elapsed_ms(
                input_row.get("input_arrival_ns"), feedback_time)
                if input_row and feedback_time != "" else "",
            "mutation_to_presented_ms": elapsed_ms(mutation["mono_ns"], feedback_time)
                if feedback_time != "" and feedback["feedback_outcome"] == "PRESENTED" else "",
            "arrival_to_presented_ms": elapsed_ms(input_row.get("input_arrival_ns"), feedback_time)
                if input_row and feedback_time != "" and
                   feedback["feedback_outcome"] == "PRESENTED" else "",
            "latency_evidence": ("EXACT_IDENTITY_JOIN;TARGET_COMPLETION_IS_HOST_OBSERVATION"
                                 if target_row and completion_event else
                                 "STAGES_NOT_RECORDED_OR_SEMANTIC_LINK_ABSENT"),
            "semantic_join_quality": (
                "EXACT_MUTATION_AND_GUI_CONTENT" if content_event and matching_publications else
                "EXACT_MUTATION_CONTENT_ONLY" if content_event else
                "MUTATION_NOT_LINKED_TO_CONTENT_SNAPSHOT"),
        })
    return rows


def summarize_gui_semantic_presentation(rows):
    latency_fields = (
        "arrival_to_delivery_ms", "delivery_to_mutation_ms", "mutation_to_gui_submit_ms",
        "gui_submit_to_completion_observation_ms", "gui_completion_to_composition_ms",
        "composition_to_publication_ms", "publication_to_native_ms", "native_to_feedback_ms",
        "mutation_to_feedback_ms", "arrival_to_feedback_ms", "mutation_to_presented_ms",
        "arrival_to_presented_ms")
    stages = {}
    for field in latency_fields:
        values = sorted(float(row[field]) for row in rows if row[field] not in (None, ""))
        if not values:
            stages[field] = {"qualified_samples": 0, "p50_ms": "", "p90_ms": "", "max_ms": ""}
            continue
        stages[field] = {
            "qualified_samples": len(values),
            "p50_ms": values[max(0, math.ceil(0.50 * len(values)) - 1)],
            "p90_ms": values[max(0, math.ceil(0.90 * len(values)) - 1)],
            "max_ms": values[-1],
        }
    return {"mutation_rows": len(rows), "latency_stages": stages,
            "freshness_classifications": dict(sorted(
                (label, sum(row["freshness_at_native_issue"] == label for row in rows))
                for label in {row["freshness_at_native_issue"] for row in rows}))}


def build_owner_wait_observations(events, trace_complete):
    """Join exact signal generations and scheduler snapshots without inventing wake causes."""
    entries = {}
    wakes = []
    scheduler = defaultdict(list)
    scheduler_context = defaultdict(list)
    callback_requests = {}
    callback_done = defaultdict(list)
    callback_cancels = defaultdict(list)
    for event in events:
        f = event["facts"]
        if event["component"] == 21 and event["reason"] == 39:
            if event["event"] == 13:
                entries[(f[0], f[3])] = event
        elif event["component"] == 21 and event["reason"] == 40:
            wakes.append(event)
        elif event["component"] == 1 and event["reason"] == 300 and f[0]:
            scheduler[f[0]].append(event)
        elif event["component"] == 1 and event["reason"] == 302 and f[0]:
            scheduler_context[f[0]].append(event)
        elif event["component"] == 6 and event["reason"] == 115 and event["event"] == 1:
            callback_requests[f[0]] = event
        elif event["component"] == 6 and event["reason"] == 114 and event["event"] in (4, 5):
            callback_done[f[0]].append(event)
        elif event["component"] == 6 and event["reason"] == 116 and event["event"] == 10:
            callback_cancels[f[0]].append(event)
    rows = []
    completed = set()
    for event in events:
        if event["component"] != 21 or event["reason"] != 39 or event["event"] != 14:
            continue
        f = event["facts"]
        key = (f[0], f[3])
        entry = entries.get(key)
        if entry is None or entry["mono_ns"] > event["mono_ns"]:
            entry = None
        completed.add(key)
        signal_identity = entry["facts"][7] if entry and len(entry["facts"]) > 7 else 0
        callback_identity = entry["facts"][8] if entry and len(entry["facts"]) > 8 else 0
        return_signal_identity = f[8] if len(f) > 8 else 0
        return_callback_identity = f[10] if len(f) > 10 else 0
        closed = bool(f[9]) if len(f) > 9 else None
        exact_signal = bool(signal_identity and return_signal_identity == signal_identity)
        causes = [wake for wake in wakes
                  if exact_signal and len(wake["facts"]) > 4 and
                  wake["facts"][4] == signal_identity and
                  f[1] < wake["facts"][1] <= f[2] and
                  wake["facts"][3] <= f[4]]
        callback_notification_ids = sorted({wake["facts"][2] for wake in causes
                                            if wake["result"] in (5, 6) and wake["facts"][2]})
        callback_request_row = callback_requests.get(callback_identity) if callback_identity else None
        callback_done_rows = callback_done.get(callback_identity, []) if callback_identity else []
        callback_cancel_rows = callback_cancels.get(callback_identity, []) if callback_identity else []
        callback_terminal = sorted(callback_done_rows + callback_cancel_rows,
                                   key=lambda row: row["mono_ns"])
        if not callback_identity:
            callback_join = "CALLBACK_ID_UNAVAILABLE"
        elif callback_identity != return_callback_identity:
            callback_join = "CALLBACK_ID_MISMATCH_AT_RETURN"
        elif callback_request_row is None:
            callback_join = "EXACT_ID_NO_REQUEST_EVENT"
        elif callback_terminal:
            callback_join = "EXACT_REQUEST_AND_TERMINAL_EVENT"
        else:
            callback_join = "EXACT_REQUEST_WITHOUT_TERMINAL_IN_CAPTURE"
        callback_notification_ids = sorted(set(callback_notification_ids) |
                                            ({callback_identity} if callback_identity else set()))
        callback_request_rows = [callback_requests.get(identity)
                                 for identity in callback_notification_ids]
        callback_done_rows = [done for identity in callback_notification_ids
                              for done in callback_done.get(identity, [])]
        callback_cancel_rows = [cancel for identity in callback_notification_ids
                                for cancel in callback_cancels.get(identity, [])]
        if not entry:
            wake_classification = "MISSING_WAIT_ENTRY"
        elif bool(f[6]) and closed is True:
            wake_classification = "STOP_AND_SIGNAL_CLOSED"
        elif bool(f[6]):
            wake_classification = "STOP_OBSERVED"
        elif closed is True:
            wake_classification = "SIGNAL_CLOSED_AT_RETURN"
        elif not bool(f[5]):
            wake_classification = "TIMEOUT" if closed is False else "UNKNOWN_RETURN_CAUSE"
        elif not exact_signal:
            wake_classification = "SIGNAL_IDENTITY_MISSING_OR_MISMATCHED"
        elif not causes:
            wake_classification = "NOTIFIED_WITHOUT_MATCHING_EVENT"
        elif len(causes) == 1:
            wake_classification = "MATCHING_NOTIFICATION"
        else:
            wake_classification = "MULTIPLE_POSSIBLE_NOTIFIERS"

        decisions = [decision for decision in scheduler.get(f[0], [])
                     if entry and decision["mono_ns"] <= entry["mono_ns"]]
        decision = decisions[-1] if decisions else None
        decision_facts = decision["facts"] if decision else []
        context_candidates = [context for context in scheduler_context.get(f[0], [])
                              if decision and context["facts"][1:6] == decision_facts[1:6] and
                              context["mono_ns"] <= decision["mono_ns"]]
        context = context_candidates[-1] if context_candidates else None
        decision_names = {0: "WAIT", 1: "PRESENT", 2: "SKIP", 3: "HOLD_CURRENT",
                          4: "REJECT_STALE", 5: "REQUEST_BUFFER", 6: "BLOCKED_RESOURCE",
                          7: "INVALID_INPUT"}
        scheduler_decision = decision_names.get(decision["result"], "UNKNOWN") if decision else "UNKNOWN"
        scheduler_snapshot_readiness = (
            "KNOWN_READY_AT_SCHEDULER_SNAPSHOT" if decision and decision["result"] == 1 else
            "KNOWN_NOT_READY_AT_SCHEDULER_SNAPSHOT" if decision and decision["result"] == 0 else
            f"EXACT_DECISION_{scheduler_decision}_AT_SNAPSHOT" if decision else "UNKNOWN")
        raw_wake_classification = wake_classification
        if not trace_complete:
            wake_classification = "TRACE_INCOMPLETE_CAUSE_NOT_QUALIFIED"
        if not trace_complete:
            scheduler_snapshot_readiness = "TRACE_INCOMPLETE_CAUSE_NOT_QUALIFIED"
        rows.append({
            "iteration": f[0], "entry_ns": entry["facts"][3] if entry else "",
            "return_ns": f[4], "duration_ns": f[4] - f[3] if f[4] >= f[3] else "",
            "entry_generation": f[1], "return_generation": f[2], "timeout_ns": f[7],
            "notified": f[5], "stopped_at_return": f[6], "signal_closed_at_return": closed,
            "signal_instance_identity": signal_identity or "",
            "return_signal_instance_identity": return_signal_identity or "",
            "matching_notification_count": len(causes),
            "wake_sources": ",".join(str(w["result"]) for w in causes),
            "wake_attribution": wake_classification,
            "wake_candidate_classification": raw_wake_classification,
            "callback_notification_ids": ",".join(map(str, callback_notification_ids)),
            "pending_callback_identity": callback_identity or "",
            "return_callback_identity": return_callback_identity or "",
            "callback_request_event_seqs": ",".join(
                str(row["seq"]) for row in callback_request_rows if row),
            "callback_done_event_seqs": ",".join(str(row["seq"]) for row in callback_done_rows),
            "callback_cancel_event_seqs": ",".join(str(row["seq"]) for row in callback_cancel_rows),
            "callback_lifecycle_join": (
                callback_join),
            "frame_callback_pending_at_entry": entry["facts"][4] if entry else "",
            "scheduler_source": ":".join(map(str, decision_facts[1:4])) if decision else "",
            "scheduler_slot": ":".join(map(str, decision_facts[4:6])) if decision else "",
            "scheduler_pts": struct.unpack("<d", struct.pack("<Q", decision_facts[6]))[0]
                if decision else "",
            "scheduler_media_time": struct.unpack("<d", struct.pack("<Q", decision_facts[7]))[0]
                if decision else "",
            "scheduler_speed": struct.unpack("<d", struct.pack("<Q", decision_facts[9]))[0]
                if decision else "",
            "scheduler_playback_state_generation": decision_facts[10] if decision else "",
            "scheduler_lifecycle": (context["result"] & 0xff) if context else "",
            "scheduler_lifecycle_generation": context["facts"][7] if context else "",
            "scheduler_result": scheduler_decision,
            "scheduler_reason": decision_facts[11] if decision else "",
            "scheduler_snapshot_readiness": scheduler_snapshot_readiness,
            "readiness_during_wait": "UNKNOWN_NOT_RESAMPLED",
            "scheduler_decision_count_for_iteration": len(decisions),
            "evidence": ("COMPLETE_BOUNDARIES" if trace_complete and entry else
                         "INCOMPLETE_OR_MISSING_ENTRY")})
    for key, entry in entries.items():
        if key not in completed:
            rows.append({"iteration": key[0], "entry_ns": entry["facts"][3],
                         "evidence": "MISSING_RETURN",
                         "readiness_during_wait": "UNKNOWN_NOT_RESAMPLED",
                         "wake_attribution": "MISSING_WAIT_RETURN"})
    return rows


BUFFER_WAIT_RESULTS = {
    0: "AVAILABLE", 1: "ALREADY_SATISFIED", 2: "TIMEOUT", 3: "INTERRUPTED",
    4: "STOPPED", 5: "ADMISSION_CLOSED",
}
BUFFER_WAIT_BRANCHES = {
    1: "IMMEDIATE_RESERVATION", 2: "RESERVATION_AFTER_CAPACITY_WAIT",
    3: "TIMEOUT", 4: "INTERRUPTED", 5: "STOPPED", 6: "ADMISSION_CLOSED",
    7: "PAUSED_OUTPUT_ALREADY_SATISFIED", 8: "RESERVATION_FAILED_AFTER_CAPACITY",
}


def build_producer_capacity_waits(events, trace_complete):
    """Pair RenderManager's exact reason-301 attempt spans and capacity observations."""
    begins = defaultdict(list)
    states = defaultdict(list)
    ends = defaultdict(list)
    for event in events:
        if event.get("component") != 1 or event.get("reason") != 301:
            continue
        facts = event.get("facts", [])
        if len(facts) < 12 or not facts[0]:
            continue
        if event["event"] == 13:
            begins[facts[0]].append(event)
        elif event["event"] == 12:
            states[facts[0]].append(event)
        elif event["event"] == 14:
            ends[facts[0]].append(event)

    rows = []
    for attempt_id in sorted(set(begins) | set(ends)):
        begin_events = begins.get(attempt_id, [])
        end_events = ends.get(attempt_id, [])
        def event_key(event):
            return (event.get("seq"), event.get("mono_ns"), event.get("event"),
                    event.get("result"), tuple(event.get("facts", [])))
        unique_begins = {event_key(event): event for event in begin_events}
        unique_ends = {event_key(event): event for event in end_events}
        begin_conflict = len(unique_begins) > 1
        end_conflict = len(unique_ends) > 1
        begin = next(iter(unique_begins.values()), None)
        end = next(iter(unique_ends.values()), None)
        state_candidates = [state for state in states.get(attempt_id, [])
                            if begin and state["mono_ns"] >= begin["mono_ns"] and
                            (not end or state["mono_ns"] <= end["mono_ns"])]
        state = state_candidates[0] if state_candidates else None
        bf = begin["facts"] if begin else []
        ef = end["facts"] if end else []
        sf = state["facts"] if state else []
        identity_matches = bool(begin and end and bf[0] == ef[0] and bf[1:4] == ef[1:4])
        result = ("DUPLICATE_CONFLICT" if begin_conflict or end_conflict else
                  BUFFER_WAIT_RESULTS.get(end["result"], f"UNKNOWN_RESULT_{end['result']}")) \
            if end else "MISSING_EXIT"
        branch = BUFFER_WAIT_BRANCHES.get(ef[11], f"UNKNOWN_BRANCH_{ef[11]}") \
            if len(ef) > 11 else "UNKNOWN"
        capacity_state = (
            "AVAILABLE_NOW" if len(sf) > 8 and sf[8] else
            "NO_FREE_RENDER_SLOT" if len(sf) > 5 and not sf[5] else
            "BACKEND_CAPACITY_BLOCKED" if len(sf) > 7 and sf[7] else
            "UNKNOWN_OR_NOT_SAMPLED")
        evidence = ("DUPLICATE_IDENTITY_CONFLICT" if begin_conflict or end_conflict else
                    "MISSING_ENTRY" if not begin else
                    "MISSING_EXIT" if not end else
                    "IDENTITY_MISMATCH" if not identity_matches else
                    "COMPLETE_EXACT_ATTEMPT" if trace_complete and len(ef) > 11 and
                    ef[11] in BUFFER_WAIT_BRANCHES else "TRACE_INCOMPLETE")
        rows.append({
            "attempt_identity": attempt_id,
            "source": ":".join(map(str, bf[1:4])) if begin else ":".join(map(str, ef[1:4])),
            "request_type": bf[4] if begin else "", "timeout_ms": bf[5] if begin else "",
            "application_iteration": bf[6] if begin else "",
            "entry_ns": begin["mono_ns"] if begin else "",
            "exit_ns": end["mono_ns"] if end else "",
            "duration_ns": end["mono_ns"] - begin["mono_ns"] if begin and end else "",
            "result": result, "branch": branch, "capacity_at_first_check": capacity_state,
            "free_slots_at_entry": bf[7] if begin else "",
            "retiring_slots_at_entry": bf[8] if begin else "",
            "queued_at_entry": bf[9] if begin else "",
            "admission_open_at_entry": (bf[11] & 0xff) if begin else "",
            "free_slots_at_capacity_check": sf[1] if state else "",
            "retiring_slots_at_capacity_check": sf[2] if state else "",
            "backend_capacity_checked": sf[6] if state else "",
            "backend_capacity_blocked": sf[7] if state else "",
            "reservation_slot": ef[5] if end and ef[5] != (1 << 64) - 1 else "",
            "reservation_generation": ef[6] if end else "",
            "identity_match": identity_matches,
            "schema_version": (bf[11] >> 8) if begin else "",
            "duplicate_begin_count": len(begin_events),
            "duplicate_exit_count": len(end_events), "evidence": evidence})
    return rows


def build_render_manager_owner_iterations(events):
    """Expose each recorded FrameMove duration with exact CURRENT/queued identities."""
    decisions = {}
    for event in events:
        if event["component"] == 1 and event["event"] == 2 and event["reason"] == 10:
            f = event["facts"]
            if any(f[:3]):
                decisions.setdefault(tuple(f[:3]), []).append(event)
    types = {0: "WAIT", 1: "PRESENT", 2: "SKIP", 3: "HOLD_CURRENT",
             4: "REJECT_STALE", 5: "REQUEST_BUFFER", 6: "BLOCKED_RESOURCE",
             7: "INVALID_INPUT"}
    reasons = {0: "EARLY", 1: "DUE", 2: "LATE", 3: "SUPERSEDED", 4: "PAUSED",
               5: "FRAME_ADVANCE", 6: "RECOVERY_BOUNDARY", 7: "STALE_TIMELINE",
               8: "STARVATION", 9: "NO_LOGICAL_SLOT", 10: "PHYSICAL_RETIREMENT_PENDING",
               11: "RECONFIGURE", 12: "SHUTDOWN", 13: "REVERSE_PLAYBACK",
               14: "DISCONTINUITY", 15: "DRAINING", 16: "INVALID_QUEUE_ORDER",
               17: "INVALID_PLAYBACK_INTENT", 18: "NEAR_DUE", 19: "BACKEND_CAPACITY"}
    rows = []
    for event in events:
        if event["component"] != 1 or event["reason"] != 11 or event["event"] != 14:
            continue
        f = event["facts"]
        current = tuple(f[2:5])
        decision = next((candidate for candidate in reversed(decisions.get(current, []))
                         if candidate["mono_ns"] <= event["mono_ns"]), None)
        rows.append({
            "seq": event["seq"], "mono_ns": event["mono_ns"],
            "frame_move_count": f[0], "duration_ns": f[1],
            "current_source": ":".join(map(str, current)) if any(current) else "",
            "queued_count": f[5],
            "queued_front_source": ":".join(map(str, f[6:9])) if any(f[6:9]) else "",
            "queued_front_pts": _double_from_u64(f[9]) if f[9] else "",
            "present_step": f[10], "free_slot_count": f[11] & 0xffffffff,
            "retiring_slot_count": f[11] >> 32,
            "last_current_decision_seq": decision["seq"] if decision else "",
            "last_current_decision_type": (types.get(decision["result"], "UNKNOWN")
                                             if decision else ""),
            "last_current_decision_reason": (reasons.get(decision["facts"][11], "UNKNOWN")
                                               if decision else ""),
            "decision_pts": (_double_from_u64(decision["facts"][5]) if decision else ""),
            "decision_media_time": (_double_from_u64(decision["facts"][6]) if decision else ""),
            "decision_speed": (_double_from_u64(decision["facts"][7]) if decision else ""),
        })
    return rows


def build_wayland_frame_callback_timeline(events):
    """Join callback request, actual on_done wake and each existing wait by local trace ID."""
    requests = {}
    callbacks = defaultdict(list)
    waits = []
    native_presents = []
    presenter_decisions = []
    for event in events:
        if event["component"] != 6:
            continue
        facts = event["facts"]
        if event["reason"] == 115 and event["event"] == 1:
            requests[facts[0]] = event
        elif event["reason"] == 114 and event["event"] == 4:
            callbacks[facts[0]].append(event)
        elif event["reason"] == 113 and event["event"] in (4, 6):
            waits.append(event)
        elif event["reason"] == 100 and event["event"] == 3:
            native_presents.append(event)
        elif event["reason"] in (110, 111) and event["event"] in (3, 5, 6):
            presenter_decisions.append(event)

    rows = []
    for event in waits:
        f = event["facts"]
        generation = f[0]
        request = requests.get(generation)
        callback_candidates = callbacks.get(generation, [])
        callback = min(callback_candidates, key=lambda item: item["mono_ns"], default=None)
        request_ns = request["mono_ns"] if request else ""
        callback_ns = callback["mono_ns"] if callback else ""
        if request and callback:
            presents_between = sum(request["mono_ns"] < item["mono_ns"] < callback["mono_ns"]
                                   for item in native_presents)
            presenter_outcomes_between = sum(
                request["mono_ns"] < item["mono_ns"] < callback["mono_ns"]
                for item in presenter_decisions)
        else:
            presents_between = ""
            presenter_outcomes_between = ""
        rows.append({
            "wait_event_seq": event["seq"], "wait_mono_ns": event["mono_ns"],
            "callback_trace_generation": generation,
            "callback_request_event_seq": request["seq"] if request else "",
            "callback_request_mono_ns": request_ns,
            "wait_outcome": "SIGNALED" if f[2] else "TIMEOUT",
            "callback_present_before_wait": bool(f[1]),
            "callback_handle_after_wait_before_owner_reset": bool(f[3]),
            "wait_duration_ns": f[4], "wait_timeout_ns": f[5],
            "callback_done_event_seq": callback["seq"] if callback else "",
            "callback_done_mono_ns": callback_ns,
            "request_to_done_ns": callback_ns - request_ns
            if request_ns != "" and callback_ns != "" else "",
            "native_present_calls_between_request_and_done": presents_between,
            "presenter_decisions_between_request_and_done": presenter_outcomes_between,
            "commit_identity": "NOT_EXPOSED_BY_WAYLAND_VULKAN_WSI",
        })
    return rows


def build_wayland_callback_gate(events):
    """Expose the exact nonblocking callback decision at each Vulkan owner opportunity."""
    rows = []
    for event in events:
        if event["component"] != 6 or event["reason"] != 348:
            continue
        facts = event["facts"]
        rows.append({
            "seq": event["seq"], "mono_ns": event["mono_ns"],
            "present_opportunity_identity": facts[0],
            "completed_callback_generation": facts[1],
            "application_iteration": facts[2],
            "pending_callback_after_gate": bool(facts[3]),
            "presentation_permitted": bool(facts[4]),
            "gate_result": "READY" if event["event"] == 4 else "PENDING",
            "facts": ":".join(str(value) for value in facts),
        })
    return rows


def build_wayland_render_callback_gate(events):
    """Show the application-level render gate independently from native issue gating."""
    rows = []
    for event in events:
        if event["component"] != 6 or event["reason"] != 349:
            continue
        f = event["facts"]
        rows.append({
            "seq": event["seq"], "mono_ns": event["mono_ns"],
            "application_iteration": f[0],
            "completed_callback_generation": f[1],
            "current_callback_generation": f[2],
            "surface_generation": f[3],
            "callback_request_pending": bool(f[4]),
            "render_permitted": bool(f[5]),
            "gate_result": "READY" if event["event"] == 4 else "PENDING",
            "facts": ":".join(str(value) for value in f),
        })
    return rows


def build_wayland_callback_commit_liveness(events):
    """Exact callback-ID joins; protocol commit IDs remain unavailable from Vulkan WSI."""
    requests, waits, completions, retires, reuses = {}, defaultdict(list), defaultdict(list), defaultdict(list), defaultdict(list)
    pacing_entries, pacing_exits, presenter_decisions = defaultdict(list), defaultdict(list), defaultdict(list)
    commits, wsi_by_feedback, recipe_waits = [], defaultdict(list), []
    for event in events:
        f = event["facts"]
        if event["component"] == 6:
            if event["reason"] == 115 and event["event"] == 1:
                requests[f[0]] = event
            elif event["reason"] == 113 and event["event"] in (4, 6):
                waits[f[0]].append(event)
            elif event["reason"] == 114 and event["event"] in (4, 5):
                completions[f[0]].append(event)
            elif event["reason"] == 116 and event["event"] == 10:
                retires[f[0]].append(event)
            elif event["reason"] == 116 and event["event"] == 1 and event["result"] == 3:
                reuses[f[0]].append(event)
            elif event["reason"] == 121 and event["event"] == 1:
                pacing_entries[f[9]].append(event)
            elif event["reason"] == 121 and event["event"] == 4:
                pacing_exits[f[0]].append(event)
            elif event["reason"] == 117:
                presenter_decisions[f[10]].append(event)
            elif event["reason"] == 118:
                commits.append(event)
            elif event["reason"] == 112:
                wsi_by_feedback[f[5]].append(event)
        elif event["component"] == 12 and event["reason"] == 5:
            recipe_waits.append(event)

    rows = []
    for request_id, request in sorted(requests.items(), key=lambda item: item[1]["seq"]):
        start = request["mono_ns"]
        done = completions[request_id]
        end = min((item["mono_ns"] for item in done), default=None)
        owned_waits = waits[request_id]
        decisions = presenter_decisions[request_id]
        contexts = pacing_entries[request_id]
        feedback_ids = {item["facts"][9] for item in decisions if item["facts"][9]}
        wsi = [attempt for fid in feedback_ids for attempt in wsi_by_feedback[fid]]
        correlated_wsi_commits = [item for item in commits
                                  if item["event"] == 3 and item["result"] == 2 and
                                  item["facts"][4] in feedback_ids]
        timed_out_then_progressed = False
        for wait in owned_waits:
            if wait["facts"][2]:
                continue
            entry = next((item for item in contexts if item["seq"] < wait["seq"]), None)
            if entry is None:
                continue
            call_id = entry["facts"][0]
            exit_event = next((item for item in pacing_exits[call_id]
                               if item["seq"] > wait["seq"]), None)
            if exit_event and any(item["seq"] > exit_event["seq"] for item in decisions):
                timed_out_then_progressed = True
                break
        if timed_out_then_progressed:
            cycle = "TIMEOUT_ONLY_PROGRESS"
            cycle_note = "The matching owner pacing call returned after timeout and a candidate decision followed; this is call-level evidence, not proof no other event woke the application."
        elif done and wsi:
            cycle = "NO_CYCLE"
            cycle_note = "A correlated callback completion and native WSI attempt exist; no permanent cycle for this request."
        else:
            cycle = "INSUFFICIENT_EVIDENCE"
            cycle_note = "No exact callback-wait/deferred-commit dependency edge is exposed."
        recipe = [item for item in recipe_waits if start <= item["mono_ns"] and
                  (end is None or item["mono_ns"] <= end)]
        rows.append({
            "callback_request_id": request_id, "request_seq": request["seq"],
            "request_mono_ns": start, "surface_generation": request["facts"][1],
            "request_thread_hash": request["facts"][2],
            "first_wait_seq": min((item["seq"] for item in owned_waits), default=""),
            "wait_count": len(owned_waits),
            "timeout_count": sum(not bool(item["facts"][2]) for item in owned_waits),
            "signalled_wait_count": sum(bool(item["facts"][2]) for item in owned_waits),
            "total_wait_ns": sum(item["facts"][4] for item in owned_waits),
            "completion_seq": min((item["seq"] for item in done), default=""),
            "completion_mono_ns": end if end is not None else "",
            "completion_outcome": ("STALE" if done and done[0]["event"] == 5 else
                                   "COMPLETED" if done else "UNRESOLVED"),
            "request_reuse_count": len(reuses[request_id]),
            "retirement_count": len(retires[request_id]),
            "candidate_feedback_ids": ";".join(map(str, sorted(feedback_ids))),
            "candidate_defer_count": sum(item["event"] == 6 for item in decisions),
            "first_defer_reason": next((WAYLAND_PRESENTER_DECISIONS.get(item["result"], "UNKNOWN")
                                         for item in decisions if item["event"] == 6), ""),
            "native_wsi_attempt_count": len(wsi),
            "wsi_surface_commit_correlations": ";".join(
                str(item["facts"][0]) for item in correlated_wsi_commits),
            "direct_commit_ids_temporal": ";".join(str(item["facts"][0]) for item in commits
                                                       if item["result"] != 2 and
                                                       item["mono_ns"] >= start and
                                                       (end is None or item["mono_ns"] <= end)),
            "recipe_wait_codes_temporal_only": ";".join(str(item["result"]) for item in recipe),
            "recipe_wait_reasons_temporal_only": ";".join(
                RECIPE_WAIT_REASONS.get(item["result"], "UNKNOWN") for item in recipe),
            "owner_returned_after_timeout_then_candidate_progress": timed_out_then_progressed,
            "cycle_classification": cycle, "cycle_evidence": cycle_note,
            "commit_identity_limit": "Kodi-local commit correlation only; Vulkan WSI exposes no compositor commit serial",
        })
    return rows


def build_first_presentation_liveness(events):
    """Join candidate readiness/decisions to the actual source-authorized WSI attempt."""
    groups = {}
    def group_for(key):
        return groups.setdefault(key, {"ready": [], "decisions": [], "target": [], "pq": []})
    for event in events:
        if event["component"] != 6:
            continue
        f = event["facts"]
        if event["reason"] == 122:
            group_for((f[0], f[1], f[2]))["ready"].append(event)
        elif event["reason"] == 117:
            group_for((f[5], f[6], f[7]))["decisions"].append(event)
        elif event["reason"] == 120:
            group_for((f[0], f[1], f[2]))["target"].append(event)
        elif event["reason"] == 119 and len(f) >= 12:
            group_for((f[0], f[1], f[5]))["pq"].append(event)
    attempts = [event for event in events if event["component"] == 6 and event["reason"] == 112]
    attempt_by_feedback = defaultdict(list)
    for event in attempts:
        attempt_by_feedback[event["facts"][5]].append(event)
    attempt_rows = {row["feedback_id"]: row for row in build_native_present_attempts(events)
                    if row["feedback_id"]}
    recipe_waits = [event for event in events if event["component"] == 12 and event["reason"] == 5]
    commits = [event for event in events if event["component"] == 6 and event["reason"] == 118]
    rows = []
    for (owner, runtime_gen, target_gen), group in sorted(groups.items()):
        ready = sorted(group["ready"], key=lambda item: item["seq"])
        decisions = sorted(group["decisions"], key=lambda item: item["seq"])
        observations = ready + decisions + group["target"] + group["pq"]
        if not observations:
            continue
        start = min(item["mono_ns"] for item in observations)
        end = max(item["mono_ns"] for item in observations)
        first_ready = next((item for item in ready if item["result"] == 2), None)
        names = [WAYLAND_PRESENTER_DECISIONS.get(item["result"], "UNKNOWN")
                 for item in decisions]
        feedback_ids = {item["facts"][9] for item in decisions if item["facts"][9]}
        native = sorted([attempt for fid in feedback_ids for attempt in attempt_by_feedback[fid]],
                        key=lambda item: item["seq"])
        wsi_commit_events = [item for item in commits
                             if item["event"] == 3 and item["result"] == 2 and
                             item["facts"][4] in feedback_ids]
        feedback_outcomes = [attempt_rows.get(item["facts"][5], {}).get("feedback_outcome", "PENDING")
                             for item in native]
        if native and "PRESENTED" in feedback_outcomes:
            terminal = "PRESENTED"
        elif native and "DISCARDED" in feedback_outcomes:
            terminal = "DISCARDED"
        elif native:
            terminal = "WSI_ISSUED_FEEDBACK_PENDING"
        else:
            terminal = "NO_MATCHED_NATIVE_WSI_ISSUE"
        cycle = "NO_CYCLE" if terminal in ("PRESENTED", "DISCARDED") else "INSUFFICIENT_EVIDENCE"
        recipe = [item for item in recipe_waits if start <= item["mono_ns"] <= end]
        rows.append({
            "runtime_owner": owner, "runtime_generation": runtime_gen,
            "candidate_target_generation": target_gen,
            "candidate_creation": "NOT_EXPOSED; first candidate observation is recorded",
            "first_observation_ns": start,
            "first_present_ready_ns": first_ready["mono_ns"] if first_ready else "",
            "first_presenter_decision_seq": decisions[0]["seq"] if decisions else "",
            "presenter_reasons": ";".join(names),
            "defer_count": sum(item["event"] == 6 for item in decisions),
            "callback_request_ids": ";".join(str(item["facts"][10]) for item in decisions
                                               if item["facts"][10]),
            "feedback_ids": ";".join(map(str, sorted(feedback_ids))),
            "exact_target_gate_results": ";".join(str(item["result"]) for item in group["target"]),
            "exact_target_gate_reasons": ";".join(
                PRESENTATION_TARGET_GATE_REASONS.get(item["result"], "UNKNOWN")
                for item in group["target"]),
            "pq_owner_results": ";".join(str(item["result"]) for item in group["pq"]),
            "pq_owner_result_names": ";".join(
                (PQ_PRESENTATION_STATUSES.get(item["result"], "UNKNOWN")
                 if item["facts"][11] == 1 else
                 {1: "UNSUBMITTED_PRESENTATION_REVOKED",
                  2: "RUNTIME_STATE_DISALLOWS_OWNER_PROGRESS",
                  3: "PQ_OR_WSI_GRAPH_MISSING",
                  4: "DRAIN_HAS_NO_ACCEPTED_REQUEST"}.get(item["result"], "UNKNOWN"))
                for item in group["pq"]),
            "recipe_refresh_wait_count_temporal_only": len(recipe),
            "recipe_wait_codes_temporal_only": ";".join(str(item["result"]) for item in recipe),
            "recipe_wait_reasons_temporal_only": ";".join(
                RECIPE_WAIT_REASONS.get(item["result"], "UNKNOWN") for item in recipe),
            "first_wsi_attempt_seq": native[0]["seq"] if native else "",
            "first_surface_commit_correlation_seq": (wsi_commit_events[0]["seq"]
                                                       if wsi_commit_events else ""),
            "surface_commit_correlation_ids": ";".join(
                str(item["facts"][0]) for item in wsi_commit_events),
            "wsi_attempt_feedback_ids": ";".join(str(item["facts"][5]) for item in native),
            "feedback_outcomes": ";".join(feedback_outcomes), "terminal_outcome": terminal,
            "activation_event_join": "NOT_EXPOSED_BY_CURRENT_TARGET-KEYED_EVENTS",
            "cycle_classification": cycle,
            "cycle_evidence": "A nonterminal defer is not a cycle without an exact wait/dependency edge.",
        })
    return rows


def build_first_present_causal_chain(events):
    """Strict-ID/source joins for the instrumented first-present permit/PQ corridor.

    Missing links remain explicit; this deliberately does not infer causality from proximity.
    """
    candidates = defaultdict(lambda: defaultdict(list))
    permit_by_source = defaultdict(list)
    graph_by_output = defaultdict(list)
    graph_inputs_by_id = {}
    native_by_feedback = defaultdict(list)
    pq_owner_by_source = defaultdict(list)
    pq_presentation_outcomes = defaultdict(list)
    permit_predicates = defaultdict(list)
    can_present_by_source = defaultdict(list)
    can_present_predicates = defaultdict(list)
    wsi_boundary_by_source = defaultdict(list)
    wsi_issue_guards_by_permit = defaultdict(list)
    for e in events:
        f = e["facts"]
        if e["component"] != 6:
            continue
        if e["reason"] in (117, 122):
            key = ((f[5], f[6], f[7]) if e["reason"] == 117 else (f[0], f[1], f[2]))
            candidates[key]["decision" if e["reason"] == 117 else "readiness"].append(e)
        elif e["reason"] in (258, 259):
            candidates[(f[0], f[1], f[2])]["selected_output"].append(e)
        elif e["reason"] == 264:
            candidates[(f[0], f[1], f[4])]["activation_snapshot"].append(e)
        elif e["reason"] in (266, 267):
            candidates[(f[0], f[1], f[4])]["activation_transition" if e["reason"] == 266
                                             else "activation_gate"].append(e)
        elif e["reason"] == 260:
            permit_by_source[(f[2], f[3], f[4], f[5], f[11])].append(e)
        elif e["reason"] == 261:
            permit_by_source[(f[2], f[3], f[4], f[5], f[8])].append(e)
        elif e["reason"] == 249:
            permit_by_source[(f[2], f[3], f[4], f[1], f[10])].append(e)
        elif e["reason"] == 250:
            permit_by_source[(f[2], f[3], f[4], f[1], f[11])].append(e)
        elif e["reason"] == 251:
            permit_by_source[(f[2], f[3], f[4], f[1], f[11])].append(e)
        elif e["reason"] == 252:
            permit_by_source[(f[3], f[4], f[5], f[2], f[11])].append(e)
        elif e["reason"] == 270:
            permit_predicates[f[0]].append(e)
        elif e["reason"] == 271:
            can_present_by_source[(f[5], f[6], f[7], f[8])].append(e)
        elif e["reason"] == 283:
            can_present_predicates[f[0]].append(e)
        elif e["reason"] in (272, 273):
            wsi_boundary_by_source[(f[4], f[5], f[6], f[7])].append(e)
        elif e["reason"] in (288, 289):
            wsi_issue_guards_by_permit[f[0]].append(e)
        elif e["reason"] in (274, 275):
            wsi_boundary_by_source[(0, 0, 0, 0)].append(e)
        elif e["reason"] == 254:
            graph_inputs_by_id[f[0]] = e
            graph_by_output[(f[1], f[2], f[3], f[4], f[5], f[6], f[7], f[8], f[9], f[10])].append(e)
        elif e["reason"] == 255:
            graph_input = graph_inputs_by_id.get(f[0])
            if graph_input:
                gf = graph_input["facts"]
                graph_by_output[(gf[1], gf[2], gf[3], gf[4], gf[5], gf[6], gf[7], gf[8], gf[9], gf[10])].append(e)
        elif e["reason"] == 119:
            pq_owner_by_source[(f[0], f[1], f[2], f[3], f[4])].append(e)
        elif e["reason"] == 286:
            pq_presentation_outcomes[f[0]].append(e)
        elif e["reason"] == 118:
            candidates[(0, 0, 0)]["commit"].append(e)
        elif e["reason"] == 112:
            native_by_feedback[f[5]].append(e)

    rows = []
    for key, parts in sorted(candidates.items()):
        decisions = parts.get("decision", [])
        ready = parts.get("readiness", [])
        outputs = parts.get("selected_output", [])
        owner, runtime, target = key
        source = next((e for e in reversed(outputs) if e["facts"][3] or e["facts"][4]), None)
        if source:
            sf = source["facts"]
            ticket_id = sf[6]
            feedback_id = sf[11]
            source_key = (sf[3], sf[4], sf[5], ticket_id, feedback_id)
            permit_events = permit_by_source.get(source_key, [])
            output_key = (owner, runtime, sf[3], sf[4], sf[5], ticket_id,
                          sf[7], sf[8], sf[9], sf[10])
            graphs = graph_by_output.get(output_key, [])
            feedback_ids = [d["facts"][9] for d in decisions if d["facts"][9]]
        else:
            permit_events, graphs, feedback_ids = [], [], [d["facts"][9] for d in decisions if d["facts"][9]]
        feedback_ids = sorted(set(feedback_ids))
        native = [n for fid in feedback_ids for n in native_by_feedback.get(fid, [])]
        permit_reject = next((e for e in permit_events if e["reason"] == 251 and e["event"] == 5), None)
        permit_reserved = next((e for e in permit_events if e["reason"] == 252), None)
        request_ids = [e["facts"][0] for e in permit_events if e["reason"] in (249, 250)]
        gate_events = [gate for request_id in request_ids
                       for gate in permit_predicates.get(request_id, [])]
        exact_output_source = ((source["facts"][3], source["facts"][4],
                                source["facts"][5], source["facts"][6])
                               if source else (0, 0, 0, 0))
        can_present = can_present_by_source.get(exact_output_source, [])
        wsi_decisions = wsi_boundary_by_source.get(exact_output_source, [])
        pq_invalid = next((e for e in graphs if e["reason"] == 255 and e["event"] == 5), None)
        if native:
            terminal = "WSI_ISSUED"
        elif permit_reject:
            terminal = "PERMIT_REJECTED_OTHER"
        elif pq_invalid:
            terminal = "PQ_INPUT_REJECTED"
        elif decisions and all(d["result"] == 6 for d in decisions):
            terminal = "ACTIVATION_BARRIER"
        elif not outputs:
            terminal = "INSUFFICIENT_EVIDENCE"
        else:
            terminal = "OTHER_PROVEN_CAUSE"
        rows.append({
            "runtime_owner": owner, "runtime_generation": runtime,
            "candidate_target_generation": target,
            "activation_transaction_identity": "surface+description+candidate+target tuple; no separate authority ID",
            "callback_request_ids": ";".join(map(str, sorted({d["facts"][10] for d in decisions if d["facts"][10]}))),
            "first_present_publication_generation": source["facts"][7] if source else "",
            "first_present_output_slot": source["facts"][8] if source else "",
            "first_present_output_slot_generation": source["facts"][9] if source else "",
            "first_present_output_target_generation": source["facts"][10] if source else "",
            "source_epoch": source["facts"][3] if source else "",
            "source_sequence": source["facts"][4] if source else "",
            "source_timeline": source["facts"][5] if source else "",
            "ticket": source["facts"][6] if source else "",
            "permit_request_ids": ";".join(str(e["facts"][0]) for e in permit_events if e["reason"] in (249, 250)),
            "permit_first_failure": permit_reject["result"] if permit_reject else "",
            "permit_predicate_expected_observed": ";".join(
                f"{e['facts'][1]}:{e['facts'][3]}->{e['facts'][4]}"
                for e in gate_events),
            "permit_identity": permit_reserved["facts"][1] if permit_reserved else "",
            "pq_graph_invocations": ";".join(str(e["facts"][0]) for e in graphs if e["reason"] == 254),
            "pq_presentation_outcomes": ";".join(
                f"invocation={outcome['facts'][0]},status={outcome['result']},"
                f"executor={outcome['facts'][10]}"
                for graph in graphs if graph["reason"] == 254
                for outcome in pq_presentation_outcomes.get(graph["facts"][0], [])),
            "pq_invalid_reason": PQ_PRESENT_INVALID_REASONS.get(pq_invalid["result"], "UNKNOWN") if pq_invalid else "",
            "pq_owner_results": ";".join(str(e["result"]) for e in
                pq_owner_by_source.get((owner, runtime, source["facts"][3],
                                        source["facts"][4], source["facts"][5]), [])) if source else "",
            "permit_rejection_name": VIDEO_PERMIT_REJECT_REASONS.get(
                permit_reject["result"], "UNKNOWN") if permit_reject else "",
            "surface_commit_decisions": ";".join(str(e["result"]) for e in decisions),
            "can_present_decisions": ";".join(
                f"call={e['facts'][0]},result={e['result']},mask={e['facts'][1]},"
                f"first_failed={e['facts'][2]},predicates=" + ",".join(
                    f"{g['facts'][3]}:{g['facts'][4]}:{g['facts'][5]}->{g['facts'][6]}"
                    for g in can_present_predicates.get(e["facts"][0], []))
                for e in can_present),
            "wsi_eligibility_and_owner_result": ";".join(
                [f"dispatch={e['reason']}:{e['result']}:{e['facts'][0]}"
                 for e in wsi_decisions] +
                [f"issue_guard={e['reason']}:permit={e['facts'][0]}:"
                 f"stage={e['facts'][1]}:result={e['facts'][2]}"
                 for e in wsi_issue_guards_by_permit.get(
                     permit_reserved["facts"][1] if permit_reserved else 0, [])]),
            "wsi_call_serials": ";".join(
                str(e["facts"][0]) for e in wsi_boundary_by_source.get((0, 0, 0, 0), [])
                if e["reason"] in (274, 275)),
            "activation_phases": ";".join(str(e["facts"][10]) for e in
                parts.get("activation_transition", [])),
            "activation_gate_first_failures": ";".join(str(e["result"]) for e in
                parts.get("activation_gate", [])),
            "activation_gate_first_failure_names": ";".join(
                PQ_ACTIVATION_GATES.get(e["result"], "UNKNOWN")
                for e in parts.get("activation_gate", [])),
            "activation_snapshot_sequences": ";".join(str(e["seq"]) for e in
                parts.get("activation_snapshot", [])),
            "wsi_attempt_count": len(native),
            "feedback_ids": ";".join(map(str, feedback_ids)),
            "terminal_classification": terminal,
            "join_basis": "exact candidate tuple plus source/ticket/feedback IDs; absent joins are not inferred",
        })
    return rows


def build_wsi_present_eligibility(events):
    """Join the final Kodi eligibility decision to acquired image and actual queuePresent call."""
    decisions = {}
    detail = defaultdict(dict)
    acquired = defaultdict(list)
    feedback_to_serial = defaultdict(list)
    call_by_serial = defaultdict(list)
    commit_by_feedback = defaultdict(list)
    invocation_by_decision = {}
    permit_request_by_identity = {}
    graph_result_by_invocation = {}
    for event in events:
        if event["component"] != 6:
            continue
        facts = event["facts"]
        if event["reason"] == 290:
            decisions[facts[0]] = event
        elif event["reason"] in (291, 295, 296):
            detail[facts[0]][event["reason"]] = event
        elif event["reason"] == 294:
            acquired[facts[0]].append(event)
        elif event["reason"] == 297:
            invocation_by_decision[facts[0]] = facts[1]
        elif event["reason"] == 286:
            graph_result_by_invocation[facts[0]] = event["result"]
        elif event["reason"] == 252:
            permit_request_by_identity[facts[1]] = facts[0]
        elif event["reason"] == 112 and facts[5]:
            feedback_to_serial[facts[5]].append(facts[6])
        elif (event["reason"] == 118 and event["event"] == 3 and event["result"] == 2 and
              facts[4]):
            commit_by_feedback[facts[4]].append(facts[0])
        elif event["reason"] in (274, 275):
            call_by_serial[facts[0]].append(event)

    rows = []
    for decision_id, decision in sorted(decisions.items()):
        f = decision["facts"]
        d291 = detail[decision_id].get(291)
        d295 = detail[decision_id].get(295)
        f291 = d291["facts"] if d291 else [0] * 12
        f295 = d295["facts"] if d295 else [0] * 12
        f296 = detail[decision_id].get(296, {}).get("facts", [0] * 12)
        wsi = acquired.get(decision_id, [])
        feedback_id = f[11]
        serials = sorted({serial for serial in feedback_to_serial.get(feedback_id, [])})
        calls = [call for serial in serials for call in call_by_serial.get(serial, [])]
        enter = [e for e in calls if e["reason"] == 274]
        returned = [e for e in calls if e["reason"] == 275]
        image_record = next((e for e in wsi if e["result"] == 2), None)
        image_facts = image_record["facts"] if image_record else [0] * 12
        invocation_id = invocation_by_decision.get(decision_id)
        graph_status = graph_result_by_invocation.get(invocation_id)
        graph_status_names = {
            0: "SUCCESS", 1: "INVALID_INPUT", 2: "TARGET_NOT_READY",
            3: "NO_COMPLETED_OUTPUT", 4: "PENDING", 5: "SUBMITTED",
            6: "COMPLETE", 7: "CANCELLED", 8: "WAITING_FOR_ACQUIRE", 9: "FAILED",
        }
        issue_failure_names = {
            0: "ACCEPTED",
            1: "NO_ACTIVE_OR_PREPARING_PTA_TARGET",
            2: "PERMIT_TARGET_DOES_NOT_MATCH_PTA",
            3: "NO_CURRENT_EXECUTION_RUNTIME",
            4: "PERMIT_RUNTIME_DOES_NOT_MATCH_CURRENT_EXECUTION",
            5: "RENDERMANAGER_REJECTED_BEGIN_ISSUE",
        }
        first_failed = issue_failure_names.get(decision["result"], "UNKNOWN_ISSUE_GATE")
        expected_observed = {
            0: "expected=all issue gates pass; observed=BeginIssue accepted",
            1: "expected=active or preparing PTA; observed=no matching target authority",
            2: "expected=permit target identity+generation match active/preparing PTA; observed=no exact role match",
            3: "expected=current execution runtime; observed=absent",
            4: "expected=permit owner+runtime generation; observed=current execution identity differs",
            5: "expected=RenderManager accepts exact permit; observed=authority revalidation rejected",
        }.get(decision["result"], "expected=known issue gate; observed=unclassified result")
        rows.append({
            "decision_identity": decision_id,
            "activation_fpa_identity": f295[1],
            "runtime_owner": f[2], "runtime_generation": f[3],
            "candidate_target_generation": f[4],
            "publication_generation": f[5], "pool_generation": f[6],
            "slot": f[7], "slot_generation": f[8], "output_target_generation": f[9],
            "output_source_epoch": f291[1], "output_source_sequence": f291[2],
            "output_source_timeline": f291[3], "output_ticket_authority_generation": f291[4],
            "output_ticket": f291[5], "current_epoch": f291[6],
            "current_sequence": f291[7], "current_timeline": f291[8],
            "current_ticket_authority_generation": f291[9], "current_ticket": f291[10],
            "permit_identity": f[10], "permit_request_id": permit_request_by_identity.get(f[10], ""),
            "feedback_id": feedback_id,
            "pq_graph_invocation_id": invocation_id or "",
            "callback_request_generation": f295[4],
            "recipe_correlation_lifetime": f295[5], "recipe_correlation_generation": f295[6],
            "recipe_refresh_request_generation": f296[2],
            "recipe_policy_authority": f296[3], "recipe_policy_generation": f296[4],
            "recipe_environment_display_generation": f296[5],
            "recipe_environment_settings_generation": f296[6],
            "recipe_activation_correlation_lifetime": f296[9],
            "recipe_activation_correlation_generation": f296[10],
            "recipe_owner_has_separate_refresh_request_id": "NO" if f296[11] else "UNKNOWN",
            "recipe_matches_activation": (
                "MATCH" if detail[decision_id].get(296, {}).get("result") == 1 else
                "MISMATCH" if detail[decision_id].get(296, {}).get("result") == 2 else
                "NO_EXACT_RECIPE_CORRELATION"),
            "recipe_refresh_pending": f296[1],
            "activation_phase": f295[11] >> 16,
            "first_presentation_authority_current": f295[9],
            "presentation_target_matches_active": (f291[11] >> 6) & 1,
            "presentation_target_matches_preparing": (f291[11] >> 7) & 1,
            "execution_runtime_matches_permit": (f291[11] >> 8) & 1,
            "can_present_at_issue": (
                "PASS_REACHED_BEGIN_ISSUE_AFTER_EXACT_GRAPH_VALIDATION"
                if invocation_id is not None else "NOT_JOINED_TO_GRAPH_INVOCATION"),
            "pq_graph_result": graph_status_names.get(graph_status, "NOT_RECORDED"),
            "pq_readiness": f295[7], "surface_activation_phase": f295[8],
            "surface_commit_decision":
                "WSI_CALL_NEXT" if (f295[11] >> 3) & 1 else "NOT_RECORDED",
            "kodi_surface_commit_trace_ids": ";".join(
                map(str, commit_by_feedback.get(feedback_id, []))),
            "eligibility_result": "ACCEPTED" if decision["event"] == 1 else "REJECTED",
            "first_failed_stage": decision["result"],
            "first_failed_predicate": first_failed,
            "expected_vs_observed": expected_observed,
            "image_index": image_facts[2] if image_record else "",
            "swapchain_generation": image_facts[3] if image_record else "",
            "image_generation": image_facts[4] if image_record else "",
            "native_call_enter_count": len(enter), "native_call_return_count": len(returned),
            "native_present_serials": ";".join(map(str, serials)),
            "native_vk_results": ";".join(str(e["result"]) for e in returned),
            "join_status": "EXACT_FEEDBACK_TO_PRESENT_SERIAL" if calls
                else "ELIGIBLE_DECISION_WITHOUT_MATCHED_NATIVE_CALL",
        })
    return rows


def build_first_present_recovery(events):
    """Expose exact sealed-authority loss and the production retarget API availability."""
    rows = []
    by_id = {e["facts"][0]: e for e in events
             if e["component"] == 6 and e["reason"] == 293}
    for event in events:
        if event["component"] != 6 or event["reason"] != 292:
            continue
        f = event["facts"]
        newer = by_id.get(f[0])
        n = newer["facts"] if newer else [0] * 12
        flags = n[11]
        rows.append({
            "activation_fpa_identity": f[0], "old_candidate_owner": f[1],
            "old_runtime_generation": f[2], "old_target_generation": f[3],
            "old_drawable_generation": f[4], "old_source_epoch": f[5],
            "old_source_sequence": f[6], "old_source_timeline": f[7],
            "old_output_ticket": "NOT_BOUND_IN_FPA", "old_output_lifetime": "NOT_BOUND_IN_FPA",
            "old_output_correlation_lifetime": f[8], "old_output_correlation_generation": f[9],
            "activation_phase": f[10], "authority_current_observed": f[11],
            "replacement_source_epoch": n[1], "replacement_source_sequence": n[2],
            "replacement_source_timeline": n[3], "replacement_ticket_authority_generation": n[4],
            "replacement_ticket": n[5], "current_source_epoch": n[6],
            "current_source_sequence": n[7], "current_source_timeline": n[8],
            "current_ticket_authority_generation": n[9], "current_ticket": n[10],
            "rebind_legal": (flags >> 0) & 1,
            "binding_sealed": (flags >> 1) & 1,
            "replacement_considered": (flags >> 2) & 1,
            "result": "NO_RECOVERY_EDGE_AVAILABLE" if (flags >> 3) & 1 else "NOT_RECORDED",
            "first_failed_predicate": "SEALED_SOURCE_EXPIRED" if event["result"] == 2
                else "SEALED_FPA_AUTHORITY_NOT_CURRENT",
            "replacement_source_matches_current": int(
                n[1:4] == n[6:9] if newer else False),
            "expected_vs_observed": "expected=recovery edge; observed=no controller API; old output ticket/lifetime not bound in FPA",
        })
    return rows


def build_source_presentation_authority(events):
    """Source/ticket/output milestones joined by exact identity, not timestamp proximity."""
    publications = {}
    permit_requests = defaultdict(list)
    permit_results = defaultdict(list)
    native_by_source_feedback = defaultdict(list)
    current_by_output_feedback = defaultdict(list)
    current_started = {}
    current_ended = {}
    current_binding_revalidation = defaultdict(list)
    permit_request_by_output = defaultdict(list)
    permit_detail_by_request = defaultdict(dict)
    for e in events:
        f = e["facts"]
        if e["component"] == 1 and e["reason"] == 269:
            old_key = (f[0], f[1], f[2], f[3], f[4])
            new_key = (f[5], f[6], f[7], f[8], f[9])
            if any(old_key[:3]):
                current_ended[old_key] = e
            if any(new_key[:3]):
                current_started[new_key] = e
        if e["component"] == 1 and e["reason"] == 276:
            f = e["facts"]
            current_binding_revalidation[(f[0], f[1], f[2])].append(e)
            current_binding_revalidation[(f[3], f[4], f[5])].append(e)
        if e["component"] == 5 and e["reason"] == 262:
            key = (f[0], f[1], f[2], f[4], f[5], f[6], f[7], f[8], f[9], f[10], f[11])
            publications[key] = e
        elif e["component"] == 6 and e["reason"] == 249:
            key = (f[2], f[3], f[4], f[1], f[7], f[8], f[9])
            permit_request_by_output[key].append(f[0])
        elif e["component"] == 6 and e["reason"] in (250, 265):
            permit_detail_by_request[f[0]][e["reason"]] = e
        elif e["component"] == 6 and e["reason"] == 260:
            key = (f[2], f[3], f[4], f[5], f[6], f[7], f[8], f[9], f[10], f[0], f[1])
            permit_requests[key].append(e)
        elif e["component"] == 6 and e["reason"] == 261:
            key = (f[2], f[3], f[4], f[5], f[6], f[7], f[8], f[0], f[1])
            permit_results[key].append(e)
        elif e["component"] == 6 and e["reason"] == 112:
            native_by_source_feedback[(f[0], f[1], f[2], f[5])].append(e)
        elif e["component"] == 6 and e["reason"] == 263:
            current_by_output_feedback[(f[1], f[2], f[3], f[4], f[0])].append(e)
    rows = []
    for key, published in publications.items():
        epoch, sequence, timeline, ticket_id, pubgen, pool, slot, slot_gen, target_gen, owner, runtime = key
        exact_output_key = (epoch, sequence, timeline, ticket_id, pubgen, pool,
                            slot, slot_gen, target_gen, owner, runtime)
        requests = permit_requests.get(exact_output_key, [])
        feedback_ids = {e["facts"][11] for e in requests}
        results = [result for feedback in feedback_ids
                   for result in permit_results.get((epoch, sequence, timeline, ticket_id,
                                                      pubgen, target_gen, feedback, owner, runtime), [])]
        native = [attempt for feedback in feedback_ids
                  for attempt in native_by_source_feedback.get((epoch, sequence, timeline, feedback), [])]
        current = [snapshot for feedback in feedback_ids
                   for snapshot in current_by_output_feedback.get((epoch, sequence, timeline,
                                                                   ticket_id, feedback), [])]
        source_ticket_key = (epoch, sequence, timeline,
                             published["facts"][3], ticket_id)
        became_current = current_started.get(source_ticket_key)
        ceased_current = current_ended.get(source_ticket_key)
        diagnostic_key = (epoch, sequence, timeline, ticket_id, pubgen,
                          slot_gen, target_gen)
        diagnostic_requests = permit_request_by_output.get(diagnostic_key, [])
        diagnostic = next((permit_detail_by_request[request]
                           for request in reversed(diagnostic_requests)
                           if request in permit_detail_by_request), {})
        permit_gate = diagnostic.get(250)
        disposition_detail = diagnostic.get(265)
        current_at_publish = (
            "UNKNOWN" if not became_current else
            became_current["seq"] <= published["seq"] and
            (not ceased_current or published["seq"] < ceased_current["seq"]))
        rows.append({"source_epoch": epoch, "source_sequence": sequence,
                     "source_timeline": timeline,
                     "ticket_authority_generation": published["facts"][3],
                     "ticket": ticket_id, "publication_generation": pubgen,
                     "runtime_owner": owner, "runtime_generation": runtime,
                     "pool_generation": pool, "slot": slot, "slot_generation": slot_gen,
                     "target_generation": target_gen,
                     "output_published_seq": published["seq"],
                     "became_current_seq": became_current["seq"] if became_current else "",
                     "ceased_current_seq": ceased_current["seq"] if ceased_current else "",
                     "current_at_publication_by_transition_order": current_at_publish,
                     "current_binding_revalidation": ";".join(
                         f"seq={e['seq']},permit={e['facts'][6]},state={e['facts'][7]},"
                         f"eligibility={e['facts'][8]},reason={e['facts'][9]},"
                         f"old={e['facts'][0]}:{e['facts'][1]}:{e['facts'][2]},"
                         f"new={e['facts'][3]}:{e['facts'][4]}:{e['facts'][5]}"
                         for e in current_binding_revalidation.get((epoch, sequence, timeline), [])),
                     "permit_diagnostic_request_ids": ";".join(map(str, diagnostic_requests)),
                     "permit_diagnostic_first_failure": permit_gate["result"] if permit_gate else "",
                     "output_disposition_state": disposition_detail["facts"][4]
                         if disposition_detail else "",
                     "output_disposition_reason": disposition_detail["facts"][5]
                         if disposition_detail else "",
                     "permit_request_seq": min((e["seq"] for e in requests), default=""),
                     "permit_result_seq": min((e["seq"] for e in results), default=""),
                     "current_snapshot_seq": min((e["seq"] for e in current), default=""),
                     "current_epoch": current[0]["facts"][5] if current else "",
                     "current_sequence": current[0]["facts"][6] if current else "",
                     "current_timeline": current[0]["facts"][7] if current else "",
                     "native_attempt_seq": min((e["seq"] for e in native), default=""),
                     "feedback_ids": ";".join(map(str, sorted(feedback_ids))),
                     "milestones_seen": ";".join(name for name, present in
                         (("published", True), ("permit_requested", bool(requests)),
                          ("permit_result", bool(results)), ("current_snapshot", bool(current)),
                          ("native_attempt", bool(native))) if present),
                     "join_basis": "exact source/ticket/publication/pool/slot/target; WSI by source+feedback"})
    return rows


def build_output_lifetimes(events):
    """Join source-bearing PQ output transitions by exact source/ticket/slot-generation key."""
    created = {}
    completed = {}
    published_events = []
    stale = defaultdict(list)
    available = defaultdict(list)
    bound = defaultdict(list)
    permit_events = defaultdict(list)
    native_by_feedback = defaultdict(list)
    slot_transitions = defaultdict(list)

    def output_key(source, authority, ticket, pool, slot, slot_generation, target,
                   candidate, runtime):
        return (source[0], source[1], source[2], authority, ticket, pool, slot,
                slot_generation, target, candidate, runtime)

    for event in events:
        f = event["facts"]
        component, reason = event["component"], event["reason"]
        if component == 5 and reason == 278:
            key = output_key(tuple(f[0:3]), f[3], f[4], f[5], f[6], f[7], f[8],
                             f[9], f[10])
            created[key] = event
        elif component == 5 and reason == 279:
            key = output_key(tuple(f[0:3]), f[3], f[4], f[5], f[6], f[7], f[8],
                             f[10], f[11])
            completed[key] = event
        elif component == 5 and reason == 280:
            published_events.append(event)
        elif component == 6 and reason in (258, 259):
            key = (f[3], f[4], f[5], 0, f[6], 0, f[8], f[9], f[10], f[0], f[1])
            available[key].append(event)
        elif component == 6 and reason == 260:
            # Candidate/runtime/source/ticket/publication/pool/slot/slotgen/target.
            key = (f[2], f[3], f[4], 0, f[5], f[7], f[8], f[9], f[10], f[0], f[1])
            bound[key].append(event)
        elif component == 1 and reason in (281, 282):
            key = (f[0], f[1], f[2], f[3], f[4], 0, 0, f[8], f[9], 0, 0)
            stale[key].append(event)
        elif component == 6 and reason in (249, 250, 251, 252):
            permit_events[reason].append(event)
        elif component == 6 and reason == 112:
            native_by_feedback[f[5]].append(event)
        elif component == 11 and reason in (1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11):
            # Pool transitions have exact pool/slot/slotGeneration/targetGeneration identity.
            slot_transitions[(f[0], f[1], f[2], f[3])].append(event)

    rows = []
    for key, create_event in created.items():
        epoch, sequence, timeline, ticket_auth, ticket, pool, slot, slot_gen, target, candidate, runtime = key
        completion = completed.get(key)
        completed_handle = tuple(completion["facts"][5:9]) if completion else ()
        matching_publication = next((event for event in published_events
                                     if tuple(event["facts"][0:5]) ==
                                     (epoch, sequence, timeline, ticket_auth, ticket) and
                                     (not completed_handle or
                                      tuple(event["facts"][6:10]) == completed_handle) and
                                     event["facts"][11] == candidate), None)
        pubgen = matching_publication["facts"][5] if matching_publication else 0
        exact_key = (epoch, sequence, timeline, ticket_auth, ticket, pubgen,
                     pool, slot, slot_gen, target, candidate, runtime)
        output_available = [event for event in events if event["component"] == 6 and
                            event["reason"] in (258, 259) and
                            tuple(event["facts"][3:7]) == (epoch, sequence, timeline, ticket) and
                            event["facts"][7] == pubgen and
                            tuple(event["facts"][8:11]) == (slot, slot_gen, target)]
        bound_events = [event for event in events if event["component"] == 6 and
                        event["reason"] == 260 and
                        tuple(event["facts"][2:6]) == (epoch, sequence, timeline, ticket) and
                        event["facts"][6] == pubgen and
                        tuple(event["facts"][7:11]) == (pool, slot, slot_gen, target)]
        requests = [event for event in events if event["component"] == 6 and
                    event["reason"] == 249 and tuple(event["facts"][2:5]) ==
                    (epoch, sequence, timeline) and event["facts"][1] == ticket and
                    tuple(event["facts"][7:10]) == (pubgen, slot_gen, target)]
        request_ids = {event["facts"][0] for event in requests}
        permit_results = [event for event in events if event["component"] == 6 and
                          event["reason"] in (250, 251, 252) and
                          event["facts"][0] in request_ids]
        feedback_ids = {event["facts"][10] for event in permit_results
                        if event["reason"] == 252 and event["facts"][10]}
        native = [event for feedback in feedback_ids for event in native_by_feedback[feedback]]
        transitions = slot_transitions.get((pool, slot, slot_gen, target), [])
        rows.append({
            "diagnostic_lifetime_key": ":".join(map(str, exact_key)),
            "source_epoch": epoch, "source_sequence": sequence, "source_timeline": timeline,
            "ticket_authority_generation": ticket_auth, "ticket": ticket,
            "candidate_id": candidate, "runtime_generation": runtime,
            "pool_generation": pool, "slot": slot, "slot_generation": slot_gen,
            "target_generation": target,
            "created_seq": create_event["seq"],
            "completed_seq": completion["seq"] if completion else "",
            "completion_token": completion["facts"][9] if completion else "",
            "published_seq": matching_publication["seq"] if matching_publication else "",
            "publication_generation": pubgen,
            "available_seqs": ";".join(str(event["seq"]) for event in output_available),
            "candidate_binding_seqs": ";".join(str(event["seq"]) for event in bound_events),
            "permit_request_ids": ";".join(str(event["facts"][0]) for event in requests),
            "permit_results": ";".join(f"{event['reason']}:{event['result']}"
                                           for event in permit_results),
            "native_attempt_seqs": ";".join(str(event["seq"]) for event in native),
            "slot_retirement_events": ";".join(
                f"{event['seq']}:{event['event']}:{event['facts'][7]}->{event['facts'][8]}"
                for event in transitions),
            "stale_disposition_events": ";".join(
                str(event["seq"]) for event in events if event["component"] == 1 and
                event["reason"] in (281, 282) and tuple(event["facts"][0:3]) ==
                (epoch, sequence, timeline) and event["facts"][4] == ticket),
            "terminal_classification": (
                "NATIVE_ATTEMPT" if native else
                "PUBLISHED" if matching_publication else
                "GPU_COMPLETED_UNPUBLISHED" if completion else "CREATED_UNCOMPLETED"),
        })
    return rows


def build_render_manager_submission_timing(events):
    """Join AddVideoPicture lock/backend intervals by exact source and slot generation."""
    attempts = {}
    for event in events:
        facts = event["facts"]
        if (event["component"] != 1 or event["event"] != 12 or event["reason"] != 31 or
                not (facts[0] or facts[1] or facts[2])):
            continue
        stage_name = RENDER_MANAGER_SUBMISSION_STAGES.get(event["result"])
        if not stage_name:
            continue
        # The immutable work ticket is minted after the initial lock intervals.
        # Source S/I/G plus the reserved slot index/generation joins those early
        # observations to the ticket identity carried from stage 6 onward.
        key = (facts[0], facts[1], facts[2], facts[3], facts[4])
        row = attempts.setdefault(key, {
            "source_epoch": facts[0], "source_sequence": facts[1],
            "timeline_generation": facts[2], "slot_index": facts[3],
            "slot_generation": facts[4], "ticket_authority_generation": "",
            "ticket_identity": "", "ticket_conflict": False,
        })
        row.setdefault(stage_name, event["mono_ns"])
        if facts[5] or facts[6]:
            observed_ticket = (facts[5], facts[6])
            current_ticket = (row["ticket_authority_generation"], row["ticket_identity"])
            if current_ticket != ("", "") and current_ticket != observed_ticket:
                row["ticket_conflict"] = True
            else:
                row["ticket_authority_generation"], row["ticket_identity"] = observed_ticket

    intervals = (
        ("present_lock_wait_ns", "submission_entry_ns", "present_lock_acquired_ns"),
        ("present_lock_held_ns", "present_lock_acquired_ns",
         "present_lock_release_boundary_ns"),
        ("pre_lifecycle_lock_setup_ns", "present_lock_release_boundary_ns",
         "renderer_lifecycle_lock_attempt_ns"),
        ("renderer_lifecycle_lock_wait_ns", "renderer_lifecycle_lock_attempt_ns",
         "renderer_lifecycle_lock_acquired_ns"),
        ("renderer_lifecycle_lock_held_ns", "renderer_lifecycle_lock_acquired_ns",
         "renderer_lifecycle_lock_released_ns"),
        ("renderer_submit_call_ns", "renderer_submit_entered_ns",
         "renderer_submit_returned_ns"),
        ("post_lifecycle_lock_setup_ns", "renderer_lifecycle_lock_released_ns",
         "present_lock_reacquire_attempt_ns"),
        ("present_lock_reacquire_wait_ns", "present_lock_reacquire_attempt_ns",
         "present_lock_reacquired_ns"),
    )
    rows = []
    for _, row in sorted(attempts.items()):
        for output, start, end in intervals:
            row[output] = row[end] - row[start] if start in row and end in row else ""
        rows.append(row)
    return rows


def build_gpu_command_timing(events):
    """Join source/ticket GPU command links to queue submit and completion polls."""
    links = {}
    commands = {}
    composition_reconciliations = {}
    pq_reconciliations = {}
    completion_polls = {}
    for event in events:
        facts = event["facts"]
        component, operation, reason = event["component"], event["event"], event["reason"]
        if component == 17 and reason in (11, 12) and facts[0]:
            poll = completion_polls.setdefault((facts[5], facts[0]), {})
            if reason == 11:
                poll.setdefault("first_host_poll_ns", event["mono_ns"])
                poll.setdefault("first_poll_result", event["result"])
            else:
                poll.setdefault("first_pending_poll_ns", event["mono_ns"])
                poll.setdefault("first_pending_result", event["result"])
        elif component == 17 and reason == 13 and facts[0]:
            poll = completion_polls.setdefault((facts[4], facts[0]), {})
            poll.update({
                "poll_attempt_count": facts[5],
                "pending_poll_result_count": facts[6],
                "first_host_poll_ns": facts[7],
                "first_pending_poll_ns": facts[8] or "",
                "last_pending_poll_ns": facts[9] or "",
                "maximum_poll_interval_ns": facts[10],
                "poll_summary_observed_ns": event["mono_ns"],
                "poll_summary_result": event["result"],
                "queue_coordinate_packed": facts[11],
            })
        if component == 13 and operation == 4 and reason in (1, 2):
            composition_reconciliations.setdefault(
                (tuple(facts[:3]), facts[10]), event["mono_ns"])
        elif component == 5 and operation == 4 and reason == 1 and facts[11]:
            pq_reconciliations.setdefault((facts[11], facts[10]), event["mono_ns"])
        link = None
        if component == 13 and operation == 12 and reason == 3:
            # Composition link: source, ticket authority/value, timeline token,
            # command instance, output target identity, execution context.
            link = {
                "stage": "VIDEO_GUI_COMPOSITION", "source_epoch": facts[0],
                "source_sequence": facts[1], "timeline_generation": facts[2],
                "ticket_authority_generation": facts[3], "ticket_identity": facts[4],
                "completion_timeline": facts[5], "command_instance": facts[6],
                "execution_context_generation": facts[11],
            }
            key = (facts[11], facts[6])
        elif (component == 5 and
              ((operation == 3 and reason == 0) or (operation == 4 and reason == 1)) and
              facts[9] and facts[11]):
            # PQ graph records carry the immutable ticket, completion token,
            # and exact command instance in their extended fact tuple.
            link = {
                "stage": "PQ_OUTPUT", "source_epoch": facts[0],
                "source_sequence": facts[1], "timeline_generation": facts[2],
                "ticket_authority_generation": facts[8], "ticket_identity": facts[9],
                "completion_timeline": facts[10], "command_instance": facts[11],
                "execution_context_generation": facts[7],
            }
            key = (facts[7], facts[11])
        if link:
            existing = links.get(key)
            if existing and any(existing.get(field) != link[field] for field in (
                    "source_epoch", "source_sequence", "timeline_generation",
                    "ticket_authority_generation", "ticket_identity", "completion_timeline")):
                existing["link_conflict"] = True
            else:
                links.setdefault(key, {**link, "link_conflict": False})

        if component != 4 or not facts[0]:
            continue
        command_key = (facts[3] if operation == 3 else facts[5], facts[0])
        record = commands.setdefault(command_key, {"command_instance": facts[0]})
        if operation == 3:  # VulkanCommandPool queue submit result
            record.update({"submit_ns": event["mono_ns"], "runtime_owner": facts[1],
                           "runtime_generation": facts[2], "execution_context_generation": facts[3],
                           "command_slot": facts[4], "queue_family": facts[5]})
        elif operation == 6 and reason == 2:  # exact Poll() returned PENDING
            record["first_pending_transition_marker_ns"] = event["mono_ns"]
            record["pending_poll_transition_marker_count"] = \
                record.get("pending_poll_transition_marker_count", 0) + 1
            record["completion_timeline"] = facts[3]
        elif operation == 4:  # exact Poll() returned COMPLETE
            record.update({"observed_complete_ns": event["mono_ns"],
                           "completion_timeline": facts[3],
                           "presentation_generation": facts[4],
                           "execution_context_generation": facts[5]})

    rows = []
    linked_commands = set()
    for key, link in links.items():
        command = commands.get(key, {})
        if not command:
            continue
        linked_commands.add(key)
        row = {**link, **command}
        row.update(completion_polls.get(
            (row.get("execution_context_generation", 0), row["command_instance"]), {}))
        # A reason-12 event is deliberately emitted only on the first PENDING transition;
        # only the bounded completion summary reports the actual total poll count.
        row.setdefault("poll_attempt_count", "")
        row.setdefault("pending_poll_result_count", "")
        row.setdefault("maximum_poll_interval_ns", "")
        def optional_timestamp_ns(name):
            value = row.get(name)
            if value is None or value == "":
                return None
            # These fields are monotonic nanoseconds from recorder events. Do not coerce
            # strings: a text/identity value in a timing column is malformed input.
            if isinstance(value, bool) or not isinstance(value, int) or value < 0:
                raise ValueError(
                    f"GPU command {row['command_instance']} has invalid {name} timestamp: "
                    f"{value!r} (expected a non-negative integer nanosecond value)"
                )
            return value

        submit_ns = optional_timestamp_ns("submit_ns")
        complete_ns = optional_timestamp_ns("observed_complete_ns")
        pending_ns = optional_timestamp_ns("last_pending_poll_ns")
        row["token_matches_completion"] = (
            complete_ns is not None and
            row.get("completion_timeline") == link["completion_timeline"])
        row["submit_to_observed_completion_ns"] = (
            complete_ns - submit_ns if submit_ns is not None and complete_ns is not None else "")
        row["last_pending_to_observed_completion_ns"] = (
            complete_ns - pending_ns if pending_ns is not None and complete_ns is not None else "")

        reconcile_ns = (
            composition_reconciliations.get(
                ((link["source_epoch"], link["source_sequence"], link["timeline_generation"]),
                 link["completion_timeline"]))
            if link["stage"] == "VIDEO_GUI_COMPOSITION" else
            pq_reconciliations.get((link["command_instance"], link["completion_timeline"])))
        row["reconciled_ns"] = reconcile_ns if reconcile_ns is not None else ""
        row["observed_completion_to_reconcile_ns"] = (
            reconcile_ns - complete_ns if reconcile_ns is not None and complete_ns is not None else "")
        rows.append(row)

    rows.sort(key=lambda row: (row.get("submit_ns", 0), row["command_instance"]))
    return rows, {"linked_command_count": len(linked_commands),
                  "unlinked_submitted_command_count": sum(
                      "submit_ns" in command and key not in linked_commands
                      for key, command in commands.items())}


def build_cadence_timing_breakdown(pipeline_rows, gpu_command_rows, gpu_timestamp_rows,
                                   queue_gap_rows):
    """Exact-source deadline margins and queue-local GPU timestamps, kept in separate domains."""
    ordered = sorted(((row["scheduler_current_ns"], row) for row in pipeline_rows
                      if row.get("scheduler_current_ns") not in (None, "")),
                     key=lambda item: (item[0], item[1]["source_epoch"],
                                       item[1]["source_sequence"],
                                       item[1]["timeline_generation"]))
    # A source's deadline is the next CURRENT in the same continuous source epoch
    # and RenderManager timeline. Never let a seek/reconfigure or a new recorder
    # source epoch manufacture a deadline for the preceding transaction.
    current_by_domain = defaultdict(list)
    for timestamp, row in ordered:
        domain = (row["source_epoch"], row["timeline_generation"])
        current_by_domain[domain].append((timestamp, row))
    next_current = {}
    for domain_rows in current_by_domain.values():
        for index, (timestamp, row) in enumerate(domain_rows):
            key = (row["source_epoch"], row["source_sequence"],
                   row["timeline_generation"])
            next_current[key] = (domain_rows[index + 1][0]
                                 if index + 1 < len(domain_rows) else "")

    gpu_by_command = {row["command_instance"]: row for row in gpu_timestamp_rows}
    source_commands = defaultdict(list)
    for command in gpu_command_rows:
        key = (command.get("source_epoch"), command.get("source_sequence"),
               command.get("timeline_generation"))
        if all(part not in (None, "") for part in key):
            source_commands[key].append(command)
    queue_gap_by_source = {(row["source_epoch"], row["source_sequence"], row["timeline"]): row
                           for row in queue_gap_rows}

    host_fields = ("scheduler_current_ns", "video_t_ready_ns", "composition_admission_ns",
                   "composition_submit_ns", "composition_complete_ns", "pq_output_submit_ns",
                   "pq_output_complete_ns", "pq_publication_ns", "native_submit_ns",
                   "presented_feedback_ns")
    rows = []
    for frame in pipeline_rows:
        key = (frame["source_epoch"], frame["source_sequence"],
               frame["timeline_generation"])
        deadline = next_current.get(key, "")
        row = {"source_epoch": key[0], "source_sequence": key[1],
               "timeline_generation": key[2], "next_current_ns": deadline,
               "ticket_authority": "", "ticket": "",
               "gpu_clock_calibration": "UNAVAILABLE_IN_CAPTURE",
               "calibration_uncertainty_ns": "", "first_causal_boundary": "",
               "first_deadline_crossing_stage": ""}
        gap = queue_gap_by_source.get(key, {})
        row["eligibility_known_ns"] = gap.get("eligibility_known_ns", "")
        row["owner_action_ns"] = gap.get("owner_action_ns", "")
        row["owner_action_result"] = gap.get("owner_action_result", "")
        row["eligibility_to_owner_action_ns"] = (
            row["owner_action_ns"] - row["eligibility_known_ns"]
            if row["owner_action_ns"] != "" and row["eligibility_known_ns"] != "" else "")
        row["margin_after_eligibility_known_ns"] = (
            deadline - row["eligibility_known_ns"] if deadline != "" and
            row["eligibility_known_ns"] != "" else "")
        row["margin_after_owner_action_ns"] = (
            deadline - row["owner_action_ns"] if deadline != "" and
            row["owner_action_ns"] != "" else "")
        for field in host_fields:
            value = frame.get(field, "")
            row[field] = value
            row[f"margin_after_{field.removesuffix('_ns')}_ns"] = (
                deadline - value if deadline != "" and value != "" else "")
            if (deadline != "" and value != "" and value >= deadline and
                    not row["first_deadline_crossing_stage"]):
                row["first_deadline_crossing_stage"] = field
        row["first_causal_boundary"] = (
            "FIRST_OBSERVED_DEADLINE_CROSSING" if row["first_deadline_crossing_stage"]
            else "NO_HOST_STAGE_CROSSING_OBSERVED" if deadline != ""
            else "NEXT_CURRENT_UNAVAILABLE")
        for stage, prefix in (("VIDEO_GUI_COMPOSITION", "composition"),
                              ("PQ_OUTPUT", "pq")):
            matches = [cmd for cmd in source_commands.get(key, []) if cmd["stage"] == stage]
            if len(matches) != 1:
                row[f"{prefix}_gpu_timestamp_status"] = (
                    "NO_EXACT_COMMAND" if not matches else "AMBIGUOUS_MULTIPLE_COMMANDS")
                for suffix in ("start_ticks", "end_ticks", "queue", "duration_ns",
                               "first_host_poll_ns", "first_pending_poll_ns",
                               "poll_attempt_count", "pending_poll_result_count",
                               "maximum_poll_interval_ns",
                               "host_complete_observed_ns"):
                    row[f"{prefix}_gpu_{suffix}"] = ""
                continue
            command = matches[0]
            row["ticket_authority"] = row["ticket_authority"] or command.get(
                "ticket_authority_generation", "")
            row["ticket"] = row["ticket"] or command.get("ticket_identity", "")
            timestamp = gpu_by_command.get(command["command_instance"], {})
            row[f"{prefix}_gpu_timestamp_status"] = (
                "RAW_QUEUE_DOMAIN_ONLY" if timestamp.get("query_result") == 0
                else "QUERY_UNAVAILABLE")
            row[f"{prefix}_gpu_start_ticks"] = timestamp.get("timestamp_start", "")
            row[f"{prefix}_gpu_end_ticks"] = timestamp.get("timestamp_end", "")
            row[f"{prefix}_gpu_queue"] = ":".join(str(timestamp.get(name, "")) for name in
                                                    ("queue_handle", "queue_family", "queue_index"))
            row[f"{prefix}_gpu_duration_ns"] = timestamp.get("gpu_command_duration_ns", "")
            row[f"{prefix}_gpu_first_host_poll_ns"] = command.get("first_host_poll_ns", "")
            row[f"{prefix}_gpu_first_pending_poll_ns"] = command.get("first_pending_poll_ns", "")
            row[f"{prefix}_gpu_poll_attempt_count"] = command.get("poll_attempt_count", "")
            row[f"{prefix}_gpu_pending_poll_result_count"] = command.get(
                "pending_poll_result_count", "")
            row[f"{prefix}_gpu_maximum_poll_interval_ns"] = command.get(
                "maximum_poll_interval_ns", "")
            row[f"{prefix}_gpu_host_complete_observed_ns"] = command.get(
                "observed_complete_ns", "")
        rows.append(row)
    return rows


def _double_fact(value):
    return struct.unpack("<d", struct.pack("<Q", value))[0]


def build_current_t_reconciliation(events):
    """Decode each PresentRender current-T observation without collapsing repeated opportunities."""
    ordered = sorted(events, key=lambda item: (item["mono_ns"], item["seq"]))
    continuation_events = defaultdict(list)
    normal_continuation_events = defaultdict(list)
    for event in ordered:
        if (event["component"] == 16 and event["event"] == 12 and
                event["reason"] == 240):
            continuation_events[(event["thread"], tuple(event["facts"][:3]))].append(event)
        elif (event["component"] == 16 and event["event"] == 12 and
              event["reason"] == 249):
            normal_continuation_events[(event["thread"], tuple(event["facts"][:3]))].append(event)

    rows = []
    for index, event in enumerate(ordered):
        if (event["component"] != 16 or event["event"] != 12 or
                event["reason"] != 244):
            continue
        facts = event["facts"]
        flags = facts[11]
        status_value = facts[10] & 0xff
        pending_count = facts[10] >> 8
        source = tuple(facts[:3])
        ticket = (facts[3], facts[4])
        producer_source = tuple(facts[5:8])
        producer_ticket = (facts[8], facts[9])
        continuation = next((candidate for candidate in
                             continuation_events.get((event["thread"], source), [])
                             if candidate["mono_ns"] >= event["mono_ns"] and
                             candidate["seq"] > event["seq"]), None)
        normal_continuation = next((candidate for candidate in
                                    normal_continuation_events.get((event["thread"], source), [])
                                    if candidate["mono_ns"] >= event["mono_ns"] and
                                    candidate["seq"] > event["seq"]), None)
        other_guards = ""
        continuation_seq = ""
        continuation_admitted = ""
        current_t_ready_for_continuation = ""
        if continuation:
            continuation_facts = continuation["facts"]
            all_mask = (1 << 28) - 1
            other_mask = all_mask & ~1  # bit 0 is exact CURRENT-T continuation eligibility
            passed, unknown = continuation_facts[5], continuation_facts[7]
            other_guards = int((passed & other_mask) == other_mask and
                               (unknown & other_mask) == 0)
            current_t_ready_for_continuation = int(bool(passed & 1))
            continuation_admitted = int(bool(continuation["result"]))
            continuation_seq = continuation["seq"]

        normal_result = ""
        normal_mask = ""
        normal_invoked = ""
        normal_seq = ""
        normal_classification = ""
        if normal_continuation:
            normal_facts = normal_continuation["facts"]
            normal_result = NORMAL_VIDEO_GUI_CONTINUATION_RESULTS.get(
                normal_continuation["result"], "UNKNOWN")
            normal_mask = normal_facts[5]
            normal_invoked = int(bool(normal_facts[11]))
            normal_seq = normal_continuation["seq"]
            if normal_invoked:
                normal_classification = "NORMAL_EXACT_T_CONTINUATION_INVOKED"
            elif normal_facts[1] and normal_result == "ADMITTED":
                normal_classification = "NORMAL_ADMITTED_WITHOUT_PROGRESSION_RECORD"
            elif normal_facts[1] and normal_result != "ADMITTED":
                normal_classification = f"NORMAL_BLOCKED_{normal_result}"

        attempted = bool(flags & 1)
        exact_before = bool(flags & (1 << 5))
        exact_after = bool(flags & (1 << 6))
        reconciled = bool(flags & (1 << 11))
        classification = "UNCLASSIFIED"
        if (other_guards == 1 and not continuation_admitted and
                (exact_before or exact_after)):
            classification = "B_SYNCHRONOUS_T_BUT_CONTINUATION_NOT_ADMITTED"
        elif (other_guards == 1 and continuation_admitted and
              current_t_ready_for_continuation and (exact_before or exact_after)):
            classification = "B_EXACT_T_CONTINUATION_ADMITTED"
        elif (attempted and status_value == 1 and pending_count > 0 and
              not exact_before and not exact_after):
            classification = "C_GENUINELY_PENDING"
        if normal_classification:
            classification = normal_classification
        rows.append({
            "seq": event["seq"], "mono_ns": event["mono_ns"],
            "thread": event["thread"], "source": ":".join(map(str, source)),
            "ticket_authority_generation": ticket[0], "ticket_identity": ticket[1],
            "producer_source": ":".join(map(str, producer_source)),
            "producer_ticket_authority_generation": producer_ticket[0],
            "producer_ticket_identity": producer_ticket[1],
            "reason": event["result"],
            "reason_detail": CURRENT_T_RECONCILE_REASONS.get(event["result"], "UNKNOWN"),
            "reconcile_status": RECONCILE_STATUSES.get(status_value, "UNKNOWN"),
            "pending_count": pending_count, "attempted": int(attempted),
            "producer_transaction_before": int(bool(flags & (1 << 1))),
            "producer_transaction_after": int(bool(flags & (1 << 2))),
            "graph_submission_before": int(bool(flags & (1 << 3))),
            "graph_submission_after": int(bool(flags & (1 << 4))),
            "exact_t_before": int(exact_before), "exact_t_after": int(exact_after),
            "ticket_validated": int(bool(flags & (1 << 7))),
            "producer_ticket_matches": int(bool(flags & (1 << 8))),
            "current_still_exact": int(bool(flags & (1 << 9))),
            "prepared_candidate_matches": int(bool(flags & (1 << 10))),
            "reconciled_current_t": int(reconciled),
            "current_t_ready_for_continuation": current_t_ready_for_continuation,
            "continuation_admitted": continuation_admitted,
            "continuation_event_seq": continuation_seq,
            "other_continuation_guards_pass": other_guards,
            "normal_continuation_result": normal_result,
            "normal_continuation_passed_mask": normal_mask,
            "normal_continuation_invoked": normal_invoked,
            "normal_continuation_event_seq": normal_seq,
            "classification": classification,
        })
    return rows


def build_scheduler_timing(events):
    """Join scheduler-clock snapshots to exact source T completion records."""
    t_ready = {}
    selections = []
    for event in events:
        facts = event["facts"]
        if (event["component"] == 15 and event["event"] == 12 and
                event["reason"] == 49 and len(facts) >= 9):
            t_ready.setdefault(tuple(facts[6:9]), event["mono_ns"])
        elif (event["component"] == 1 and event["event"] == 2 and
              event["reason"] == 10):
            selections.append(event)

    rows = []
    for index, event in enumerate(selections):
        facts = event["facts"]
        source = tuple(facts[:3])
        selected_ns = event["mono_ns"]
        ready_ns = t_ready.get(source)
        following_ns = selections[index + 1]["mono_ns"] if index + 1 < len(selections) else None
        interval_end = ready_ns if ready_ns is not None else following_ns
        advanced_sources = set()
        if interval_end is not None:
            for later in selections[index + 1:]:
                if later["mono_ns"] > interval_end:
                    break
                advanced_sources.add(tuple(later["facts"][:3]))
        latest = event
        if ready_ns is not None:
            for later in selections[index + 1:]:
                if later["mono_ns"] > ready_ns:
                    break
                latest = later
        latest_source = tuple(latest["facts"][:3])
        same_timeline = latest_source[0] == source[0] and latest_source[2] == source[2]
        rows.append({
            "seq": event["seq"], "selected_mono_ns": selected_ns,
            "source_epoch": source[0], "source_sequence": source[1],
            "timeline_generation": source[2],
            "render_handle": f"{facts[3]}:{facts[4]}",
            "source_pts_clock_units": _double_fact(facts[5]),
            "clock_media_time_clock_units": _double_fact(facts[6]),
            "playback_speed": _double_fact(facts[7]),
            "frame_duration_clock_units": _double_fact(facts[8]),
            "paused": facts[9], "playback_state_generation": facts[10],
            "decision_type": event["result"], "decision_reason": facts[11],
            "t_ready_mono_ns": ready_ns or "",
            "t_ready_state": ("READY_BEFORE_SELECTION" if ready_ns <= selected_ns else
                              "COMPLETED_AFTER_SELECTION") if ready_ns is not None else
                             "NOT_OBSERVED",
            "scheduler_to_t_ns": max(0, ready_ns - selected_ns)
                                 if ready_ns is not None else "",
            "distinct_scheduler_sources_while_waiting": len(advanced_sources),
            "scheduler_source_at_t_ready": ":".join(map(str, latest_source))
                                           if ready_ns is not None else "",
            "scheduler_sequence_distance": (latest_source[1] - source[1]
                                            if ready_ns is not None and same_timeline else ""),
            "scheduler_timeline_matches": int(same_timeline) if ready_ns is not None else "",
        })
    return rows


def build_playback_control(events):
    """Report explicit user pause/play transitions separately from clock state."""
    rows = []
    for event in events:
        if event["component"] != 14 or event["event"] != 12:
            continue
        facts = event["facts"]
        speed_before = facts[2] - (1 << 64) if facts[2] >= (1 << 63) else facts[2]
        speed_after = facts[4] - (1 << 64) if facts[4] >= (1 << 63) else facts[4]
        rows.append({"seq": event["seq"], "mono_ns": event["mono_ns"],
                     "action_id": facts[0], "was_paused": facts[1],
                     "speed_before_micro": speed_before, "is_paused": facts[3],
                     "speed_after_micro": speed_after, "source": "explicit_user_action"})
    return rows


def build_playback_segments(events):
    """Merge explicit applied pause/play boundaries with scheduler observations.

    A control action establishes a state boundary but does not own a video frame. Source and
    media-clock fields therefore remain blank at that boundary until a scheduler snapshot
    independently observes them.
    """
    snapshots = [event for event in events
                 if event["component"] == 1 and event["event"] == 2 and
                 event["reason"] == 10]
    controls = [event for event in events
                if event["component"] == 14 and event["event"] == 12]
    segments = []
    current = None

    timeline = [(event["seq"], "scheduler", event) for event in snapshots]
    timeline += [(event["seq"], "control", event) for event in controls]
    timeline.sort(key=lambda item: item[0])

    def start(state, event, boundary, snapshot=None):
        row = {"state": state, "start_seq": event["seq"],
               "start_mono_ns": event["mono_ns"],
               "start_boundary": boundary, "start_source": "",
               "first_scheduler_source": "", "end_seq": event["seq"],
               "end_mono_ns": event["mono_ns"], "end_source": "",
               "scheduler_snapshot_count": 0, "start_media_clock_units": "",
               "end_media_clock_units": "", "playback_speed": "",
               "boundary": "capture_observation"}
        if snapshot:
            observe(row, snapshot)
        return row

    def observe(row, event):
        facts = event["facts"]
        source = ":".join(map(str, facts[:3]))
        if not row["first_scheduler_source"]:
            row["first_scheduler_source"] = source
            if row["start_boundary"] == "scheduler_snapshot":
                row["start_source"] = source
                row["start_media_clock_units"] = _double_fact(facts[6])
        row["end_seq"] = event["seq"]
        row["end_mono_ns"] = event["mono_ns"]
        row["end_source"] = source
        row["end_media_clock_units"] = _double_fact(facts[6])
        row["playback_speed"] = _double_fact(facts[7])
        row["scheduler_snapshot_count"] += 1

    def close(boundary, event):
        nonlocal current
        current["end_seq"] = event["seq"]
        current["end_mono_ns"] = event["mono_ns"]
        current["boundary"] = boundary
        segments.append(current)

    for _, kind, event in timeline:
        facts = event["facts"]
        next_state = ("paused" if facts[3] else "playing") if kind == "control" else (
            "paused" if facts[9] else "playing")
        if current is None:
            current = start(next_state, event,
                            "explicit_control" if kind == "control" else "scheduler_snapshot",
                            event if kind == "scheduler" else None)
            continue
        if kind == "control":
            # The action's applied state is an exact boundary. Do not attach a frame identity
            # from a different scheduler observation to the action itself.
            if next_state != current["state"]:
                close("explicit_control", event)
                current = start(next_state, event, "explicit_control")
            continue
        if next_state != current["state"]:
            close("first_scheduler_observation_of_state", event)
            current = start(next_state, event, "scheduler_snapshot", event)
        else:
            observe(current, event)
    if current is not None:
        current["boundary"] = "capture_end"
        segments.append(current)
    return segments


def build_latency_summary(rows):
    metrics = ("scheduler_to_t_ns", "video_execution_to_t_ready_ns",
               "t_to_composition_admission_ns",
               "composition_admission_to_submit_ns", "composition_submit_to_complete_ns",
               "composition_complete_to_pq_submit_ns",
               "pq_submit_to_complete_ns", "completion_to_publication_ns",
               "publication_wait_ns", "selection_to_native_submit_ns",
               "publication_to_native_submit_ns",
               "pq_output_complete_to_native_submit_ns", "native_submit_to_presented_ns")
    summary = []
    for metric in metrics:
        values = sorted(row[metric] for row in rows
                        if isinstance(row.get(metric), int))
        if not values:
            summary.append({"stage": metric, "samples": 0, "missing_sources": len(rows),
                            "min_ns": "", "p50_ns": "", "p90_ns": "",
                            "p99_ns": "", "max_ns": ""})
            continue

        def percentile(percent):
            return values[max(0, math.ceil(percent * len(values)) - 1)]

        summary.append({"stage": metric, "samples": len(values),
                        "missing_sources": len(rows) - len(values), "min_ns": values[0],
                        "p50_ns": percentile(0.50), "p90_ns": percentile(0.90),
                        "p99_ns": percentile(0.99), "max_ns": values[-1]})
    return summary


def build_video_producer_hot_path(events):
    """Pair source/ticket spans and attribute libplacebo queue locks only by exact overlap."""
    pending = defaultdict(list)
    rows = []
    queue_events = defaultdict(list)
    signal_tokens = defaultdict(list)
    signal_work_bindings = defaultdict(list)

    def trace_fields(facts):
        return {
            "source_epoch": facts[0], "source_sequence": facts[1],
            "timeline_generation": facts[2], "ticket_authority_generation": facts[3],
            "ticket_identity": facts[4], "slot_index": facts[5],
            "slot_generation": facts[6], "renderer_execution_generation": facts[7],
            "runtime_generation": facts[8], "execution_context_generation": facts[9],
            "target_generation": facts[10], "work_generation": facts[11],
        }

    for event in sorted(events, key=lambda item: (item["mono_ns"], item["seq"])):
        if event["component"] != 15:
            continue
        reason, operation, facts = event["reason"], event["event"], event["facts"]
        if operation in (13, 14):
            # Target/work generation may become known during a span; pair by the
            # immutable source, ticket, slot and runtime/context prefix.
            key = (event["thread"], reason, *facts[:10])
            if operation == 13:
                pending[key].append(event)
                continue
            if not pending[key]:
                continue
            start = pending[key].pop(0)
            start_facts = start["facts"]
            end_facts = facts
            end_identity = trace_fields(end_facts)
            rows.append({
                "record_type": "span", **end_identity,
                "stage": VIDEO_PRODUCER_STAGES.get(reason, f"UNKNOWN_{reason}"),
                "thread": event["thread"], "start_seq": start["seq"],
                "end_seq": event["seq"], "start_ns": start["mono_ns"],
                "end_ns": event["mono_ns"],
                "duration_ns": event["mono_ns"] - start["mono_ns"],
                "result": event["result"], "detail": "",
                "completion_token": "",
            })
        elif reason in (90, 91, 92, 93, 94):
            queue_events[(event["thread"], facts[0], facts[1], facts[2])].append(event)
        elif reason == 100 and operation == 12:
            identity = trace_fields(facts)
            rows.append({
                "record_type": "aggregate", **identity,
                "stage": "RENDERER_LOGGING_TOTAL", "thread": event["thread"],
                "start_seq": "", "end_seq": event["seq"], "start_ns": "",
                "end_ns": event["mono_ns"], "duration_ns": facts[11],
                "result": event["result"], "detail": "synchronous CLog formatting + sink time; result is call count",
                "completion_token": "",
            })
        elif reason == 31 and operation == 12:
            identity = trace_fields(facts)
            signal_tokens[(event["thread"], *facts[:11])].append(event)
            rows.append({
                "record_type": "identity", **identity,
                "stage": "LIBPLACEBO_SIGNAL_BOUND", "thread": event["thread"],
                "start_seq": "", "end_seq": event["seq"], "start_ns": "",
                "end_ns": event["mono_ns"], "duration_ns": "", "result": event["result"],
                "detail": "fact 11 is the timeline semaphore value, not work generation",
                "completion_token": facts[11],
            })
        elif reason == 35 and operation == 12:
            signal_work_bindings[(event["thread"], *facts[:11])].append(event)

    for key, token_events in signal_tokens.items():
        work_events = signal_work_bindings.get(key, [])
        for token_event, work_event in zip(token_events, work_events):
            identity = trace_fields(work_event["facts"])
            rows.append({
                "record_type": "signal_binding", **identity,
                "stage": "LIBPLACEBO_WORK_TO_TIMELINE_SIGNAL", "thread": key[0],
                "start_seq": work_event["seq"], "end_seq": token_event["seq"],
                "start_ns": work_event["mono_ns"], "end_ns": token_event["mono_ns"],
                "duration_ns": "", "result": token_event["result"],
                "detail": "exact renderer work generation paired with libplacebo signal; "
                          "internal Vulkan command instance is not exposed by libplacebo hooks",
                "completion_token": token_event["facts"][11],
            })

    # Queue callbacks have their own thread/queue identity. Their intervals are
    # source-attributed only when enclosed by a same-thread/context source span;
    # the nearest enclosing stage identifies the measured operation.
    def enclosing_source_span(thread, context_generation, start_ns, end_ns):
        matches = [span for span in rows if span["record_type"] == "span"
                   and span["thread"] == thread
                   and span["execution_context_generation"] == context_generation
                   and span["start_ns"] <= start_ns and end_ns <= span["end_ns"]]
        return min(matches, key=lambda span: span["duration_ns"]) if matches else None

    for queue_key, observations in queue_events.items():
        attempts = []
        acquired = []
        mutex_waits = []
        for event in observations:
            if event["reason"] == 93:
                mutex_waits.append(event)
            elif event["reason"] == 94:
                if mutex_waits:
                    begin = mutex_waits.pop(0)
                    exact = enclosing_source_span(queue_key[0], queue_key[1],
                                                  begin["mono_ns"], event["mono_ns"])
                    identity = ({key: exact[key] for key in (
                        "source_epoch", "source_sequence", "timeline_generation",
                        "ticket_authority_generation", "ticket_identity", "slot_index",
                        "slot_generation", "renderer_execution_generation",
                        "runtime_generation", "execution_context_generation",
                        "target_generation", "work_generation")} if exact else {
                            "source_epoch": 0, "source_sequence": 0, "timeline_generation": 0,
                            "ticket_authority_generation": 0, "ticket_identity": 0,
                            "slot_index": 0, "slot_generation": 0,
                            "renderer_execution_generation": 0, "runtime_generation": 0,
                            "execution_context_generation": queue_key[1],
                            "target_generation": 0, "work_generation": 0})
                    rows.append({
                        "record_type": "queue_mutex_wait", **identity,
                        "stage": "VULKAN_QUEUE_MUTEX_ACQUIRE_WAIT", "thread": queue_key[0],
                        "start_seq": begin["seq"], "end_seq": event["seq"],
                        "start_ns": begin["mono_ns"], "end_ns": event["mono_ns"],
                        "duration_ns": event["mono_ns"] - begin["mono_ns"],
                        "result": event["result"],
                        "detail": f"family={queue_key[2]} queue={queue_key[3]}; "
                                  f"source_join={exact['stage'] if exact else 'unjoined'}",
                        "completion_token": "",
                    })
            elif event["reason"] == 90:
                attempts.append(event)
            elif event["reason"] == 91:
                if attempts:
                    begin = attempts.pop(0)
                    acquired.append((begin, event))
                    exact = enclosing_source_span(queue_key[0], queue_key[1],
                                                  begin["mono_ns"], event["mono_ns"])
                identity = ({key: exact[key] for key in (
                    "source_epoch", "source_sequence", "timeline_generation",
                    "ticket_authority_generation", "ticket_identity", "slot_index",
                    "slot_generation", "renderer_execution_generation",
                    "runtime_generation", "execution_context_generation",
                    "target_generation", "work_generation")} if exact else {
                        "source_epoch": 0, "source_sequence": 0, "timeline_generation": 0,
                        "ticket_authority_generation": 0, "ticket_identity": 0,
                        "slot_index": 0, "slot_generation": 0,
                        "renderer_execution_generation": 0, "runtime_generation": 0,
                        "execution_context_generation": queue_key[1],
                        "target_generation": 0, "work_generation": 0})
                rows.append({
                        "record_type": "queue_wait",
                    **identity,
                        "stage": "VULKAN_QUEUE_LOCK_WAIT", "thread": queue_key[0],
                        "start_seq": begin["seq"], "end_seq": event["seq"],
                        "start_ns": begin["mono_ns"], "end_ns": event["mono_ns"],
                        "duration_ns": event["mono_ns"] - begin["mono_ns"],
                        "result": 1, "detail": f"family={queue_key[2]} queue={queue_key[3]}; "
                                  f"source_join={exact['stage'] if exact else 'unjoined'}",
                        "completion_token": "",
                    })
            elif event["reason"] == 92 and acquired:
                begin, lock_event = acquired.pop(0)
                end_ns = event["mono_ns"]
                exact = enclosing_source_span(queue_key[0], queue_key[1],
                                              begin["mono_ns"], end_ns)
                identity = ({key: exact[key] for key in (
                    "source_epoch", "source_sequence", "timeline_generation",
                    "ticket_authority_generation", "ticket_identity", "slot_index",
                    "slot_generation", "renderer_execution_generation",
                    "runtime_generation", "execution_context_generation",
                    "target_generation", "work_generation")} if exact else {
                        "source_epoch": 0, "source_sequence": 0, "timeline_generation": 0,
                        "ticket_authority_generation": 0, "ticket_identity": 0,
                        "slot_index": 0, "slot_generation": 0,
                        "renderer_execution_generation": 0, "runtime_generation": 0,
                        "execution_context_generation": queue_key[1],
                        "target_generation": 0, "work_generation": 0})
                rows.append({
                    "record_type": "queue_held",
                    **identity,
                    "stage": "VULKAN_QUEUE_LOCK_HELD", "thread": queue_key[0],
                    "start_seq": lock_event["seq"], "end_seq": event["seq"],
                    "start_ns": lock_event["mono_ns"], "end_ns": end_ns,
                    "duration_ns": end_ns - lock_event["mono_ns"], "result": 1,
                    "detail": f"family={queue_key[2]} queue={queue_key[3]}; "
                              f"source_join={exact['stage'] if exact else 'unjoined_or_ambiguous'}",
                    "completion_token": "",
                })

    return rows


def build_producer_target_ownership(events):
    """Decode exact producer target transitions and linked capacity snapshots.

    Snapshot membership is joined only by the recorder-local snapshot identity. Reader source,
    work/content/use identity, lifecycle result and preparation ticket are copied verbatim. The
    generic target records do not own a numeric backend completion token; where needed, callers
    must join source/work generation to the exact producer completion event.
    """
    lifecycle_rows = []
    summaries = {}
    entries = defaultdict(list)
    readers = defaultdict(list)
    for event in sorted(events, key=lambda row: (row["mono_ns"], row["seq"])):
        if event["component"] != 15 or event["reason"] not in PRODUCER_TARGET_REASONS:
            continue
        facts = event["facts"]
        reason = event["reason"]
        base = {"seq": event["seq"], "mono_ns": event["mono_ns"],
                "event": EVENTS.get(event["event"], "unknown"),
                "reason": PRODUCER_TARGET_REASONS[reason], "reason_code": reason,
                "result": event["result"], "facts": ":".join(str(value) for value in facts)}
        if reason == 40:
            snapshot = facts[0]
            row = {**base, "record_type": "capacity_snapshot", "snapshot_identity": snapshot,
                   "pool_identity": facts[1], "pool_capacity": facts[2],
                   "entry_count": facts[3], "attempt_source": f"{facts[4]}:{facts[5]}:{facts[6]}",
                   "attempt_ticket_authority": facts[7], "attempt_ticket": facts[8],
                   "attempt_slot": facts[9], "attempt_slot_generation": facts[10],
                   "attempt_target_generation": facts[11]}
            summaries[snapshot] = row
            lifecycle_rows.append(row)
        elif reason == 41:
            snapshot = facts[0]
            row = {**base, "record_type": "capacity_entry", "snapshot_identity": snapshot,
                   "pool_identity": facts[1], "entry_index": facts[2],
                   "pool_state": PRODUCER_TARGET_STATES.get(facts[3], f"UNKNOWN_{facts[3]}"),
                   "target_generation": facts[4], "execution_context_generation": facts[5],
                   "source": f"{facts[6]}:{facts[7]}:{facts[8]}",
                   "slot": facts[9], "slot_generation": facts[10], "work_generation": facts[11],
                   "borrow_count": event["result"]}
            entries[snapshot].append(row)
            lifecycle_rows.append(row)
        elif reason == 42:
            snapshot = facts[0]
            reader_type = PRODUCER_READER_TYPES.get(facts[3], f"UNKNOWN_{facts[3]}")
            row = {**base, "record_type": "capacity_reader", "snapshot_identity": snapshot,
                   "pool_identity": facts[1], "entry_index": facts[2],
                   "reader_type": reader_type, "source": f"{facts[4]}:{facts[5]}:{facts[6]}",
                   "work_generation": facts[7], "content_generation": facts[8],
                   "reader_generation": facts[9], "reader_state": event["result"],
                   "ticket_authority_generation": facts[10] if facts[3] == 3 else "",
                   "ticket_identity": facts[11] if facts[3] == 3 else ""}
            readers[snapshot].append(row)
            lifecycle_rows.append(row)
        else:
            row = {**base, "record_type": "transition", "snapshot_identity": "",
                   "pool_identity": facts[0], "entry_index": facts[1],
                   "previous_state": PRODUCER_TARGET_STATES.get(facts[2], f"UNKNOWN_{facts[2]}"),
                   "next_state": PRODUCER_TARGET_STATES.get(facts[3], f"UNKNOWN_{facts[3]}"),
                   "target_generation": facts[4], "execution_context_generation": facts[5],
                   "source": f"{facts[6]}:{facts[7]}:{facts[8]}",
                   "slot": facts[9], "slot_generation": facts[10],
                   "work_generation": facts[11],
                   "outstanding_use_count": event["result"]}
            if reason == 48:
                row.update({"record_type": "reservation_result",
                            "source": f"{facts[0]}:{facts[1]}:{facts[2]}",
                            "ticket_authority_generation": facts[3],
                            "ticket_identity": facts[4], "slot": facts[5],
                            "slot_generation": facts[6], "renderer_execution_generation": facts[7],
                            "runtime_generation": facts[8],
                            "execution_context_generation": facts[9],
                            "target_generation": facts[10], "work_generation": facts[11]})
            lifecycle_rows.append(row)

    capacity_rows = []
    for snapshot, summary in sorted(summaries.items(), key=lambda item: item[1]["seq"]):
        snapshot_entries = entries.get(snapshot, [])
        snapshot_readers = readers.get(snapshot, [])
        for entry in snapshot_entries:
            matched = [reader for reader in snapshot_readers
                       if reader["entry_index"] == entry["entry_index"]]
            if not matched:
                capacity_rows.append({
                    "snapshot_identity": snapshot, "snapshot_seq": summary["seq"],
                    "pool_identity": summary["pool_identity"],
                    "attempt_source": summary["attempt_source"],
                    "attempt_ticket_authority": summary["attempt_ticket_authority"],
                    "attempt_ticket": summary["attempt_ticket"],
                    "entry_index": entry["entry_index"], "pool_state": entry["pool_state"],
                    "target_generation": entry["target_generation"],
                    "execution_context_generation": entry["execution_context_generation"],
                    "held_source": entry["source"], "slot": entry["slot"],
                    "slot_generation": entry["slot_generation"],
                    "work_generation": entry["work_generation"],
                    "borrow_count": entry["borrow_count"],
                    "reader_type": "NO_READER_RECORD", "reader_source": "",
                    "reader_generation": "", "reader_state": "",
                    "ticket_authority_generation": "", "ticket_identity": "",
                    "join_quality": "EXACT_SNAPSHOT_ENTRY_NO_READER"})
            for reader in matched:
                capacity_rows.append({
                    "snapshot_identity": snapshot, "snapshot_seq": summary["seq"],
                    "pool_identity": summary["pool_identity"],
                    "attempt_source": summary["attempt_source"],
                    "attempt_ticket_authority": summary["attempt_ticket_authority"],
                    "attempt_ticket": summary["attempt_ticket"],
                    "entry_index": entry["entry_index"], "pool_state": entry["pool_state"],
                    "target_generation": entry["target_generation"],
                    "execution_context_generation": entry["execution_context_generation"],
                    "held_source": entry["source"], "slot": entry["slot"],
                    "slot_generation": entry["slot_generation"],
                    "work_generation": entry["work_generation"],
                    "borrow_count": entry["borrow_count"],
                    "reader_type": reader["reader_type"], "reader_source": reader["source"],
                    "reader_generation": reader["reader_generation"],
                    "reader_state": reader["reader_state"],
                    "ticket_authority_generation": reader["ticket_authority_generation"],
                    "ticket_identity": reader["ticket_identity"],
                    "join_quality": "EXACT_SNAPSHOT_ENTRY_READER"})
    return lifecycle_rows, capacity_rows


def build_video_producer_stage_summary(rows):
    stages = defaultdict(list)
    for row in rows:
        if (isinstance(row.get("duration_ns"), int) and row.get("source_epoch") and
                row.get("ticket_identity")):
            stages[row["stage"]].append(row["duration_ns"])
    output = []
    for stage, durations in sorted(stages.items()):
        values = sorted(durations)

        def percentile(percent):
            return values[max(0, math.ceil(percent * len(values)) - 1)]

        output.append({"stage": stage, "samples": len(values), "min_ns": values[0],
                       "p50_ns": percentile(0.50), "p90_ns": percentile(0.90),
                       "p99_ns": percentile(0.99), "max_ns": values[-1]})
    return output


def build_video_producer_submission_reconciliation(submission_rows, producer_rows):
    """Compare exact source/ticket producer spans with RenderManager's outer call interval."""
    identity_fields = (
        "source_epoch", "source_sequence", "timeline_generation",
        "ticket_authority_generation", "ticket_identity", "slot_index", "slot_generation",
    )
    span_rows = [row for row in producer_rows if row.get("record_type") == "span"]
    aggregate_rows = [row for row in producer_rows if row.get("record_type") == "aggregate"]
    output = []

    def union_duration(intervals):
        merged = []
        for start, end in sorted(intervals):
            if not merged or start > merged[-1][1]:
                merged.append([start, end])
            else:
                merged[-1][1] = max(merged[-1][1], end)
        return sum(end - start for start, end in merged), merged

    for submission in submission_rows:
        start = submission.get("renderer_submit_entered_ns")
        end = submission.get("renderer_submit_returned_ns")
        if not isinstance(start, int) or not isinstance(end, int) or end < start:
            continue
        key = tuple(submission.get(field, "") for field in identity_fields)
        matching = [row for row in span_rows
                    if tuple(row.get(field, "") for field in identity_fields) == key]
        inside = [row for row in matching
                  if isinstance(row.get("start_ns"), int) and
                  isinstance(row.get("end_ns"), int) and
                  row["start_ns"] >= start and row["end_ns"] <= end]
        covered, merged = union_duration([(row["start_ns"], row["end_ns"]) for row in inside])
        graph_span = next((row for row in inside if row["stage"] == "RENDERER_GRAPH_SUBMIT"), None)
        stages = defaultdict(list)
        for row in inside:
            stages[row["stage"]].append(row["duration_ns"])
        logs = [row for row in aggregate_rows
                if tuple(row.get(field, "") for field in identity_fields) == key]
        log_ns = sum(row["duration_ns"] for row in logs)
        log_count = sum(row["result"] for row in logs)
        reserve = stages.get("TARGET_RECLAIM_AND_RESERVE", [])
        target_realize = [row for row in inside if row["stage"] == "TARGET_REALIZE"]
        target_realize_succeeded = any(row["result"] == 0 for row in target_realize)
        reserve_succeeded = any(row["result"] == 0
                                for row in inside
                                if row["stage"] == "TARGET_RECLAIM_AND_RESERVE")
        output.append({
            **{field: submission.get(field, "") for field in identity_fields},
            "renderer_execution_generation": submission.get("renderer_execution_generation", ""),
            "runtime_generation": submission.get("runtime_generation", ""),
            "execution_context_generation": submission.get("execution_context_generation", ""),
            "outer_submit_ns": end - start,
            "graph_submit_ns": graph_span["duration_ns"] if graph_span else "",
            "instrumented_union_ns": covered,
            "uncovered_outer_ns": max(0, end - start - covered),
            "uncovered_before_first_span_ns": merged[0][0] - start if merged else end - start,
            "uncovered_between_spans_ns": sum(max(0, right[0] - left[1])
                                               for left, right in zip(merged, merged[1:])),
            "uncovered_after_last_span_ns": end - merged[-1][1] if merged else 0,
            "target_resource_disposition": "CREATED" if target_realize_succeeded else
                                           "REUSED_EXISTING" if reserve_succeeded and
                                           not target_realize else
                                           "FAILED_OR_UNAVAILABLE" if reserve else "NOT_OBSERVED",
            "synchronous_log_count": log_count,
            "synchronous_log_ns": log_ns,
            "import_ns": sum(stages.get("DECODED_FRAME_IMPORT", [])),
            "target_reserve_ns": sum(reserve),
            "target_realize_ns": sum(stages.get("TARGET_REALIZE", [])),
            "semaphore_create_ns": sum(stages.get("TIMELINE_SEMAPHORE_CREATE", [])),
            "libplacebo_renderer_create_ns": sum(stages.get("LIBPLACEBO_RENDERER_CREATE", [])),
            "libplacebo_renderer_create_count": len(stages.get("LIBPLACEBO_RENDERER_CREATE", [])),
            "libplacebo_renderer_reuse_count": len(stages.get("LIBPLACEBO_RENDERER_REUSE", [])),
            "executor_source_target_params_ns": sum(stages.get("EXECUTOR_SOURCE_TARGET_PARAMS", [])),
            "render_mutex_wait_ns": sum(stages.get("RENDER_MUTEX_WAIT", [])),
            "pl_render_image_ns": sum(stages.get("PL_RENDER_IMAGE", [])),
            "pl_gpu_flush_ns": sum(stages.get("PL_GPU_FLUSH", [])),
            "span_count": len(inside),
        })
    return output


def write_pq_pending_composition_reports(events, outdir):
    selected = [e for e in events if e["component"] == 23]
    chain_rows = []
    by_invocation = defaultdict(list)
    invocation_ordinals = defaultdict(int)
    for event in selected:
        facts = event["facts"]
        invocation = facts[0] if facts else 0
        invocation_ordinals[invocation] += 1
        by_invocation[invocation].append(event)
        chain_rows.append({
            "invocation_id": invocation, "ordinal": invocation_ordinals[invocation],
            "opportunity_id": facts[1] if len(facts) > 1 else 0,
            "mono_ns": event["mono_ns"],
            "transition": PQ_GUI_RECONCILE_REASONS.get(event["reason"], "UNKNOWN"),
            "event": EVENTS.get(event["event"], "unknown"),
            "result": event["result"], "facts": ":".join(str(v) for v in facts),
        })

    rows = []
    for invocation, records in by_invocation.items():
        entry = next((e for e in records if e["reason"] == 1), records[0])
        f = entry["facts"]
        row = {
            "invocation_id": invocation, "opportunity_id": f[1] if len(f) > 1 else 0,
            "timestamp_ns": entry["mono_ns"],
            "coordinator_before": f[2] if len(f) > 2 else "",
            "pending_composition": f[3] if len(f) > 3 else "",
            "pool_generation": f[4] if len(f) > 4 else "",
            "slot": f[5] if len(f) > 5 else "",
            "slot_generation": f[6] if len(f) > 6 else "",
            "target_generation": f[7] if len(f) > 7 else "",
            "execution_context_generation": f[8] if len(f) > 8 else "",
            "execution_context_expected": f[8] if len(f) > 8 else "",
            "producer_token": f[9] if len(f) > 9 else "",
            "producer_dependency_token": f[10] if len(f) > 10 else "",
            "pending_pq_submitted_before": f[11] if len(f) > 11 else "",
            "candidate_expected": "", "candidate_observed": "",
            "runtime_generation_expected": "", "runtime_generation_observed": "",
            "execution_context_observed": "",
            "source_identity": "", "work_ticket": "",
            "pending_source_identity": "", "pending_work_ticket": "",
            "pending_composition_target": "", "pending_producer_token": "",
            "source_composition_target": "", "source_ticket_authority": "",
            "capacity_blocker": "", "capacity_publication_identity": "",
            "capacity_publication_token": "", "capacity_executor_identity": "",
            "capacity_executor_token": "",
            "output_pool_generation": "", "output_slot": "",
            "output_slot_generation": "", "output_target_generation": "",
            "composition_executor_before": "", "composition_executor_after": "",
            "pq_executor_before": "", "pending_composition_valid": "",
            "pending_lease_valid": "",
            "composition_reconcile_result": "", "pending_pq_submitted_after": "",
            "pq_execution_capacity": "", "execute_attempted": "",
            "execute_result": "", "pq_publication_exists": "",
            "pq_publication_handle": "", "publication_match": "",
            "first_failed_publication_predicate": "", "release_attempted": "",
            "release_result": "", "dependent_reads_before_release": "",
            "dependent_reads_after_release": "", "rearm_attempted": "",
            "rearm_result": "",
            "coordinator_after": "", "blocker": "", "next_legal_edge": "",
            "immediately_available": "", "async_dependency_type": "",
            "async_dependency_identity": "",
        }
        for event in records:
            x = event["facts"]
            reason = event["reason"]
            if reason == 10:
                row.update(composition_executor_before=x[2],
                           pq_executor_before=x[3],
                           pq_publication_exists=x[4],
                           pending_composition_valid=x[5],
                           pending_lease_valid=x[6])
            elif reason == 2:
                row.update(composition_executor_before=x[2],
                           composition_reconcile_result=event["result"],
                           composition_executor_after=x[5], async_dependency_type=("GPU_TIMELINE" if x[10] else ""),
                           async_dependency_identity=x[7] if x[10] else "",
                           next_legal_edge=("GPU_COMPLETION_RECONCILE" if x[10] else "OWNER_RECONCILE"))
            elif reason == 3:
                row.update(pq_execution_capacity=x[3],
                           blocker=PQ_CAPACITY_BLOCKERS.get(x[4], f"ENUM_{x[4]}"),
                           pending_pq_submitted_after=x[2])
            elif reason == 4:
                row.update(execute_attempted=1, execute_result=event["result"],
                           pending_pq_submitted_after=x[11])
            elif reason == 5:
                blocker_code = x[2]
                blocker = PQ_RECONCILE_BLOCKERS.get(blocker_code, f"ENUM_{blocker_code}")
                if blocker_code == 10:
                    capacity_blocker = PQ_CAPACITY_BLOCKERS.get(x[5], f"ENUM_{x[5]}")
                    held_token = (row["capacity_executor_token"] if row["capacity_executor_token"]
                                  else row["capacity_publication_token"])
                    row.update(blocker=f"PQ_CAPACITY_{capacity_blocker}",
                               next_legal_edge="EXACT_PQ_OUTPUT_RESOURCE_RETIREMENT",
                               immediately_available=0,
                               async_dependency_type="PQ_OUTPUT_COMPLETION_OR_RELEASE",
                               async_dependency_identity=held_token or "UNAVAILABLE")
                elif blocker_code == 11:
                    row.update(blocker=f"{blocker}_{PQ_PUBLICATION_FAILURES.get(x[3], f'ENUM_{x[3]}')}",
                               next_legal_edge="NEW_EXACT_MATCHING_PQ_PUBLICATION",
                               immediately_available=0,
                               async_dependency_type="NONE_ESTABLISHED",
                               async_dependency_identity="UNAVAILABLE")
                else:
                    row.update(blocker=blocker, next_legal_edge="TRANSACTION_REBUILD_OR_FAILURE_HANDLING",
                               immediately_available=0,
                               async_dependency_type="NONE_ESTABLISHED",
                               async_dependency_identity="NONE")
            elif reason == 6:
                row.update(pq_publication_exists=x[2], publication_match=x[3] == 0,
                           first_failed_publication_predicate=PQ_PUBLICATION_FAILURES.get(
                               x[3], f"ENUM_{x[3]}"), work_ticket=x[9])
                row.update(candidate_expected=x[4], candidate_observed=x[5],
                           runtime_generation_expected=x[6], runtime_generation_observed=x[7],
                           source_identity=f"{x[10]}:{x[11]}" if len(x) > 11 else "")
            elif reason == 7:
                row.update(release_attempted=x[2], release_result=event["result"],
                           dependent_reads_before_release=x[7],
                           dependent_reads_after_release=x[8])
            elif reason == 8:
                row.update(rearm_attempted=x[2], rearm_result=event["result"])
            elif reason == 9:
                row.update(coordinator_after=x[3], next_legal_edge=x[4])
            elif reason == 11:
                row.update(output_pool_generation=x[2], output_slot=x[3],
                           output_slot_generation=x[4], output_target_generation=x[5],
                           pq_publication_handle=f"{x[2]}:{x[3]}:{x[4]}:{x[5]}",
                           source_identity=(f"{row['source_identity']}:{x[6]}"
                                            if row["source_identity"] else f"0:0:{x[6]}"),
                           runtime_generation_observed=x[7],
                           execution_context_observed=f"{x[8]}:{x[9]}:{x[10]}")
            elif reason == 12:
                row.update(source_composition_target=f"{x[2]}:{x[3]}:{x[4]}:{x[5]}",
                           source_identity=f"{x[6]}:{x[7]}:{x[8]}",
                           source_ticket_authority=x[9], work_ticket=x[10])
            elif reason == 13:
                row.update(capacity_blocker=PQ_CAPACITY_BLOCKERS.get(x[2], f"ENUM_{x[2]}"),
                           capacity_publication_identity=f"{x[3]}:{x[4]}:{x[5]}:{x[6]}",
                           capacity_publication_token=x[7],
                           capacity_executor_identity=f"{x[8]}:{x[9]}:{x[10]}",
                           capacity_executor_token=x[11])
            elif reason == 14:
                row.update(pending_composition_target=f"{x[2]}:{x[3]}:{x[4]}:{x[5]}",
                           pending_source_identity=f"{x[6]}:{x[7]}:{x[8]}",
                           pending_work_ticket=f"{x[9]}:{x[10]}",
                           pending_producer_token=x[11])
        rows.append(row)

    columns = ["invocation_id", "opportunity_id", "timestamp_ns", "pending_composition",
               "pool_generation", "slot", "slot_generation", "target_generation",
               "execution_context_generation", "producer_token", "producer_dependency_token",
               "candidate_expected", "candidate_observed", "runtime_generation_expected",
               "runtime_generation_observed", "execution_context_expected",
               "execution_context_observed", "source_identity", "work_ticket",
               "pending_source_identity", "pending_work_ticket",
               "pending_composition_target", "pending_producer_token",
               "source_composition_target", "source_ticket_authority",
               "capacity_blocker", "capacity_publication_identity",
               "capacity_publication_token", "capacity_executor_identity",
               "capacity_executor_token",
               "output_pool_generation", "output_slot", "output_slot_generation",
               "output_target_generation",
               "composition_executor_before", "composition_executor_after",
               "pq_executor_before", "pending_composition_valid", "pending_lease_valid",
               "composition_reconcile_result", "pending_pq_submitted_before",
               "pending_pq_submitted_after", "pq_execution_capacity", "execute_attempted",
               "execute_result", "pq_publication_exists", "pq_publication_handle",
               "publication_match", "first_failed_publication_predicate", "release_attempted",
               "release_result", "dependent_reads_before_release",
               "dependent_reads_after_release", "rearm_attempted", "rearm_result",
               "coordinator_before",
               "coordinator_after", "blocker", "next_legal_edge", "immediately_available",
               "async_dependency_type", "async_dependency_identity"]
    write_csv(outdir / "pq_pending_composition_reconcile.csv", rows, columns)
    write_csv(outdir / "pq_pending_composition_chain.csv", chain_rows,
              ["invocation_id", "ordinal", "opportunity_id", "mono_ns", "transition",
               "event", "result", "facts"])


def build_sdr_output_to_present_reports(events, outdir=None):
    """Join SDR output executor, publication and native presentation by exact target handle."""
    output_events = [e for e in events if e["component"] == 24]
    chain_rows = []
    summary = {}
    ordinals = defaultdict(int)
    composition_decisions = []
    publication_contexts = defaultdict(list)
    video_input_resolution = defaultdict(list)
    video_input_transfers = defaultdict(list)

    for event in events:
        facts = event["facts"]
        if (event["component"] == 16 and event["reason"] == 245 and len(facts) >= 12):
            composition_decisions.append({
                "seq": event["seq"], "mono_ns": event["mono_ns"],
                "transaction_identity": facts[0], "owner_opportunity_identity": facts[1],
                "source": f"{facts[2]}:{facts[3]}:{facts[4]}",
                "ticket_authority_generation": facts[5], "ticket_value": facts[6],
                "video_expected": bool(facts[7]), "requested_mode": facts[8],
                "effective_mode": facts[9],
                "decision": COMPOSITION_START_DECISIONS.get(event["result"],
                                                            f"ENUM_{event['result']}"),
                "coordinator_state_before": facts[10],
                "exact_video_publication_present": bool(facts[11]),
            })
        elif (event["component"] == 16 and event["reason"] == 246 and len(facts) >= 12):
            video_input_resolution[facts[0]].append({
                "resolution_seq": event["seq"], "resolution_ns": event["mono_ns"],
                "runtime_owner": facts[1], "runtime_generation": facts[2],
                "current_source": f"{facts[3]}:{facts[4]}:{facts[5]}",
                "ticket_authority_generation": facts[6], "ticket_value": facts[7],
                "exact_t_target_generation": facts[8],
                "exact_t_image_generation": facts[9],
                "target_generation": facts[10], "execution_context_generation": facts[11],
            })
        elif (event["component"] == 16 and event["reason"] == 248 and len(facts) >= 12):
            matches = video_input_resolution[facts[0]]
            if not matches:
                matches.append({"resolution_seq": "", "resolution_ns": ""})
            matches[-1].update({
                "state_seq": event["seq"], "state_ns": event["mono_ns"],
                "video_expected": bool(facts[1]), "current": bool(facts[2]),
                "ticket_valid": bool(facts[3]), "exact_completed_t": bool(facts[4]),
                "frame_resolved": bool(facts[5]),
                "resolution_reason": VIDEO_FRAME_RESOLUTION_REASONS.get(
                    event["result"], f"ENUM_{event['result']}"),
                "coordinator_state": facts[6], "composition_graph": bool(facts[7]),
                "video_graph": bool(facts[8]), "runtime_active": bool(facts[9]),
                "state_target_generation": facts[10], "state_runtime_generation": facts[11],
            })
        elif (event["component"] == 16 and event["reason"] == 247 and len(facts) >= 12):
            video_input_transfers[facts[0]].append({
                "transfer_seq": event["seq"], "transfer_ns": event["mono_ns"],
                "runtime_owner": facts[1], "runtime_generation": facts[2],
                "video_expected": bool(facts[3]), "old_frame_present": bool(facts[4]),
                "old_source": f"{facts[5]}:{facts[6]}:{facts[7]}",
                "new_frame_accepted": event["result"] == 1,
                "new_frame_present": bool(facts[8]),
                "new_source": f"{facts[9]}:{facts[10]}:{facts[11]}",
            })
        elif (event["component"] == 24 and event["reason"] == 17 and len(facts) >= 12):
            handle = tuple(facts[2:6])
            publication_contexts[handle].append({
                "transaction_identity": facts[0], "owner_opportunity_identity": facts[1],
                "video_expected": bool(facts[7]), "composition_decision":
                    COMPOSITION_START_DECISIONS.get(facts[8], f"ENUM_{facts[8]}"),
                "effective_mode": facts[9], "completion_token": facts[10],
                "gui_content_generation": facts[11],
            })

    def input_context(opportunity):
        if not opportunity:
            return {}, {}
        resolutions = video_input_resolution.get(opportunity, [])
        transfers = video_input_transfers.get(opportunity, [])
        return (resolutions[-1] if resolutions else {},
                transfers[-1] if transfers else {})

    for decision in composition_decisions:
        resolution, transfer = input_context(decision["owner_opportunity_identity"])
        decision.update({
            "input_resolution_reason": resolution.get("resolution_reason", "UNJOINED"),
            "input_current_source": resolution.get("current_source", ""),
            "input_ticket_authority_generation": resolution.get(
                "ticket_authority_generation", ""),
            "input_ticket_value": resolution.get("ticket_value", ""),
            "input_ticket_valid": resolution.get("ticket_valid", ""),
            "input_exact_completed_t": resolution.get("exact_completed_t", ""),
            "input_frame_resolved": resolution.get("frame_resolved", ""),
            "input_old_source": transfer.get("old_source", ""),
            "input_new_frame_accepted": transfer.get("new_frame_accepted", ""),
        })
    for contexts in publication_contexts.values():
        for context in contexts:
            resolution, transfer = input_context(context["owner_opportunity_identity"])
            context.update({
                "input_resolution_reason": resolution.get("resolution_reason", "UNJOINED"),
                "input_current_source": resolution.get("current_source", ""),
            "input_ticket_authority_generation": resolution.get(
                "ticket_authority_generation", ""),
            "input_ticket_value": resolution.get("ticket_value", ""),
                "input_ticket_valid": resolution.get("ticket_valid", ""),
                "input_exact_completed_t": resolution.get("exact_completed_t", ""),
                "input_frame_resolved": resolution.get("frame_resolved", ""),
                "input_old_source": transfer.get("old_source", ""),
                "input_new_frame_accepted": transfer.get("new_frame_accepted", ""),
            })

    def target_key(facts, start):
        if len(facts) < start + 4:
            return None
        return tuple(facts[start:start + 4])

    for event in output_events:
        facts = event["facts"]
        reason = event["reason"]
        transition = SDR_OUTPUT_REASONS.get(reason, f"REASON_{reason}")
        key_offset = {6: 8, 7: 6, 8: 2, 9: 4, 10: 3, 11: 5, 14: 4,
                      16: 0, 17: 2}.get(reason)
        event_key = target_key(facts, key_offset) if key_offset is not None else None
        opportunity_id = facts[1] if reason in (6, 7, 11, 17) and len(facts) > 1 else (
            facts[0] if facts else 0)
        # Lifecycle transitions belong to the immutable target identity, even when
        # submission and later host reconciliation occur in different owner calls.
        ordinal_key = event_key if event_key is not None else ("unknown", event["seq"])
        ordinals[ordinal_key] += 1
        chain_rows.append({
            "seq": event["seq"], "mono_ns": event["mono_ns"],
            "opportunity_id": opportunity_id,
            "origin_opportunity_id": facts[0] if facts else 0,
            "ordinal": ordinals[ordinal_key],
            "output_transaction_id": facts[0] if reason == 17 else
                                     facts[2] if reason in (6, 7, 11) and len(facts) > 2 else "",
            "output_identity": ":".join(str(v) for v in event_key or ()),
            "component_function": transition,
            "state_before": facts[3] if len(facts) > 3 else "",
            "attempted_edge": transition, "result": event["result"],
            "state_after": facts[6] if reason == 6 and len(facts) > 6
                           else facts[4] if reason == 11 and len(facts) > 4
                           else "",
            "blocker": "", "next_legal_edge": "",
            "immediately_available": "", "async_dependency_type": "",
            "async_dependency_identity": "",
            "facts": ":".join(str(v) for v in facts),
        })
        chain_row = chain_rows[-1]
        if reason == 11:
            chain_row.update(blocker="NONE", next_legal_edge="HOST_RECONCILE_OR_COMPLETION",
                             immediately_available="NO", async_dependency_type="GPU_COMPLETION",
                             async_dependency_identity=(f"completionToken={facts[9]}"
                                                        if len(facts) > 9 else "unavailable"))
        elif reason == 6:
            if len(facts) > 7 and facts[5] == 0:
                chain_row.update(blocker="OUTPUT_GPU_COMPLETION_PENDING",
                                 next_legal_edge="RECONCILE_AFTER_GPU_COMPLETION",
                                 immediately_available="NO",
                                 async_dependency_type="GPU_COMPLETION",
                                 async_dependency_identity=f"completionToken={facts[7]}")
            elif event["result"] == 2:
                chain_row.update(blocker="NONE", next_legal_edge="TAKE_COMPLETED",
                                 immediately_available="YES",
                                 async_dependency_type="NONE", async_dependency_identity="")
            else:
                chain_row.update(blocker=f"EXECUTOR_RESULT_{event['result']}",
                                 next_legal_edge="EXECUTOR_STATE_TRANSITION",
                                 immediately_available="UNKNOWN",
                                 async_dependency_type="SEE_POLL_RESULT",
                                 async_dependency_identity=(f"command={facts[2]};token={facts[7]}"
                                                            if len(facts) > 7 else "unavailable"))
        elif reason == 7:
            taken = bool(len(facts) > 4 and facts[4])
            chain_row.update(blocker="NONE" if taken else "COMPLETED_OUTPUT_ABSENT",
                             next_legal_edge="PUBLISH_OUTPUT" if taken else "RECONCILE_OUTPUT",
                             immediately_available="YES" if taken else "NO",
                             async_dependency_type="NONE" if taken else "PRODUCER_OR_EXECUTOR",
                             async_dependency_identity="")
        elif reason == 8:
            published = bool(len(facts) > 11 and (facts[11] >> 32))
            chain_row.update(blocker="NONE" if published else
                             ("COMPLETED_OUTPUT_INVALID" if len(facts) > 10 and not facts[10]
                              else "PUBLICATION_OWNERSHIP_BLOCKED"),
                             next_legal_edge="PRESENTATION_ADMISSION" if published else
                             "RELEASE_PUBLICATION_READER_OR_RECONCILE",
                             immediately_available="YES" if published else "NO",
                             async_dependency_type="NONE" if published else "PUBLICATION_READER",
                             async_dependency_identity=(f"readerCount={facts[11] & 0xffffffff}"
                                                        if len(facts) > 11 and not published else ""))
        elif reason == 9:
            gate = facts[1] if len(facts) > 1 else 0
            decisions = {1: ("PRESENTATION_OBJECT_MISSING", "RECREATE_PRESENTATION_COORDINATOR"),
                         2: ("SDR_OUTPUT_GRAPH_MISSING", "RESTORE_OUTPUT_GRAPH"),
                         3: ("WAYLAND_TARGET_MISSING", "RESTORE_WAYLAND_TARGET"),
                         4: ("NO_CURRENT_PUBLICATION", "WAIT_FOR_OUTPUT_PUBLICATION"),
                         5: ("NO_PRESENTATION_COORDINATOR", "RESTORE_PRESENTATION_COORDINATOR"),
                         6: ("COORDINATOR_PENDING", "RECONCILE_PRESENTATION"),
                         7: ("DRAIN_HAS_NO_ACCEPTED_REQUEST", "NORMAL_PRESENTATION_ADMISSION"),
                         8: ("OUTPUT_ALREADY_PRESENTED", "WAIT_FOR_NEW_OUTPUT"),
                         9: ("DISPATCHED_TO_COORDINATOR", "COORDINATOR_PRESENT"),
                         10: ("FOUNDATION_MISSING", "RESTORE_FOUNDATION")}
            blocker, edge = decisions.get(gate, (f"PRESENT_DECISION_{gate}", "SEE_COORDINATOR"))
            chain_row.update(blocker=blocker, next_legal_edge=edge,
                             immediately_available="YES" if gate == 9 else "NO",
                             async_dependency_type="COORDINATOR_OR_OUTPUT",
                             async_dependency_identity="see joined presentation event")
        elif reason == 14:
            invoked = bool(event["event"] == 12 and len(facts) > 11 and
                           (facts[11] & (1 << 4)))
            if invoked:
                disposition = event["result"]
                if disposition == 1:  # VulkanNativePresentationDisposition::SUBMITTED
                    chain_row.update(blocker="NONE", next_legal_edge="WAYLAND_FEEDBACK_OR_RELEASE",
                                     immediately_available="NO",
                                     async_dependency_type="WSI_OR_PRESENTATION_FEEDBACK",
                                     async_dependency_identity="see same-opportunity coordinator receipt")
                else:
                    chain_row.update(blocker="PRESENTATION_ATTEMPT_NO_NATIVE_SUBMISSION",
                                     next_legal_edge="RECONCILE_EXACT_COORDINATOR_DEPENDENCY",
                                     immediately_available="NO",
                                     async_dependency_type="PRESENTATION_COORDINATOR",
                                     async_dependency_identity="same opportunity; see reasons 298/342")
            else:
                gate = event["result"]
                blockers = {1: "NOT_ACTIVE_NORMAL_PROGRESSION", 2: "PQ_CONTRACT_PRESENT",
                            3: "NOT_SOURCELESS_GUI_ONLY", 4: "PUBLICATION_INVALID",
                            5: "PRESENTATION_PREREQUISITE_MISSING",
                            6: "COORDINATOR_ALREADY_PENDING",
                            7: "OUTPUT_ALREADY_PRESENTED"}
                chain_row.update(blocker=blockers.get(gate, f"CONTINUATION_GATE_{gate}"),
                                 next_legal_edge=("EXISTING_COORDINATOR_RECONCILE" if gate == 6
                                                  else "NEXT_VALID_GUI_ONLY_PUBLICATION"),
                                 immediately_available="NO",
                                 async_dependency_type=("PRESENTATION_COORDINATOR" if gate == 6
                                                        else "NONE"),
                                 async_dependency_identity="" if gate != 6 else
                                 "existing coordinator request")
        elif reason == 16:
            chain_row.update(blocker="NONE", next_legal_edge="EXACT_OUTPUT_LIFECYCLE_JOIN",
                             immediately_available="YES", async_dependency_type="NONE",
                             async_dependency_identity="")

        if reason == 11:  # executor accepted output queue submission
            key = target_key(facts, 5)
            if key is not None:
                row = summary.setdefault(key, {"pool_generation": key[0], "slot": key[1],
                    "slot_generation": key[2], "target_generation": key[3],
                    "output_identity": ":".join(str(v) for v in key),
                    "output_transaction_id": facts[2], "output_submit_ns": event["mono_ns"],
                    "output_submit_opportunity": facts[1], "output_host_complete_ns": "",
                    "completion_opportunity": "", "publication_ns": "",
                    "publication_opportunity": "", "presentation_admission_ns": "",
                    "presentation_opportunity": "", "native_submission_ns": "",
                    "native_submission_opportunity": "", "native_attempt_result": "",
                    "same_owner_recheck_ns": "", "same_owner_recheck_opportunity": "",
                    "same_owner_recheck_result": "", "same_owner_native_attempted": "",
                    "same_owner_native_result": "", "same_owner_coordinator_pending_after": "",
                    "same_owner_last_presented_before_generation": "",
                    "same_owner_last_presented_after_generation": "",
                    "video_source_epoch": "", "video_source_sequence": "",
                    "video_source_timeline": "", "work_ticket_authority_generation": "",
                    "work_ticket_value": "", "ticket_binding_status": "NO_EXACT_TICKET",
                    "source_binding_runtime_generation": "",
                    "source_binding_execution_context_generation": "",
                    "source_binding_image_generation": "",
                    "source_binding_status": "NO_SOURCE_BINDING",
                    "feedback_id": "", "feedback_ns": "", "feedback_result": "",
                    "refresh_interval_ns": "", "submit_to_complete_bubbles": "",
                    "complete_to_publish_bubbles": "", "publish_to_admission_bubbles": "",
                    "admission_to_native_bubbles": "", "native_to_feedback_bubbles": ""})
                row["output_transaction_id"] = facts[2]
                row["output_submit_ns"] = event["mono_ns"]
                row["output_submit_opportunity"] = facts[1]
        elif reason == 6 and event["result"] == 2:  # COMPLETE observed by this host poll
            key = target_key(facts, 8)
            row = summary.get(key)
            if row is not None:
                row["output_host_complete_ns"] = event["mono_ns"]
                row["completion_opportunity"] = facts[1]
        elif reason == 8:  # exact publication owner result
            key = target_key(facts, 2)
            row = summary.get(key)
            if row is not None and len(facts) > 11 and facts[8] and (facts[11] >> 32):
                row["publication_ns"] = event["mono_ns"]
                row["publication_opportunity"] = facts[0]
        elif reason == 9 and len(facts) > 1 and facts[1] == 9:  # dispatch to SDR coordinator
            key = target_key(facts, 4)
            row = summary.get(key)
            if row is not None:
                row["presentation_admission_ns"] = event["mono_ns"]
                row["presentation_opportunity"] = facts[0]
        elif reason == 10 and len(facts) >= 12:
            key = target_key(facts, 3)
            row = summary.get(key)
            if row is not None:
                row["native_attempt_result"] = f"receipt={event['result']};vk={facts[10]}"
                if facts[9] and event["result"] in (0, 3):
                    row["native_submission_ns"] = event["mono_ns"]
                    row["native_submission_opportunity"] = facts[0]
                    row["feedback_id"] = facts[11]
                row["same_owner_native_attempted"] = facts[9]
                row["same_owner_native_result"] = facts[10]
        elif reason == 14:
            key = target_key(facts, 4)
            row = summary.get(key)
            if row is not None and len(facts) > 11:
                row["same_owner_recheck_ns"] = event["mono_ns"]
                row["same_owner_recheck_opportunity"] = facts[0]
                row["same_owner_recheck_result"] = event["result"]
                row["same_owner_coordinator_pending_after"] = bool(facts[11] & (1 << 1))
                row["same_owner_last_presented_before_generation"] = facts[9]
                row["same_owner_last_presented_after_generation"] = facts[10]

    feedback_by_id = {}
    for event in events:
        facts = event["facts"]
        # Native wp_presentation feedback has no component reason (0); facts[0] is its ID.
        if event["component"] == 6 and event["reason"] == 0 and facts:
            feedback_by_id[facts[0]] = event
    for row in summary.values():
        feedback = feedback_by_id.get(row["feedback_id"])
        if feedback:
            row["feedback_ns"] = feedback["mono_ns"]
            row["feedback_result"] = EVENTS.get(feedback["event"], feedback["result"])
            if len(feedback["facts"]) > 4:
                row["refresh_interval_ns"] = feedback["facts"][4]
        period = row["refresh_interval_ns"]
        if isinstance(period, int) and period > 0:
            stages = [row[k] for k in ("output_submit_ns", "output_host_complete_ns",
                                        "publication_ns", "presentation_admission_ns",
                                        "native_submission_ns", "feedback_ns")]
            names = ("submit_to_complete_bubbles", "complete_to_publish_bubbles",
                     "publish_to_admission_bubbles", "admission_to_native_bubbles",
                     "native_to_feedback_bubbles")
            for index, column in enumerate(names):
                if isinstance(stages[index], int) and isinstance(stages[index + 1], int):
                    row[column] = max(0, (stages[index + 1] - stages[index]) // period - 1)

    # Provenance is emitted at successful publication, after the coordinator has checked
    # the completed composition against its authoritative input. Join by exact output
    # target handle; never use temporal proximity or source ordering as a substitute.
    source_bindings = defaultdict(list)
    for event in output_events:
        facts = event["facts"]
        if event["reason"] == 16 and len(facts) >= 12:
            source_bindings[tuple(facts[:4])].append({
                "provenance": event["result"],
                "image_generation": facts[4], "source_epoch": facts[5],
                "source_sequence": facts[6], "source_timeline": facts[7],
                "ticket_authority_generation": facts[8], "ticket_value": facts[9],
                "runtime_generation": facts[10], "execution_context_generation": facts[11],
            })
    for row in summary.values():
        key = (row["pool_generation"], row["slot"], row["slot_generation"],
               row["target_generation"])
        bindings = source_bindings.get(key, [])
        if len(bindings) == 1:
            binding = bindings[0]
            source_status = {1: "EXACT_OUTPUT_HANDLE_JOIN", 2: "SOURCELESS_GUI_ONLY",
                             3: "SOURCELESS_VIDEO_MODE"}.get(
                                 binding["provenance"], "UNKNOWN_PROVENANCE_RESULT")
            row.update(video_source_epoch=(binding["source_epoch"] if binding["provenance"] == 1
                                           else ""),
                       video_source_sequence=(binding["source_sequence"] if binding["provenance"] == 1
                                              else ""),
                       video_source_timeline=(binding["source_timeline"] if binding["provenance"] == 1
                                             else ""),
                       work_ticket_authority_generation=(binding["ticket_authority_generation"]
                                                         if binding["provenance"] == 1 else ""),
                       work_ticket_value=(binding["ticket_value"] if binding["provenance"] == 1 else ""),
                       ticket_binding_status=("EXACT_TICKET" if
                           binding["provenance"] == 1 and binding["ticket_authority_generation"]
                           and binding["ticket_value"]
                           else "NO_EXACT_TICKET"),
                       source_binding_runtime_generation=binding["runtime_generation"],
                       source_binding_execution_context_generation=
                           binding["execution_context_generation"],
                       source_binding_image_generation=binding["image_generation"],
                       source_binding_status=source_status)
        elif len(bindings) > 1:
            row["source_binding_status"] = "AMBIGUOUS_OUTPUT_HANDLE_BINDING"

    video_source_rows = [{
        "video_source_epoch": row["video_source_epoch"],
        "video_source_sequence": row["video_source_sequence"],
        "video_source_timeline": row["video_source_timeline"],
        "work_ticket_authority_generation": row["work_ticket_authority_generation"],
        "work_ticket_value": row["work_ticket_value"],
        "ticket_binding_status": row["ticket_binding_status"],
        "output_identity": row["output_identity"],
        "image_generation": row["source_binding_image_generation"],
        "runtime_generation": row["source_binding_runtime_generation"],
        "execution_context_generation": row["source_binding_execution_context_generation"],
        "binding_status": row["source_binding_status"],
        "publication_ns": row["publication_ns"],
        "native_submission_ns": row["native_submission_ns"],
        "native_submission_opportunity": row["native_submission_opportunity"],
        "feedback_id": row["feedback_id"], "feedback_ns": row["feedback_ns"],
        "feedback_result": row["feedback_result"],
    } for row in summary.values()]

    pq_rows = []
    for event in events:
        if event["component"] != 25:
            continue
        facts = event["facts"]
        if event["reason"] == 5 and len(facts) >= 5:
            output_identity = ":".join(str(v) for v in facts[1:5])
        elif event["reason"] in (9, 10) and len(facts) >= 8:
            output_identity = ":".join(str(v) for v in facts[3:8])
        else:
            output_identity = ""
        pq_rows.append({"seq": event["seq"], "mono_ns": event["mono_ns"],
            "opportunity_id": facts[0] if facts else 0,
            "transition": GUI_ONLY_PQ_HANDOFF_REASONS.get(event["reason"], "UNKNOWN"),
            "event": EVENTS.get(event["event"], "unknown"), "result": event["result"],
            "output_identity": output_identity,
            "presentation_feedback_id": facts[8] if event["reason"] == 10 and len(facts) > 8 else "",
            "pq_readiness": facts[9] if event["reason"] == 10 and len(facts) > 9 else "",
            "composition_target": ":".join(str(v) for v in facts[1:5]),
            "producer_token": facts[5] if len(facts) > 5 else "",
            "dependency_token": facts[6] if len(facts) > 6 else "",
            "output_token": facts[7] if event["reason"] == 3 and len(facts) > 7 else "",
            "facts": ":".join(str(v) for v in facts)})

    if outdir is not None:
        write_csv(outdir / "sdro_output_to_present_chain.csv", chain_rows,
                  ["seq", "mono_ns", "opportunity_id", "origin_opportunity_id", "ordinal",
                   "output_transaction_id", "output_identity", "component_function",
                   "state_before", "attempted_edge", "result", "state_after", "blocker",
                   "next_legal_edge", "immediately_available", "async_dependency_type",
                   "async_dependency_identity", "facts"])
        columns = ["output_identity", "pool_generation", "slot", "slot_generation",
                   "target_generation", "output_transaction_id", "output_submit_ns",
                   "output_submit_opportunity", "output_host_complete_ns",
                   "completion_opportunity", "publication_ns", "publication_opportunity",
                   "presentation_admission_ns", "presentation_opportunity",
                   "native_submission_ns", "native_submission_opportunity",
                   "native_attempt_result", "feedback_id", "feedback_ns", "feedback_result",
                   "same_owner_recheck_ns", "same_owner_recheck_opportunity",
                   "same_owner_recheck_result", "same_owner_native_attempted",
                   "same_owner_native_result", "same_owner_coordinator_pending_after",
                   "same_owner_last_presented_before_generation",
                   "same_owner_last_presented_after_generation",
                   "video_source_epoch", "video_source_sequence", "video_source_timeline",
                   "work_ticket_authority_generation", "work_ticket_value",
                   "ticket_binding_status",
                   "source_binding_runtime_generation",
                   "source_binding_execution_context_generation",
                   "source_binding_image_generation", "source_binding_status",
                   "refresh_interval_ns", "submit_to_complete_bubbles",
                   "complete_to_publish_bubbles", "publish_to_admission_bubbles",
                   "admission_to_native_bubbles", "native_to_feedback_bubbles"]
        write_csv(outdir / "sdro_output_to_present_summary.csv",
                  list(summary.values()), columns)
        write_csv(outdir / "video_source_to_presentation.csv", video_source_rows,
                  ["video_source_epoch", "video_source_sequence", "video_source_timeline",
                   "work_ticket_authority_generation", "work_ticket_value", "output_identity",
                   "ticket_binding_status", "image_generation", "runtime_generation",
                   "execution_context_generation",
                   "binding_status", "publication_ns", "native_submission_ns",
                   "native_submission_opportunity", "feedback_id", "feedback_ns",
                   "feedback_result"])
        write_csv(outdir / "video_composition_decisions.csv", composition_decisions,
                  ["seq", "mono_ns", "transaction_identity", "owner_opportunity_identity",
                   "source", "ticket_authority_generation", "ticket_value", "video_expected",
                   "requested_mode", "effective_mode", "decision",
                  "coordinator_state_before", "exact_video_publication_present",
                  "input_resolution_reason", "input_current_source",
                  "input_ticket_authority_generation", "input_ticket_value", "input_ticket_valid",
                  "input_exact_completed_t", "input_frame_resolved", "input_old_source",
                  "input_new_frame_accepted"])
        input_rows = []
        for opportunity in sorted(set(video_input_resolution) | set(video_input_transfers)):
            resolution, transfer = input_context(opportunity)
            input_rows.append({"owner_opportunity_identity": opportunity, **resolution,
                               **{f"transfer_{k}": v for k, v in transfer.items()
                                  if k not in ("transfer_seq", "transfer_ns")},
                               "transfer_seq": transfer.get("transfer_seq", ""),
                               "transfer_ns": transfer.get("transfer_ns", "")})
        write_csv(outdir / "video_frame_input_resolution.csv", input_rows,
                  ["owner_opportunity_identity", "resolution_seq", "resolution_ns",
                   "runtime_owner", "runtime_generation", "video_expected", "current",
                   "current_source", "ticket_authority_generation", "ticket_value",
                   "ticket_valid", "exact_completed_t", "exact_t_target_generation",
                   "exact_t_image_generation", "frame_resolved", "resolution_reason",
                   "target_generation", "execution_context_generation", "coordinator_state",
                   "composition_graph", "video_graph", "runtime_active", "state_target_generation",
                   "state_runtime_generation", "state_seq", "state_ns", "transfer_seq", "transfer_ns",
                   "transfer_runtime_owner", "transfer_runtime_generation",
                   "transfer_video_expected", "transfer_old_frame_present", "transfer_old_source",
                   "transfer_new_frame_accepted", "transfer_new_frame_present", "transfer_new_source",
                   ])
        provenance_rows = []
        for output in summary.values():
            handle = (output["pool_generation"], output["slot"],
                      output["slot_generation"], output["target_generation"])
            contexts = publication_contexts.get(handle, [])
            context = contexts[0] if len(contexts) == 1 else {}
            provenance_rows.append({
                "output_identity": output["output_identity"],
                "publication_ns": output["publication_ns"],
                "native_submission_ns": output["native_submission_ns"],
                "feedback_id": output["feedback_id"], "feedback_ns": output["feedback_ns"],
                "feedback_result": output["feedback_result"],
                "source_binding_status": output["source_binding_status"],
                "source": (f"{output['video_source_epoch']}:{output['video_source_sequence']}:{output['video_source_timeline']}"
                           if output["video_source_epoch"] != "" else ""),
                "ticket_authority_generation": output["work_ticket_authority_generation"],
                "ticket_value": output["work_ticket_value"],
                "transaction_identity": context.get("transaction_identity", ""),
                "video_expected_at_start": context.get("video_expected", ""),
                "composition_decision": context.get("composition_decision", ""),
                "effective_mode": context.get("effective_mode", ""),
                "completion_token": context.get("completion_token", ""),
                "gui_content_generation": context.get("gui_content_generation", ""),
                "input_resolution_reason": context.get("input_resolution_reason", "UNJOINED"),
                "input_current_source": context.get("input_current_source", ""),
                "input_ticket_authority_generation": context.get(
                    "input_ticket_authority_generation", ""),
                "input_ticket_value": context.get("input_ticket_value", ""),
                "input_ticket_valid": context.get("input_ticket_valid", ""),
                "input_exact_completed_t": context.get("input_exact_completed_t", ""),
                "input_frame_resolved": context.get("input_frame_resolved", ""),
                "input_old_source": context.get("input_old_source", ""),
                "input_new_frame_accepted": context.get("input_new_frame_accepted", ""),
                "context_join": ("EXACT_OUTPUT_HANDLE" if len(contexts) == 1 else
                                 "MISSING_OUTPUT_CONTEXT" if not contexts else
                                 "AMBIGUOUS_OUTPUT_CONTEXT"),
            })
        write_csv(outdir / "video_output_provenance.csv", provenance_rows,
                  ["output_identity", "publication_ns", "native_submission_ns", "feedback_id",
                   "feedback_ns", "feedback_result", "source_binding_status", "source",
                   "ticket_authority_generation", "ticket_value", "transaction_identity",
                   "video_expected_at_start", "composition_decision", "effective_mode",
                   "completion_token", "gui_content_generation", "input_resolution_reason",
                   "input_current_source", "input_ticket_authority_generation",
                   "input_ticket_value", "input_ticket_valid", "input_exact_completed_t",
                   "input_frame_resolved", "input_old_source", "input_new_frame_accepted",
                   "context_join"])
        write_csv(outdir / "gui_only_pq_handoff.csv", pq_rows,
                  ["seq", "mono_ns", "opportunity_id", "transition", "event", "result",
                   "output_identity", "presentation_feedback_id", "pq_readiness",
                   "composition_target", "producer_token", "dependency_token", "output_token",
                   "facts"])
    return chain_rows, list(summary.values()), pq_rows


def build_gui_only_pq_readyoutput_reports(events, outdir=None):
    """Join source-less PQ publication to later shared-presenter decisions by exact handle."""
    def handle_key(facts, start):
        return tuple(facts[start:start + 5]) if len(facts) >= start + 5 else None

    publications = {}
    for event in events:
        facts = event["facts"]
        if event["component"] == 25 and event["reason"] == 11 and len(facts) >= 11:
            key = handle_key(facts, 6)
            if key is not None:
                publications[key] = {"event": event, "facts": facts, "attempts": []}

    attempts = []
    native_by_feedback = {}
    feedback_by_id = {}
    observations_by_key = {}
    results_by_key = {}
    wsi_by_opportunity = {}
    runtime_by_opportunity = {}
    for event in events:
        facts = event["facts"]
        if event["component"] == 6 and event["reason"] == 273 and len(facts) >= 9:
            native_by_feedback[facts[8]] = event
        elif event["component"] == 6 and event["reason"] == 0 and facts:
            feedback_by_id[facts[0]] = event
        elif event["component"] == 25 and event["reason"] == 13 and len(facts) >= 8:
            observations_by_key[(facts[0], handle_key(facts, 3))] = event
        elif event["component"] == 25 and event["reason"] == 12 and len(facts) >= 8:
            results_by_key[(facts[0], handle_key(facts, 3))] = event
        elif event["component"] == 25 and event["reason"] == 14 and facts:
            wsi_by_opportunity[facts[0]] = event
        elif event["component"] == 25 and event["reason"] == 15 and facts:
            runtime_by_opportunity[facts[0]] = event

    for event in events:
        facts = event["facts"]
        if event["component"] != 25 or event["reason"] != 13 or len(facts) < 8:
            continue
        key = handle_key(facts, 3)
        publication = publications.get(key)
        if publication is None or event["mono_ns"] < publication["event"]["mono_ns"]:
            continue
        observation = event
        result_event = results_by_key.get((facts[0], key))
        wsi_event = wsi_by_opportunity.get(facts[0])
        runtime_event = runtime_by_opportunity.get(facts[0])
        is_first_for_output = not publication["attempts"]
        publication["attempts"].append((event, observation, result_event, wsi_event,
                                         runtime_event))

    attempt_rows = []
    summary_rows = []
    for key, publication in publications.items():
        pub_event, pub_facts = publication["event"], publication["facts"]
        pub_ns = pub_event["mono_ns"]
        selected_attempts = sorted(publication["attempts"], key=lambda item: item[0]["mono_ns"])
        pub_opportunity = pub_facts[0]
        native_event = None
        feedback_event = None
        native_feedback_id = 0
        for attempt_event, observation, result_event, wsi_event, runtime_event in selected_attempts:
            obs_facts = observation["facts"] if observation else []
            result_facts = result_event["facts"] if result_event else []
            feedback_id = result_facts[8] if len(result_facts) > 8 else 0
            if feedback_id:
                candidate_native = native_by_feedback.get(feedback_id)
                if candidate_native and candidate_native["event"] == 3:
                    native_event = candidate_native
                    native_feedback_id = feedback_id
                    feedback_event = feedback_by_id.get(feedback_id)
            disposition = result_event["result"] if result_event else None
            pq_pending = bool(len(obs_facts) > 10 and obs_facts[10])
            pq_owned = bool(len(obs_facts) > 11 and obs_facts[11])
            callback_pending = bool(len(wsi_event["facts"]) > 2 and wsi_event["facts"][2]) if wsi_event else None
            runtime_facts = runtime_event["facts"] if runtime_event else []
            coordinator_pending = len(runtime_facts) > 3 and runtime_facts[3] == 3
            acquire_pending = len(runtime_facts) > 6 and bool(runtime_facts[6])
            present_release_pending = len(runtime_facts) > 7 and bool(runtime_facts[7])
            presentation_submission_in_flight = len(runtime_facts) > 8 and bool(runtime_facts[8])
            if disposition == 1:
                blocker = "NONE"
                classification = ("PRESENTED_FIRST_AVAILABLE_OPPORTUNITY" if is_first_for_output
                                  else "PRESENTED")
                next_edge = "WAYLAND_FEEDBACK_OR_RESOURCE_RELEASE"
                async_type = "WSI_OR_FEEDBACK"
            elif coordinator_pending:
                blocker, classification, next_edge, async_type = (
                    "COORDINATOR_PENDING", "DELAYED_BY_COORDINATOR_PENDING",
                    "EXACT_COORDINATOR_RECONCILIATION", "GPU_OR_COORDINATOR")
            elif acquire_pending:
                blocker, classification, next_edge, async_type = (
                    "WSI_ACQUIRE_PENDING", "DELAYED_BY_WSI_ACQUIRE",
                    "EXACT_ACQUIRE_READINESS", "WSI_ACQUIRE")
            elif wsi_event and not wsi_event["facts"][4]:
                blocker, classification, next_edge, async_type = (
                    "NATIVE_TARGET_UNAVAILABLE", "DELAYED_BY_TARGET_MISMATCH",
                    "RESTORE_EXACT_NATIVE_TARGET", "TARGET_REPLACEMENT")
            elif present_release_pending or pq_owned:
                blocker, classification, next_edge, async_type = (
                    "PRESENTATION_OWNERSHIP_OUTSTANDING", "DELAYED_BY_PRESENT_RELEASE",
                    "EXACT_PRESENTATION_READ_RELEASE", "PRESENTATION_READ_COMPLETION")
            elif disposition == 3:
                blocker, classification, next_edge, async_type = (
                    "SURFACE_COMMIT_DEFERRED", "DELAYED_BY_AUTHORITY_GATE",
                    "EXACT_SURFACE_COMMIT_PREREQUISITE", "ACTIVATION_OR_SURFACE_STATE")
            elif disposition is None:
                blocker, classification, next_edge, async_type = (
                    "NO_RESULT_EVENT_FOR_OBSERVED_READYOUTPUT", "DELAYED_BY_OTHER_EXACT_REASON",
                    "INSPECT_PRESENTRENDER_ROUTE", "UNKNOWN_NOT_RECORDED")
            elif wsi_event and (not wsi_event["facts"][9] or not wsi_event["facts"][10]):
                blocker, classification, next_edge, async_type = (
                    "RUNTIME_NOT_ACTIVE_OR_NOT_CURRENT", "DELAYED_BY_RUNTIME_TRANSITION",
                    "AUTHORITATIVE_RUNTIME_ACTIVATION", "PHYSICAL_ACTIVATION")
            else:
                blocker, classification, next_edge, async_type = (
                    f"PRESENTER_DISPOSITION_{disposition}", "DELAYED_BY_OTHER_EXACT_REASON",
                    "NEXT_PRESENTRENDER_OPPORTUNITY", "OWNER_PROGRESSION")
            # An outstanding frame callback is an observed pacing state, not proof that it
            # prevented the native issue. Only a matching accepted native attempt proves it did
            # not block this opportunity. For a no-submit result, retain the callback state but
            # leave causal attribution explicitly unproven unless a dedicated causal event exists.
            callback_blocked_native_issue = (
                "NO" if not callback_pending or native_event is not None else "UNPROVEN")
            attempt_rows.append({
                "publication_identity": ":".join(map(str, key)),
                "publication_ns": pub_ns,
                "publication_origin": NATIVE_PROGRESS_ORIGINS.get(
                    pub_facts[2], f"UNKNOWN_{pub_facts[2]}"),
                "publication_opportunity_id": pub_opportunity,
                "opportunity_id": obs_facts[0] if obs_facts else result_facts[0] if result_facts else 0,
                "observation_ns": observation["mono_ns"] if observation else "",
                "readyoutput_visible": "YES" if observation else "NO_OBSERVATION_EVENT",
                "presenter_result": disposition if disposition is not None else "NOT_RECORDED",
                "first_failed_predicate": blocker, "classification": classification,
                "pq_readiness": obs_facts[8] if len(obs_facts) > 8 else "",
                "activation_phase": obs_facts[9] if len(obs_facts) > 9 else "",
                "coordinator_state": runtime_facts[3] - 1 if len(runtime_facts) > 3 else "UNKNOWN",
                "coordinator_pending": coordinator_pending if runtime_facts else "UNKNOWN",
                "pq_executor_state": runtime_facts[4] - 1 if len(runtime_facts) > 4 else "UNKNOWN",
                "acquire_pending": acquire_pending if runtime_facts else "UNKNOWN",
                "present_release_pending": present_release_pending if runtime_facts else "UNKNOWN",
                "presentation_submission_in_flight": presentation_submission_in_flight if runtime_facts else "UNKNOWN",
                "presentation_executor_pending": pq_pending if len(obs_facts) > 10 else "UNKNOWN",
                "presentation_ownership_outstanding": pq_owned if len(obs_facts) > 11 else "UNKNOWN",
                "callback_generation": wsi_event["facts"][1] if wsi_event and len(wsi_event["facts"]) > 1 else "",
                "callback_outstanding": callback_pending if callback_pending is not None else "UNKNOWN",
                "callback_blocked_native_issue": callback_blocked_native_issue,
                "feedback_outstanding_count": wsi_event["facts"][3] if wsi_event and len(wsi_event["facts"]) > 3 else "",
                "native_target_ready": wsi_event["facts"][4] if wsi_event and len(wsi_event["facts"]) > 4 else "",
                "native_submit_ns": native_event["mono_ns"] if native_event else "",
                "feedback_id": native_feedback_id or "",
                "feedback_ns": feedback_event["mono_ns"] if feedback_event else "",
                "next_legal_edge": next_edge, "async_dependency_type": async_type,
                "exact_facts": ":".join(map(str, obs_facts or result_facts)),
            })

        source_attempts = [row for row in attempt_rows
                           if row["publication_identity"] == ":".join(map(str, key))]
        first = source_attempts[0] if source_attempts else None
        first_native = next((row for row in source_attempts if row["native_submit_ns"]), None)
        first_feedback = next((row for row in source_attempts if row["feedback_ns"]), None)
        refresh = (first_feedback["feedback_ns"] - first_native["native_submit_ns"]
                   if first_native and first_feedback else "")
        # A compositor refresh interval is not inferred from host submission spacing. Use the
        # exact interval carried by matching presentation feedback when present in the trace.
        period_ns = ""
        if first_feedback:
            feedback = feedback_by_id.get(first_feedback["feedback_id"])
            if feedback and len(feedback["facts"]) > 4:
                period_ns = feedback["facts"][4]
        first_native_ns = first_native["native_submit_ns"] if first_native else ""
        interval_count = ((first_native_ns - pub_ns) // period_ns
                          if first_native_ns and period_ns else "")
        owner_count = len({row["opportunity_id"] for row in source_attempts
                           if row["opportunity_id"] and
                           (not first_native_ns or row["observation_ns"] <= first_native_ns)})
        state_change = "NOT_OBSERVED"
        prior_state = None
        state_labels = ("pqReadiness", "activationPhase", "coordinatorPending",
                        "presentationOwnership", "callbackGeneration", "callbackOutstanding",
                        "feedbackOutstanding", "nativeTargetReady", "swapchainGeneration",
                        "presentationGeneration", "outputTargetGeneration", "firstCandidate",
                        "runtimeActive", "executionRuntimeCurrent", "coordinatorState",
                        "pqExecutorState", "presentationExecutorPending", "acquirePending",
                        "presentReleasePending",
                        "presentationSubmissionInFlight")
        for attempt_event, observation, _result_event, wsi_event, runtime_event in selected_attempts:
            if not observation or not wsi_event or not runtime_event:
                continue
            observation_facts = observation["facts"]
            wsi_facts = wsi_event["facts"]
            state = tuple(observation_facts[8:12] + wsi_facts[1:11] +
                          runtime_event["facts"][3:9])
            if prior_state is not None:
                changed_index = next((i for i, (before, after) in
                                      enumerate(zip(prior_state, state)) if before != after), None)
                if changed_index is not None:
                    state_change = (f"{state_labels[changed_index]}:{prior_state[changed_index]}"
                                    f"->{state[changed_index]} at opportunity "
                                    f"{observation_facts[0]}")
                    if first_native_ns and attempt_event["mono_ns"] >= first_native_ns:
                        break
            prior_state = state
        summary_rows.append({
            "output_identity": ":".join(map(str, key)), "publication_ns": pub_ns,
            "publication_origin": NATIVE_PROGRESS_ORIGINS.get(
                pub_facts[2], f"UNKNOWN_{pub_facts[2]}"),
            "publication_opportunity_id": pub_opportunity,
            "first_opportunity_id": first["opportunity_id"] if first else "",
            "first_observation_ns": first["observation_ns"] if first else "",
            "first_presenter_result": first["presenter_result"] if first else "NO_LATER_OBSERVATION",
            "first_failed_predicate": first["first_failed_predicate"] if first else "NO_OBSERVATION_RECORDED",
            "first_async_blocker": first["async_dependency_type"] if first else "UNKNOWN",
            "native_submission_ns": first_native_ns, "feedback_ns": first_feedback["feedback_ns"] if first_feedback else "",
            "refresh_intervals_publication_to_native": interval_count,
            "owner_opportunities_publication_to_native": owner_count,
            "state_change_enabling_presentation": state_change,
            "refresh_interval_ns": period_ns, "native_to_feedback_ns": refresh,
        })

    if outdir is not None:
        write_csv(outdir / "gui_only_pq_readyoutput_to_present.csv", summary_rows,
                  ["output_identity", "publication_ns", "publication_origin",
                   "publication_opportunity_id", "first_opportunity_id", "first_observation_ns",
                   "first_presenter_result", "first_failed_predicate", "first_async_blocker",
                   "coordinator_state", "coordinator_pending", "pq_executor_state",
                   "acquire_pending", "present_release_pending", "presentation_submission_in_flight",
                   "presentation_executor_pending",
                   "native_submission_ns", "feedback_ns",
                   "refresh_intervals_publication_to_native",
                   "owner_opportunities_publication_to_native",
                   "state_change_enabling_presentation", "refresh_interval_ns",
                   "native_to_feedback_ns"])
        write_csv(outdir / "gui_only_pq_present_attempts.csv", attempt_rows,
                  ["publication_identity", "publication_ns", "publication_origin",
                   "publication_opportunity_id", "opportunity_id", "observation_ns",
                   "readyoutput_visible", "presenter_result", "first_failed_predicate",
                   "classification", "pq_readiness", "activation_phase", "coordinator_pending",
                   "coordinator_state", "pq_executor_state", "acquire_pending",
                   "present_release_pending", "presentation_submission_in_flight",
                   "presentation_executor_pending",
                   "presentation_ownership_outstanding", "callback_generation",
                   "callback_outstanding", "feedback_outstanding_count", "native_target_ready",
                   "native_submit_ns", "feedback_id", "feedback_ns", "next_legal_edge",
                   "async_dependency_type", "exact_facts"])
    return summary_rows, attempt_rows


RESOURCE_ADMISSION_REASONS = {
    1: "COMPOSITION_ATTEMPT", 2: "COMPOSITION_TARGET", 3: "PQ_ATTEMPT",
    4: "PQ_TARGET", 5: "PQ_PUBLICATION", 6: "PQ_EXECUTOR",
}
PQ_ADMISSION_BLOCKERS = {
    0: "GRAPH_UNAVAILABLE", 1: "EXECUTOR_NOT_COMPLETE", 2: "OUTPUT_LEASE_HELD",
    3: "COMPLETED_RESULT_HELD", 4: "PUBLICATION_OCCUPIED", 5: "INVALID_SOURCE",
    6: "INVALID_TICKET", 7: "NO_FREE_COMPATIBLE_TARGET",
}
PQ_ADMISSION_FAILURES = {
    1: "OUTPUT_EXECUTION_CAPACITY_UNAVAILABLE", 2: "PENDING_TARGET_INVALID",
    3: "SOURCE_MODE_MISMATCH", 4: "EXECUTION_CONTEXT_MISMATCH",
    5: "SOURCE_LEASE_IDENTITY_MISMATCH", 6: "RUNTIME_GENERATION_MISMATCH",
    7: "EXECUTION_GENERATION_MISMATCH", 8: "TRANSFORM_INVALID",
    9: "TRANSFORM_INPUT_TARGET_MISMATCH", 10: "TRANSFORM_INPUT_MODE_MISMATCH",
    11: "TRANSFORM_INPUT_LAYOUT_MISMATCH", 12: "SURFACE_ENCODING_MISMATCH",
    13: "TRANSFER_MISMATCH", 14: "PRIMARIES_MISMATCH",
    15: "OUTPUT_ENCODING_MISMATCH", 16: "CHANNEL_DEPTH_MISMATCH",
    17: "OUTPUT_TRANSFORM_GENERATION_MISSING", 18: "DESCRIPTOR_UNAVAILABLE",
    19: "SOURCE_READ_LEASE_UNAVAILABLE",
    101: "GRAPH_UNAVAILABLE", 102: "EXECUTOR_NOT_COMPLETE",
    103: "OUTPUT_LEASE_HELD", 104: "COMPLETED_RESULT_HELD",
    105: "PUBLICATION_OCCUPIED", 106: "NO_FREE_TARGET",
    107: "CAPACITY_STATE_UNKNOWN",
}
DIRECT_PQ_ADMISSION_FAILURES = {
    20: "DIRECT_INPUT_INVALID_OR_TRANSFORM_REJECTED",
    21: "DIRECT_DESCRIPTOR_UNAVAILABLE",
}
PENDING_PQ_ADMISSION_FAILURES = {20: "UNKNOWN_PENDING_PREDICATE"}
COMPOSITION_POOL_RESULTS = {
    0: "ACQUIRED", 1: "NO_SLOT_AVAILABLE", 2: "INVALID_POOL",
    3: "INVALID_LEASE", 4: "PENDING", 5: "COMPLETE", 6: "CONTAINED",
}


def build_resource_admission_reports(events, outdir):
    """Build exact-attempt rows from owner-local snapshots; never infer absent slots as free."""
    attempts = {}
    slots = defaultdict(list)
    owner_states = []
    for event in events:
        if event.get("component") != 26:
            continue
        facts = event.get("facts", [])
        if len(facts) < 12:
            continue
        reason = event.get("reason")
        if reason in (1, 3):
            attempt_id = facts[0]
            if not attempt_id:
                continue
            owner = "COMPOSITION" if reason == 1 else "PQ"
            if owner == "COMPOSITION":
                mode, source, ticket_auth, ticket = facts[1], facts[2:5], facts[5], facts[6]
                runtime, execution = facts[7], facts[8]
                blocker_mask, capacity, available = 0, facts[9], facts[10]
                first_code = facts[11]
                result_name = COMPOSITION_POOL_RESULTS.get(
                    first_code, f"UNKNOWN_POOL_RESULT_{first_code}")
            else:
                mode, source, ticket_auth, ticket = facts[8] >> 32, facts[1:4], facts[4], facts[5]
                runtime, execution = facts[6], facts[7]
                blocker_mask, capacity, available = facts[9], facts[10], facts[11]
                first_code = facts[8] & 0xffffffff
                failure_map = (DIRECT_PQ_ADMISSION_FAILURES if mode == 0 else
                               PENDING_PQ_ADMISSION_FAILURES)
                result_name = failure_map.get(
                    first_code, PQ_ADMISSION_FAILURES.get(
                        first_code, f"UNKNOWN_{'DIRECT' if mode == 0 else 'PENDING'}_PQ_FAILURE_{first_code}"))
            attempts[attempt_id] = {
                "attempt_id": attempt_id, "owner": owner, "owner_path": mode,
                "event_seq": event.get("seq", ""), "mono_ns": event.get("mono_ns", ""),
                "event_result": event.get("result", ""), "first_reason_code": first_code,
                "first_reason": result_name,
                "source": ":".join(str(value) for value in source) if any(source) else "",
                "ticket_authority_generation": ticket_auth or "", "ticket": ticket or "",
                "runtime_generation": runtime or "", "execution_context_generation": execution or "",
                "blocker_mask": blocker_mask, "blockers": "|".join(
                    PQ_ADMISSION_BLOCKERS[bit] for bit in range(8)
                    if blocker_mask & (1 << bit)) if owner == "PQ" else "",
                "configured_target_capacity": capacity,
                "observed_compatible_free_targets": available,
                "observed_target_slots": 0, "snapshot_status": "PENDING_SLOT_JOIN",
                "downstream_join": "NOT_JOINED_BY_ATTEMPT_ID",
                "deadline_impact": "UNKNOWN_NO_ATTEMPT_TO_DEADLINE_JOIN",
            }
        elif reason in (2, 4):
            attempt_id = facts[0]
            if reason == 2:
                flags = facts[10]
                slots[attempt_id].append({
                    "attempt_id": attempt_id, "pool": "COMPOSITION", "slot": facts[1],
                    "pool_generation": facts[2], "slot_generation": facts[3],
                    "target_generation": facts[4], "state": facts[5],
                    "producer_completion_timeline": facts[6],
                    "producer_completion_generation": facts[7],
                    "dependent_completion_timeline": facts[8],
                    "dependent_completion_generation": facts[9],
                    "obligations_or_validity": flags,
                    "producer_complete": int(bool(flags & 1)),
                    "dependent_read_reserved": int(bool(flags & (1 << 1))),
                    "dependent_read_submitted": int(bool(flags & (1 << 2))),
                    "dependent_complete": int(bool(flags & (1 << 3))),
                    "target_present": int(bool(flags & (1 << 4))),
                    "target_valid": int(bool(flags & (1 << 5))),
                    "target_exact_current": "", "queue_family": "", "queue_index": "",
                    "execution_context_generation": facts[11], "image_generation": "",
                })
            else:
                validity = facts[8]
                queue = facts[9]
                slots[attempt_id].append({
                    "attempt_id": attempt_id, "pool": "PQ_OUTPUT", "slot": facts[1],
                    "pool_generation": facts[2], "slot_generation": facts[3],
                    "target_generation": facts[4], "state": facts[5],
                    "producer_completion_timeline": facts[6],
                    "producer_completion_generation": facts[7],
                    "dependent_completion_timeline": "",
                    "dependent_completion_generation": "",
                    "obligations_or_validity": validity,
                    "producer_complete": "", "dependent_read_reserved": "",
                    "dependent_read_submitted": "", "dependent_complete": "",
                    "target_present": int(bool(validity & 1)),
                    "target_valid": int(bool(validity & (1 << 1))),
                    "target_exact_current": int(bool(validity & (1 << 2))),
                    "queue_family": queue >> 32, "queue_index": queue & 0xffffffff,
                    "execution_context_generation": facts[10], "image_generation": facts[11],
                })
        elif reason == 5:
            owner_states.append({
                "attempt_id": facts[0], "state_kind": "PQ_PUBLICATION", "state": facts[1],
                "occupied": int(bool(facts[1])), "pool_generation": facts[2],
                "slot": facts[3], "slot_generation": facts[4],
                "target_generation": facts[5],
                "source": ":".join(str(value) for value in facts[6:9])
                    if any(facts[6:9]) else "",
                "ticket_authority_generation": facts[9] or "", "ticket": facts[10] or "",
                "image_generation": facts[11], "output_lease": "", "completed_result": "",
                "pending_source_read": "", "executor_source": "",
                "executor_ticket_authority_generation": "", "executor_ticket": "",
                "source_target_generation": "", "completion_timeline": "",
                "event_result": event.get("result", ""),
            })
        elif reason == 6:
            owner_states.append({
                "attempt_id": facts[0], "state_kind": "PQ_EXECUTOR", "state": facts[1],
                "occupied": "", "pool_generation": "", "slot": "",
                "slot_generation": "", "target_generation": "", "source": "",
                "ticket_authority_generation": "", "ticket": "", "image_generation": "",
                "output_lease": facts[2], "completed_result": facts[3],
                "pending_source_read": facts[4],
                "executor_source": ":".join(str(value) for value in facts[5:8])
                    if any(facts[5:8]) else "",
                "executor_ticket_authority_generation": facts[8] or "",
                "executor_ticket": facts[9] or "", "source_target_generation": facts[10],
                "completion_timeline": facts[11], "event_result": event.get("result", ""),
            })

    attempt_rows = []
    for attempt_id, row in sorted(attempts.items()):
        observed = slots.get(attempt_id, [])
        row["observed_target_slots"] = len(observed)
        if len(observed) == row["configured_target_capacity"]:
            row["snapshot_status"] = "OWNER_LOCAL_COMPLETE"
        elif not row["configured_target_capacity"] and row["owner"] == "PQ":
            row["snapshot_status"] = "GRAPH_OR_POOL_UNAVAILABLE"
        else:
            row["snapshot_status"] = "INCOMPLETE_OR_DROPPED_SLOT_OBSERVATION"
        row["occupied_slot_count"] = sum(
            1 for slot in observed if slot["state"] != 0)
        row["available_compatible_slot_count_from_rows"] = sum(
            1 for slot in observed if slot["state"] == 0 and slot["target_valid"])
        row["first_blocker_classification"] = (
            "POOL_ACQUIRE_REJECTED" if row["owner"] == "COMPOSITION" else
            "MULTIPLE_OWNER_LOCAL_BLOCKERS" if bin(row["blocker_mask"]).count("1") > 1 else
            row["blockers"] or "FIRST_FAILURE_OTHER")
        attempt_rows.append(row)

    slot_rows = [slot for attempt_id in sorted(slots) for slot in slots[attempt_id]]
    write_csv(outdir / "admission_attempts.csv", attempt_rows,
              ["attempt_id", "owner", "owner_path", "event_seq", "mono_ns", "event_result",
               "first_reason_code", "first_reason", "source", "ticket_authority_generation", "ticket",
               "runtime_generation", "execution_context_generation", "blocker_mask", "blockers",
               "configured_target_capacity", "observed_compatible_free_targets",
               "observed_target_slots", "occupied_slot_count",
               "available_compatible_slot_count_from_rows", "snapshot_status",
               "first_blocker_classification", "downstream_join", "deadline_impact"])
    write_csv(outdir / "resource_admission_slots.csv", slot_rows,
              ["attempt_id", "pool", "slot", "pool_generation", "slot_generation",
               "target_generation", "state", "producer_completion_timeline",
               "producer_completion_generation", "dependent_completion_timeline",
               "dependent_completion_generation", "obligations_or_validity", "producer_complete",
               "dependent_read_reserved", "dependent_read_submitted", "dependent_complete",
               "target_present", "target_valid", "target_exact_current", "queue_family",
               "queue_index", "execution_context_generation", "image_generation"])
    write_csv(outdir / "resource_admission_owner_state.csv", owner_states,
              ["attempt_id", "state_kind", "state", "occupied", "pool_generation", "slot",
               "slot_generation", "target_generation", "source",
               "ticket_authority_generation", "ticket", "image_generation", "output_lease",
               "completed_result", "pending_source_read", "executor_source",
               "executor_ticket_authority_generation", "executor_ticket",
               "source_target_generation", "completion_timeline", "event_result"])
    summary = []
    for owner in ("COMPOSITION", "PQ"):
        rows = [row for row in attempt_rows if row["owner"] == owner]
        summary.append({"owner": owner, "attempts": len(rows),
                        "complete_owner_snapshots": sum(row["snapshot_status"] ==
                                                         "OWNER_LOCAL_COMPLETE" for row in rows),
                        "incomplete_owner_snapshots": sum(row["snapshot_status"] !=
                                                           "OWNER_LOCAL_COMPLETE" for row in rows),
                        "attempts_with_multiple_blockers": sum(
                            row["first_blocker_classification"] == "MULTIPLE_OWNER_LOCAL_BLOCKERS"
                            for row in rows),
                        "target_exhaustion_attempts": sum(
                            row["configured_target_capacity"] > 0 and
                            row["observed_compatible_free_targets"] == 0 for row in rows),
                        "unknown_deadline_impact": sum(
                            row["deadline_impact"].startswith("UNKNOWN") for row in rows)})
    write_csv(outdir / "resource_admission_summary.csv", summary,
              ["owner", "attempts", "complete_owner_snapshots", "incomplete_owner_snapshots",
               "attempts_with_multiple_blockers", "target_exhaustion_attempts",
               "unknown_deadline_impact"])
    return attempt_rows, slot_rows, summary, owner_states


def analyze(trace, outdir, presentation_start_ns=None, presentation_end_ns=None,
            gui_timeline_iterations=None, gui_retention_rejection_reason=None):
    header, events = read_trace(trace)
    outdir.mkdir(parents=True, exist_ok=True)
    gui_causality_reports = build_gui_causality_reports(events, outdir)
    gui_application_causality = build_gui_application_causality(
        events, outdir, gui_timeline_iterations, gui_retention_rejection_reason)
    admission_attempt_rows, admission_slot_rows, admission_summary_rows, admission_owner_rows = \
        build_resource_admission_reports(events, outdir)
    write_pq_pending_composition_reports(events, outdir)
    build_sdr_output_to_present_reports(events, outdir)
    build_gui_only_pq_readyoutput_reports(events, outdir)
    row_count_matches_header = len(events) == header.get("recorded")
    normalized = []
    frames = defaultdict(list)
    resources = defaultdict(list)
    output_slots = defaultdict(list)
    slot_sources = defaultdict(list)
    output_slot_observations = defaultdict(list)
    for e in events:
        name = dict(e)
        name["component_name"] = COMPONENTS.get(e["component"], "unknown")
        name["event_name"] = EVENTS.get(e["event"], "unknown")
        name["facts_text"] = ":".join(str(v) for v in e["facts"])
        name["reason_detail"] = (QUEUED_PREPARATION_REASONS.get(e["reason"], "")
                                 if e["component"] == 15 else "")
        if e["component"] == 16 and e["reason"] == 244:
            name["reason_detail"] = CURRENT_T_RECONCILE_REASONS.get(e["result"], "UNKNOWN")
        if e["component"] == 13:
            name["composition_mode"] = ("GUI_ONLY" if e["reason"] == 1 else
                                         "VIDEO_GUI" if e["reason"] == 2 else
                                         "VIDEO_ONLY_CONVERSION" if e["reason"] == 3 else "")
            name["composition_input_gate"] = COMPOSITION_INPUT_GATES.get(e["result"], "") \
                if e["event"] == 5 and e["reason"] == 0 else ""
            name["component_detail"] = name["composition_input_gate"] or name["composition_mode"]
        else:
            name["component_detail"] = ""
        if e["component"] == 16 and e["reason"] in (0, 1):
            name["video_diagnostic_mode"] = ("NORMAL" if e["result"] == 1 else
                                               "VIDEO_ONLY" if e["result"] == 2 else "UNKNOWN")
            name["component_detail"] = name["video_diagnostic_mode"]
        elif e["component"] == 16 and e["reason"] == 244:
            name["component_detail"] = CURRENT_T_RECONCILE_REASONS.get(e["result"], "UNKNOWN")
        elif e["component"] == 17:
            name["component_detail"] = VULKAN_SUBMIT_REASONS.get(e["reason"], "UNKNOWN")
        elif e["component"] == 21 and e["reason"] == 93:
            name["component_detail"] = "OWNER_OPERATION"
        elif e["component"] == 27:
            name["component_detail"] = VULKAN_RESOURCE_REASONS.get(e["reason"], "UNKNOWN")
        elif e["component"] == 18:
            name["component_detail"] = {
                1: "LIBPLACEBO_SUBMIT", 2: "LIBPLACEBO_WAIT",
                3: "LIBPLACEBO_SIGNAL", 4: "LIBPLACEBO_COMMAND",
                5: "EXECUTION_SOURCE_BIND_BEGIN", 6: "EXECUTION_SOURCE_BIND_DETAIL",
                7: "EXECUTION_SOURCE_BIND_END", 8: "SUBMIT_FENCE",
                9: "EXECUTION_CONTEXT", 10: "FULL_SUBMIT_RESULT",
                11: "INTERCEPT_UNAVAILABLE",
            }.get(e["reason"], "UNKNOWN")
        elif e["component"] == 19:
            name["component_detail"] = {
                1: "SHUTDOWN_PRESENTATION_REQUEST",
                2: "SHUTDOWN_PRESENTATION_EXECUTION_STATE",
                3: "SHUTDOWN_PRESENTATION_OUTPUT_STATE",
            }.get(e["reason"], "UNKNOWN")
        elif e["component"] == 20:
            name["component_detail"] = {
                1: "QUIESCENCE_RESULT", 2: "ACTIVE_OUTPUT", 3: "GUI_PARTICIPANT",
                4: "PREPARATION_OWNER", 5: "RETIREMENT", 6: "GUI_CONSUMER",
                7: "WAYLAND_OWNER_REQUEST", 8: "GUI_RETIREMENT_PROGRESS",
            }.get(e["reason"], "UNKNOWN")
        normalized.append(name)

        f = e["facts"]
        if f[0] or f[1] or f[2]:
            frames[(f[0], f[1], f[2])].append(name)
        if e["component"] == 4:
            resources[(f[0], f[1], f[2], f[3])].append(name)
        if e["component"] == 11:
            if e["reason"] == 10:  # executor binds source S/I/T to an output slot
                slot_sources[(f[5], f[6], f[7], f[8])].append(
                    (f[0], f[1], f[2], f[3], f[4], f[9], f[10], e["seq"]))
            elif 1 <= e["reason"] <= 9:  # exact pool-slot lifecycle stage codes
                output_slots[(f[0], f[1], f[2], f[3])].append(name)
            elif e["reason"] == 202:  # output producer readiness/block state
                output_slot_observations[(f[3], f[4], f[5], f[6])].append(name)
            elif e["reason"] == 203:  # selected completed output rejected as stale
                output_slot_observations[(f[5], f[4], f[6], f[3])].append(name)
            elif e["reason"] == 204:  # incoming composed frame blocked by current slot owner
                output_slot_observations[(0, f[8], f[10], f[11])].append(name)
            elif e["reason"] in (201, 205, 206, 207, 209):
                output_slot_observations[(f[3], f[4], f[5], f[6])].append(name)

    vulkan_image_rows, vulkan_target_rows, vulkan_resource_operations, vulkan_resource_summary = \
        build_vulkan_resource_reports(normalized)
    write_csv(outdir / "vulkan_image_lifetimes.csv", vulkan_image_rows,
              ["image_generation", "context_generation", "physical_device_identity", "width",
               "height", "vk_format", "usage_flags", "vk_memory_requirements_size_bytes",
               "memory_type_bits", "memory_type_index", "vk_image_handle",
               "vk_device_memory_handle", "allocation_seq", "allocation_mono_ns",
               "terminal_seq", "terminal_mono_ns", "host_lifetime_ns", "terminal_status",
               "duplicate_create_events", "physical_bandwidth_claim"])
    write_csv(outdir / "vulkan_target_lifecycle.csv", vulkan_target_rows,
              ["seq", "mono_ns", "resource_kind", "resource_reason", "event", "result",
               "pool_generation", "slot", "slot_generation", "target_generation",
               "image_generation", "runtime_owner", "runtime_generation", "context_generation",
               "state_before", "state_after", "image_width", "image_height", "image_vk_format",
               "image_allocation_bytes", "image_fact_join", "completion_value", "queue_family", "queue_index",
               "exact_target_key", "acquire_observed_count_for_exact_target",
               "reuse_after_first_acquire", "acquire_to_free_ns", "lease_terminal_observation"])
    write_csv(outdir / "vulkan_resource_operations.csv", vulkan_resource_operations,
              ["seq", "mono_ns", "operation", "command_instance", "command_buffer_handle",
               "stage_id", "stage", "runtime_owner", "runtime_generation", "context_generation",
               "slot", "queue_family", "queue_index", "source_queue_dependencies_qualified",
               "image_generation", "old_layout", "new_layout", "destination_old_layout",
               "destination_new_layout", "source_format", "destination_format", "width", "height",
               "logical_read_bytes", "logical_write_bytes", "source_stage_mask",
              "destination_stage_mask", "source_barrier_join", "source_barrier_seq",
              "command_identity_join", "target_generation",
               "swapchain_generation", "swapchain_image_index", "traffic_scope"])
    with (outdir / "vulkan_resource_accounting.json").open("w", encoding="utf-8") as output:
        json.dump({**vulkan_resource_summary,
                   "logical_copy_bytes_are_not_physical_bandwidth": True,
                   "image_allocation_bytes_are_vk_memory_requirements": True}, output, indent=2)

    owner_operation_rows = build_owner_operation_attribution(normalized)
    write_csv(outdir / "owner_operation_attribution.csv", owner_operation_rows,
              ["operation_identity", "application_iteration", "operation_code", "operation",
               "start_seq", "end_seq", "start_mono_ns", "end_mono_ns", "wall_duration_ns",
               "thread_cpu_start_ns", "thread_cpu_end_ns", "thread_cpu_duration_ns",
               "operation_result", "admitted_wake_reason", "admitted_wake_reason_code",
               "notification_generation", "notification_related_identity",
               "notification_dependency_trace", "reason_mask", "notification_watermark_before",
               "notification_watermark_after", "global_wake_generation_before",
               "global_wake_generation_after", "video_selection_deadline_ns",
               "presentation_release_deadline_ns", "deadline_lifecycle_join",
               "selection_deadline_record_count", "selection_deadline_lifecycle_seqs",
               "release_deadline_record_count", "release_deadline_lifecycle_seqs",
               "deadline_lifecycle_seqs", "deadline_lifecycle_seq",
               "resource_identity_semantics", "gpu_dependency_join"])

    comparison_rows = build_renderer_comparison_timeline(events)
    write_csv(outdir / "renderer_comparison_timeline.csv", comparison_rows,
              ["seq", "mono_ns", "thread", "component", "event", "result", "reason",
               "kind", "source_epoch", "source_sequence", "timeline_generation", "slot_index",
               "slot_generation", "pts_dvd_time", "ticket_authority_generation", "ticket",
               "renderer_generation", "application_iteration", "duration_ns", "opportunity_id",
               "callback_generation", "feedback_id", "rendered", "callback_ready",
               "physical_allowed", "admission", "surface_generation", "feedback_result",
               "presented_timestamp_ns", "refresh_interval_ns", "compositor_sequence",
               "feedback_authority_bound", "feedback_authority_id", "callback_arrival_mono_ns",
               "raw_facts"])

    # Keep queue submissions and each semaphore edge explicit. Source identity is joined
    # only by the immutable command-recording instance, never by nearby timestamps.
    submission_headers = {}
    submission_bindings = {}
    submission_rows = []
    lp_bindings = {}
    lp_headers = {}
    lp_fences = {}
    lp_results = {}
    lp_context_rows = []
    for event in normalized:
        if event["component"] != 18:
            continue
        f = event["facts"]
        if event["reason"] == 9:
            lp_context_rows.append({"seq": event["seq"], "mono_ns": event["mono_ns"],
                                    "execution_id": f[0], "physical_device_identity": f[1],
                                    "context_generation": f[2], "device": f[3],
                                    "queue": f[4], "queue_family": f[5], "queue_index": f[6]})
            continue
        key = (f[0], f[5] if event["reason"] == 1 else f[1])
        if event["reason"] == 5 and f[0]:
            lp_bindings[key] = {
                "source_epoch": f[2], "source_sequence": f[3], "timeline": f[4],
                "ticket_authority": f[5], "ticket": f[6], "slot_index": f[7],
                "slot_generation": f[8], "renderer_generation": f[9],
                "runtime_generation": f[10], "context_generation": f[11],
            }
        elif event["reason"] == 6 and f[0]:
            binding = lp_bindings.setdefault(key, {})
            binding["target_generation"], binding["work_generation"] = f[2], f[3]
        elif event["reason"] == 8 and f[0]:
            lp_fences[key] = f[2]
        elif event["reason"] == 10 and f[0]:
            raw_result = f[2] & 0xffffffff
            lp_results[key] = (raw_result - 0x100000000
                               if raw_result & 0x80000000 else raw_result)

    for event in normalized:
        if event["component"] != 18 or event["reason"] not in (1, 2, 3, 4):
            continue
        f = event["facts"]
        key = (f[0], f[5] if event["reason"] == 1 else f[1])
        binding = lp_bindings.get(key, {})
        if event["reason"] == 1:
            lp_headers[key] = event
            api = f[6]
            row = {
                "record_type": "libplacebo_submission", "seq": event["seq"],
                "mono_ns": event["mono_ns"], "queue_sequence": f[5],
                "queue_handle": f[2], "queue_family": f[3], "queue_index": f[4],
                "command_instance": "", "runtime_owner": "",
                "runtime_generation": binding.get("runtime_generation", ""),
                "context_generation": f[1],
                "command_slot": "", "wait_count": f[9], "signal_count": f[10],
                "completion_value": "", "dependency": "", "dependency_index": "",
                "semaphore": "", "semaphore_value": "", "stage_mask": "",
                "source_epoch": binding.get("source_epoch", ""),
                "source_sequence": binding.get("source_sequence", ""),
                "source_slot": binding.get("slot_index", ""),
                "slot_generation": binding.get("slot_generation", ""),
                "renderer_execution_generation": binding.get("renderer_generation", ""),
                "target_generation": binding.get("target_generation", ""),
                "work_generation": binding.get("work_generation", ""),
                "timeline": binding.get("timeline", ""),
                "ticket_authority": binding.get("ticket_authority", ""),
                "ticket": binding.get("ticket", ""),
                "vk_result": lp_results.get(key, event["result"]),
                "execution_id": f[0], "submit_api": api, "command_buffer": "",
                "fence": lp_fences.get(key, ""), "host_submit_begin_ns": f[11],
            }
        else:
            lp_header = lp_headers.get(key)
            hf = lp_header["facts"] if lp_header else [0] * 12
            row = {
                "record_type": {2: "libplacebo_wait", 3: "libplacebo_signal",
                                4: "libplacebo_command"}[event["reason"]],
                "seq": event["seq"], "mono_ns": event["mono_ns"],
                "queue_sequence": f[1], "queue_handle": hf[2] if lp_header else "",
                "queue_family": hf[3] if lp_header else "", "queue_index": hf[4] if lp_header else "",
                "command_instance": "", "runtime_owner": "",
                "runtime_generation": binding.get("runtime_generation", ""),
                "context_generation": hf[1] if lp_header else "", "command_slot": "",
                "wait_count": "", "signal_count": "", "completion_value": "",
                "dependency": {2: "WAIT", 3: "SIGNAL", 4: "COMMAND_BUFFER"}[event["reason"]],
                "dependency_index": f[3],
                "semaphore": f[4] if event["reason"] in (2, 3) else "",
                "semaphore_value": f[5] if event["reason"] in (2, 3) else "",
                "stage_mask": f[6] if event["reason"] in (2, 3) else "",
                "source_epoch": binding.get("source_epoch", ""),
                "source_sequence": binding.get("source_sequence", ""),
                "source_slot": binding.get("slot_index", ""),
                "slot_generation": binding.get("slot_generation", ""),
                "renderer_execution_generation": binding.get("renderer_generation", ""),
                "target_generation": binding.get("target_generation", ""),
                "work_generation": binding.get("work_generation", ""),
                "timeline": binding.get("timeline", ""),
                "ticket_authority": binding.get("ticket_authority", ""),
                "ticket": binding.get("ticket", ""),
                "vk_result": lp_results.get(key, event["result"]),
                "execution_id": f[0], "submit_api": hf[6] if lp_header else "",
                "command_buffer": f[4] if event["reason"] == 4 else "",
                "fence": lp_fences.get(key, ""), "host_submit_begin_ns": "",
            }
        submission_rows.append(row)

    for event in normalized:
        if event['component'] == 13 and event['event'] == 12 and event['reason'] == 3:
            f = event['facts']
            submission_bindings[f[6]] = {'source_epoch': f[0], 'source_sequence': f[1],
                'timeline': f[2], 'ticket_authority': f[3], 'ticket': f[4]}

    for event in normalized:
        if event["component"] != 17:
            continue
        f = event["facts"]
        reason = event["reason"]
        if reason == 7 and f[0]:
            submission_bindings[f[0]] = {
                "source_epoch": f[1], "source_sequence": f[2], "timeline": f[3],
                "ticket_authority": f[4], "ticket": f[5],
            }
        elif reason in (1, 6):
            key = (f[1], f[0])
            submission_headers[key] = event
            submission_rows.append({
                "record_type": "completion_marker" if reason == 6 else "submission",
                "seq": event["seq"], "mono_ns": event["mono_ns"],
                "queue_sequence": f[0], "queue_handle": f[1], "queue_family": f[2],
                "queue_index": f[3], "command_instance": f[4],
                "runtime_owner": f[5], "runtime_generation": f[6],
                "context_generation": f[7], "command_slot": f[8],
                "wait_count": f[9], "signal_count": f[10],
                "completion_value": f[11], "dependency": "", "dependency_index": "",
                "semaphore": "", "semaphore_value": "", "stage_mask": "",
                "source_epoch": "", "source_sequence": "", "timeline": "",
                "ticket_authority": "", "ticket": "", "vk_result": event["result"],
            })
        elif reason in (2, 3, 4, 5):
            key = (f[1], f[0])
            submission_header = submission_headers.get(key)
            binding = submission_bindings.get(f[2], {})
            submission_rows.append({
                "record_type": "dependency", "seq": event["seq"],
                "mono_ns": event["mono_ns"], "queue_sequence": f[0],
                "queue_handle": f[1], "queue_family": f[8], "queue_index": f[9],
                "command_instance": f[2],
                "runtime_owner": submission_header["facts"][5] if submission_header else "",
                "runtime_generation": submission_header["facts"][6] if submission_header else "",
                "context_generation": f[10], "command_slot": "",
                "wait_count": submission_header["facts"][9] if submission_header else "",
                "signal_count": submission_header["facts"][10] if submission_header else "",
                "completion_value": f[3],
                "dependency": VULKAN_SUBMIT_REASONS[reason], "dependency_index": f[4],
                "semaphore": f[5], "semaphore_value": f[6], "stage_mask": f[7],
                "source_epoch": binding.get("source_epoch", ""),
                "source_sequence": binding.get("source_sequence", ""),
                "timeline": binding.get("timeline", ""),
                "ticket_authority": binding.get("ticket_authority", ""),
                "ticket": binding.get("ticket", ""), "vk_result": event["result"],
            })
        elif reason == 10:
            binding = submission_bindings.get(f[2], {})
            submission_rows.append({
                "record_type": "work_to_marker_link", "seq": event["seq"],
                "mono_ns": event["mono_ns"], "queue_sequence": f[0],
                "queue_handle": f[5], "queue_family": f[6], "queue_index": f[7],
                "command_instance": f[2], "runtime_owner": f[9],
                "runtime_generation": f[10], "context_generation": f[8],
                "command_slot": "", "wait_count": "", "signal_count": "",
                "completion_value": f[4], "dependency": "COMMAND_MARKER_BINDING",
                "dependency_index": f[1], "semaphore": f[3], "semaphore_value": f[4],
                "stage_mask": "", "source_epoch": binding.get("source_epoch", ""),
                "source_sequence": binding.get("source_sequence", ""),
                "timeline": binding.get("timeline", ""),
                "ticket_authority": binding.get("ticket_authority", ""),
                "ticket": binding.get("ticket", ""), "vk_result": event["result"],
            })
    for row in submission_rows:
        binding = submission_bindings.get(row["command_instance"], {})
        for field in ("source_epoch", "source_sequence", "timeline", "ticket_authority", "ticket"):
            if not row[field]:
                row[field] = binding.get(field, "")
    write_csv(outdir / "vulkan_submission_dependencies.csv", submission_rows,
              ["record_type", "seq", "mono_ns", "queue_sequence", "queue_handle",
               "queue_family", "queue_index", "command_instance", "runtime_owner",
               "runtime_generation", "context_generation", "command_slot", "wait_count",
               "signal_count", "completion_value", "dependency", "dependency_index",
               "semaphore", "semaphore_value", "stage_mask", "source_epoch",
               "source_sequence", "timeline", "ticket_authority", "ticket", "vk_result",
               "execution_id", "submit_api", "command_buffer", "fence",
               "host_submit_begin_ns", "source_slot", "slot_generation",
               "renderer_execution_generation", "target_generation", "work_generation"])
    write_csv(outdir / "libplacebo_execution_contexts.csv", lp_context_rows,
              ["seq", "mono_ns", "execution_id", "physical_device_identity",
               "context_generation", "device", "queue", "queue_family", "queue_index"])
    gpu_timestamp_rows = build_source_gpu_timing(normalized)
    timestamp_fields = list(gpu_timestamp_rows[0]) if gpu_timestamp_rows else [
        "command_instance", "measurement_scope", "timestamp_start_available",
        "timestamp_end_available", "timestamp_availability_status",
        "gpu_timing_status", "gpu_command_duration_ns"]
    write_csv(outdir / "vulkan_gpu_timestamps.csv", gpu_timestamp_rows, timestamp_fields)
    write_csv(outdir / "source_gpu_timing.csv", gpu_timestamp_rows, timestamp_fields)
    coverage_stage_rows = build_typed_command_stage_rows(normalized, gpu_timestamp_rows)
    def stage_coverage(stage_names):
        selected = [row for row in coverage_stage_rows
                    if row['stage'] in stage_names and row['association_status'] == 'EXACT']
        return len(selected), sum(row['gpu_timing_status'] == 'GPU_LOCAL_INTERVAL_VALID'
                                  for row in selected)
    coverage = []
    for stage_id, command_stage in sorted(VULKAN_COMMAND_STAGE_NAMES.items()):
        samples, valid = stage_coverage({command_stage})
        coverage.append({"stage": command_stage, "samples": samples,
                         "valid_gpu_intervals": valid,
                         "coverage_status": "EXACT_COMMAND_STAGE;TIMESTAMP_WHEN_QUEUE_SUPPORTS_IT",
                         "scope": "WHOLE_COMMAND_INCLUDING_BARRIERS_AND_DEPENDENCY_STALLS",
                         "clock_correlation": "UNCALIBRATED_GPU_DOMAIN_ONLY"})
    fp16_samples = sum(row['measurement_scope'] == 'FP16_COMPOSITION_COMMAND'
                       for row in gpu_timestamp_rows)
    fp16_valid = sum(row['measurement_scope'] == 'FP16_COMPOSITION_COMMAND' and
                     row['gpu_timing_status'] == 'GPU_LOCAL_INTERVAL_VALID'
                     for row in gpu_timestamp_rows)
    coverage.append({"stage": "FP16_COMPOSITION_SUBSET", "samples": fp16_samples,
                     "valid_gpu_intervals": fp16_valid,
                     "coverage_status": "EXACT_SOURCE_BINDING_WHEN_PRESENT",
                     "scope": "OVERLAPS_COMPOSITION_COMMAND;NOT_EXCLUSIVE_SHADER_TIME",
                     "clock_correlation": "UNCALIBRATED_GPU_DOMAIN_ONLY"})
    coverage.append({"stage": "GUI_COMPOSITION", "samples": stage_coverage({"COMPOSITION"})[0],
                     "valid_gpu_intervals": stage_coverage({"COMPOSITION"})[1],
                     "coverage_status": "EXACT_COMPOSITION_COMMAND_STAGE",
                     "scope": "VIDEO_GUI_COMPOSITION_COMMAND;SUBTITLE_WORK_MAY_BE_EMBEDDED",
                     "clock_correlation": "UNCALIBRATED_GPU_DOMAIN_ONLY"})
    coverage += [
        {"stage": "SUBTITLE_COMPOSITION", "samples": 0, "valid_gpu_intervals": 0,
         "coverage_status": "NOT_SEPARATELY_INSTRUMENTED",
         "scope": "MAY_BE_EMBEDDED_IN_GUI_OR_VIDEO_GUI_COMMANDS",
         "clock_correlation": "UNAVAILABLE"},
        {"stage": "VULKAN_VIDEO_DECODE", "samples": 0, "valid_gpu_intervals": 0,
         "coverage_status": "UNAVAILABLE_EXTERNAL_FFMPEG_COMMAND_BUFFER",
         "scope": "CPU_RECEIVE_AND_EXACT_SEMAPHORE_DEPENDENCIES_REMAIN_OBSERVABLE",
         "clock_correlation": "UNAVAILABLE"},
        {"stage": "LIBPLACEBO_INTERNAL_VIDEO_PROCESSING", "samples": 0,
         "valid_gpu_intervals": 0,
         "coverage_status": "UNAVAILABLE_INTERNAL_COMMAND_BOUNDARY_NOT_EXPOSED",
         "scope": "QUEUE_SUBMISSION_AND_DEPENDENCIES_ARE_RECORDED;NO_FUZZY_TIMER_JOIN",
         "clock_correlation": "UNAVAILABLE"},
        {"stage": "OUTPUT_TO_SWAPCHAIN_COPY", "samples": vulkan_resource_summary['swapchain_copy_records'],
         "valid_gpu_intervals": sum(row['measurement_scope'] == 'NATIVE_COPY_COMMAND' and
             row['gpu_timing_status'] == 'GPU_LOCAL_INTERVAL_VALID' for row in gpu_timestamp_rows),
         "coverage_status": "EXACT_COPY_OPERATION_AND_LOGICAL_EXTENT_BYTES",
         "scope": "LOGICAL_BYTES_NOT_PHYSICAL_MEMORY_BANDWIDTH",
         "clock_correlation": "GPU_COMMAND_LOCAL;NO_HOST_GPU_CLOCK_MAPPING"},
        {"stage": "NATIVE_PRESENTATION_SUBMISSION", "samples": sum(
             event['component'] == 6 and event['reason'] in (100, 101) for event in normalized),
         "valid_gpu_intervals": 0,
         "coverage_status": "CPU_NATIVE_SUBMISSION_BOUNDARY;NOT_A_GPU_TIMESTAMP",
         "scope": "MATCHED_WSI_FEEDBACK_REMAINS_A_SEPARATE_EVENT",
         "clock_correlation": "HOST_MONOTONIC"},
    ]
    write_csv(outdir / "gpu_timing_coverage.csv", coverage,
              ["stage", "samples", "valid_gpu_intervals", "coverage_status", "scope",
               "clock_correlation"])
    capability_rows = []
    for e in normalized:
        if e['component'] == 17 and e['reason'] == 9:
            f = e['facts']
            capability_rows.append({'seq': e['seq'], 'context_generation': f[0],
                'queue_family': f[1], 'queue_index': f[2], 'timestamp_valid_bits': f[3],
                'timestamp_period_ns': struct.unpack('<f', struct.pack('<I', f[4] & 0xffffffff))[0],
                'query_capture_enabled': bool(f[5]), 'command_slot_capacity': f[6]})
    write_csv(outdir / 'gpu_timestamp_capabilities.csv', capability_rows,
        ['seq', 'context_generation', 'queue_family', 'queue_index', 'timestamp_valid_bits',
         'timestamp_period_ns', 'query_capture_enabled', 'command_slot_capacity'])
    typed_by_stage = defaultdict(list)
    for row in coverage_stage_rows:
        if row['association_status'] == 'EXACT':
            typed_by_stage[row['stage']].append(row)
    stage_summary = []
    for stage_id, stage in sorted(VULKAN_COMMAND_STAGE_NAMES.items()):
        associated = typed_by_stage.get(stage, [])
        values = sorted(float(row['gpu_command_duration_ns']) for row in associated
                        if row['gpu_timing_status'] == 'GPU_LOCAL_INTERVAL_VALID')
        p = _percentiles(values)
        stage_summary.append({'stage': stage, 'exact_submissions': len(associated),
            'timestamp_rows': sum(row['gpu_timing_status'] != 'NO_GPU_TIMESTAMP_ROW'
                                  for row in associated),
            'valid_exact_source_samples': len(values),
            'submissions_without_valid_interval': len(associated) - len(values),
            'median_ns': p['p50'], 'p95_ns': p['p95'], 'p99_ns': p['p99'],
            'maximum_ns': p['max'],
            'scope': 'WHOLE_COMMAND_INCLUDING_BARRIERS_AND_DEPENDENCY_STALLS'})
    fp16_rows = [row for row in gpu_timestamp_rows
                 if row['measurement_scope'] == 'FP16_COMPOSITION_COMMAND' and
                 row['source_join_status'] == 'EXACT_COMMAND_BINDING']
    fp16_values = sorted(float(row['gpu_command_duration_ns']) for row in fp16_rows
                         if row['gpu_timing_status'] == 'GPU_LOCAL_INTERVAL_VALID')
    p = _percentiles(fp16_values)
    stage_summary.append({'stage': 'FP16_COMPOSITION_SUBSET',
        'exact_submissions': len(fp16_rows), 'timestamp_rows': len(fp16_rows),
        'valid_exact_source_samples': len(fp16_values),
        'submissions_without_valid_interval': len(fp16_rows) - len(fp16_values),
        'median_ns': p['p50'], 'p95_ns': p['p95'], 'p99_ns': p['p99'],
        'maximum_ns': p['max'],
        'scope': 'OVERLAPS_COMPOSITION_COMMAND;NOT_EXCLUSIVE_SHADER_TIME'})
    write_csv(outdir / 'gpu_stage_timing_summary.csv', stage_summary,
        ['stage', 'exact_submissions', 'timestamp_rows', 'valid_exact_source_samples',
         'submissions_without_valid_interval', 'median_ns', 'p95_ns', 'p99_ns',
         'maximum_ns', 'scope'])

    queue_gap_rows = build_queue_gap_analysis(
        normalized, gpu_timestamp_rows, submission_rows)
    write_csv(outdir / "queue_gap_analysis.csv", queue_gap_rows,
              ["source_epoch", "source_sequence", "timeline", "ticket_authority", "ticket",
               "queue_handle", "queue_family", "queue_index", "previous_traced_command",
               "previous_command_queue_sequence", "previous_command_source_epoch",
               "previous_command_source_sequence", "previous_command_timeline",
               "previous_command_ticket_authority", "previous_command_ticket",
               "previous_command_gpu_end",
               "previous_completion_observed_ns", "next_composition_command",
               "next_composition_queue_sequence", "next_composition_submit_host_ns",
               "next_composition_submit_timestamp_basis", "next_composition_gpu_begin",
               "host_submission_gap_ns", "gpu_queue_gap_ns",
               "libplacebo_submits_in_interval", "intervening_libplacebo_execution_ids",
               "intervening_libplacebo_queue_sequences", "other_kodi_submits_in_interval",
               "intervening_kodi_command_instances", "intervening_kodi_queue_sequences",
               "explicit_dependency_edges_for_next_composition",
               "next_composition_dependency_facts", "eligibility_known_ns",
               "eligibility_event_seq", "owner_action_ns", "owner_action_event_seq",
               "owner_action_result", "first_classified_cause", "evidence_note"])

    shutdown_ownership_rows = build_shutdown_presentation_ownership(normalized)
    write_csv(outdir / "shutdown_presentation_ownership.csv", shutdown_ownership_rows,
              ["executor_request_id", "runtime_owner", "runtime_generation", "source_epoch",
               "source_sequence", "timeline_generation", "ticket_authority", "ticket",
               "target_pool_generation", "target_slot", "target_slot_generation",
               "target_generation", "swapchain_generation", "surface_generation",
               "image_index", "image_generation", "acquire_state", "acquire_state_detail",
               "image_lifecycle_state", "image_lifecycle_state_detail", "acquire_sync_handle",
               "acquire_fence_handle", "acquire_observation_seq", "copy_state",
               "copy_completion_token",
               "copy_command_instance", "present_state", "present_state_detail", "present_fence",
               "present_fence_enabled", "present_fence_state", "wsi_release_state",
               "feedback_id", "feedback_state", "cancellation_state",
               "cancellation_state_detail", "terminal_state",
               "ownership_block_reason", "last_event_ns", "last_event_seq", "snapshot_seq"])

    shutdown_admission_rows = []
    for event in normalized:
        if event["component"] != 20:
            continue
        f = event["facts"]
        reason = event["reason"]
        row = {
            "seq": event["seq"], "mono_ns": event["mono_ns"],
            "snapshot_kind": event["component_detail"],
            "blocker_mask": event["result"] if reason == 1 else "",
            "blocker_reason": "", "owner_id": "", "admission_generation": "",
            "state": "", "last_transition_ns": "",
            "request_id": "", "request_purpose": "", "resource_id": "", "surface_id": "",
            "owner_instance_id": "", "retirement_completion_attempted": "",
            "retirement_completion_result": "", "retirement_reject_reason": "",
            "drawable_id": "", "source_epoch": "", "source_sequence": "",
            "timeline_generation": "", "outstanding_requests": "",
            "queued_requests": "", "active_request": "",
            "progression_route_exists": "", "facts": event["facts_text"],
        }
        if reason == 1:
            mask = event["result"]
            blocker_names = ((1, "RESTORATION_TASKS"), (2, "RETIREMENT_SUBMISSION"),
                             (4, "RETIREMENT_COMPLETION"), (8, "PREPARATION_OWNER"),
                             (16, "GUI_COMPOSITE"))
            row.update({
                "state": f"runtime_owner_admission={int(f[0])};gui_quiet={int(f[4])};"
                         f"wayland_executor={f[7]}",
                "outstanding_requests": f[8], "queued_requests": f[9],
                "active_request": f[10],
                "progression_route_exists": int(f[7] != 2),
                "blocker_reason": ";".join(name for bit, name in blocker_names
                                             if mask & bit),
            })
        elif reason == 2:
            row.update({"owner_id": f[5], "admission_generation": f[4],
                        "state": event["result"], "surface_id": f[2],
                        "drawable_id": f[1], "resource_id": f[11],
                        "source_epoch": f[6], "source_sequence": f[7],
                        "timeline_generation": f[8]})
        elif reason == 3:
            row.update({"state": event["result"], "owner_id": f[1],
                        "source_epoch": f[2], "source_sequence": f[3],
                        "timeline_generation": f[4], "resource_id": f[6],
                        "outstanding_requests": f[7]})
        elif reason == 4:
            row.update({"owner_id": f[0], "admission_generation": f[1],
                        "surface_id": f[2], "resource_id": f[5],
                        "state": f"shutdownPending={f[6]};shutdownComplete={f[7]}"})
        elif reason == 5:
            row.update({"request_id": f[0], "resource_id": f[2],
                        "admission_generation": f[9], "surface_id": f[10],
                        "state": f"complete={f[5]};cleanup={f[7]};enqueue={f[8]}"})
        elif reason == 6:
            row.update({"request_id": f[0], "resource_id": f[1],
                        "source_epoch": f[3], "source_sequence": f[4],
                        "timeline_generation": f[5], "owner_instance_id": f[7],
                        "state": f"consumer={event['result']};backend_completion_pending={f[6]}",
                        "retirement_reject_reason": (
                            "GUI_BACKEND_COMPLETION_PENDING" if f[6] else
                            "GUI_RETIRING_RESOURCE_NOT_TERMINAL")})
        elif reason == 7:
            row.update({"owner_id": f[0],
                        "state": {0: "RUNNING", 1: "CLOSING", 2: "CLOSED"}.get(f[1], "UNKNOWN"),
                        "request_id": f[2], "active_request": f[2] if f[3] else "",
                        "queued_requests": f[4], "outstanding_requests": f[5],
                        "request_purpose": WAYLAND_OWNER_TASK_PURPOSES.get(f[6], "UNKNOWN"),
                        "progression_route_exists": int(f[1] != 2),
                        "blocker_reason": "ACTIVE_REQUEST" if f[3] else "QUEUED_REQUEST"})
        elif reason == 8:
            reject_reasons = {
                0: "NONE", 1: "RESOURCE_IDENTITY_UNAVAILABLE",
                2: "OWNER_INSTANCE_MISMATCH", 3: "CREATION_OWNER_MISMATCH",
                4: "RESOURCE_GENERATION_MISMATCH", 5: "RUNTIME_NOT_QUIESCENT",
                6: "COMPOSITION_GRAPH_UNAVAILABLE", 7: "TARGET_OWNERSHIP_OUTSTANDING",
                8: "PARTICIPANT_SNAPSHOT_UNAVAILABLE", 9: "RETIRING_RECORD_ABSENT",
                10: "PARTICIPANT_STILL_OWNS_RESOURCE", 11: "COMPLETION_STATUS_REJECTED",
                12: "COMPLETION_ACCEPTED_RESOURCE_NOT_TERMINAL",
                13: "CONSUMER_USE_OUTSTANDING",
            }
            status_names = {0: "ACCEPTED", 1: "READY", 2: "QUALIFIED", 3: "COMMITTED",
                            4: "RETIRING", 5: "COMPLETE", 6: "REQUALIFIED", 7: "DUPLICATE",
                            8: "STALE", 9: "CLOSED", 10: "UNSUPPORTED", 11: "INVALID"}
            attempted = bool(f[10] & 2)
            row.update({
                "snapshot_kind": "GUI_RETIREMENT_PROGRESS",
                "owner_id": f[0], "admission_generation": f[1], "resource_id": f[2],
                "owner_instance_id": f[3],
                "retirement_completion_attempted": int(attempted),
                "retirement_completion_result": (
                    status_names.get(event["result"], f"UNKNOWN_{event['result']}")
                    if attempted else "NOT_ATTEMPTED"),
                "retirement_reject_reason": reject_reasons.get(f[11], f"UNKNOWN_{f[11]}"),
                "state": ("COMPLETE" if event["event"] == 4 else "REJECTED"),
                "source_epoch": "", "source_sequence": "", "timeline_generation": "",
                "blocker_reason": reject_reasons.get(f[11], f"UNKNOWN_{f[11]}"),
                "facts": event["facts_text"],
            })
        shutdown_admission_rows.append(row)
    # Join participant snapshots and backend progress only by exact physical resource identity.
    # All transition rows remain present; this adds references, not inferred ownership.
    retirement_events_by_resource = defaultdict(list)
    for row in shutdown_admission_rows:
        if (row["owner_instance_id"] not in ("", "0") and
                row["resource_id"] not in ("", "0")):
            retirement_events_by_resource[(row["owner_instance_id"], row["resource_id"])].append(
                row["seq"])
    for row in shutdown_admission_rows:
        related = (retirement_events_by_resource.get(
            (row["owner_instance_id"], row["resource_id"]), [])
                   if row["owner_instance_id"] not in ("", "0") and
                   row["resource_id"] not in ("", "0") else [])
        row["related_retirement_event_seqs"] = ":".join(
            str(sequence) for sequence in related if sequence != row["seq"])
        if (row["snapshot_kind"] == "GUI_RETIREMENT_PROGRESS" and
                not row["source_sequence"] and related):
            # The progress record is keyed by exact runtime owner + GUI resource generation.
            # Join its source identity from ColorManager's participant/consumer snapshot rather
            # than duplicating that semantic identity in the Vulkan retirement observation.
            source_record = next((candidate for candidate in shutdown_admission_rows
                                  if candidate["seq"] in related and
                                  candidate["source_sequence"] not in ("", "0")), None)
            if source_record:
                for field in ("source_epoch", "source_sequence", "timeline_generation"):
                    row[field] = source_record[field]
    write_csv(outdir / "shutdown_owner_admission.csv", shutdown_admission_rows,
              ["seq", "mono_ns", "snapshot_kind", "blocker_mask", "blocker_reason",
               "owner_id", "admission_generation", "state", "owner_instance_id",
               "retirement_completion_attempted", "retirement_completion_result",
               "retirement_reject_reason", "related_retirement_event_seqs", "request_id",
               "request_purpose", "resource_id", "surface_id",
               "drawable_id", "source_epoch", "source_sequence", "timeline_generation",
               "outstanding_requests", "queued_requests", "active_request",
               "progression_route_exists", "facts"])

    write_csv(outdir / "timeline.csv", normalized,
              ["seq", "mono_ns", "thread", "component_name", "event_name",
               "result", "reason", "reason_detail", "component_detail", "facts_text"])
    lifecycle = []
    for identity, records in sorted(frames.items()):
        lifecycle.append({"source_epoch": identity[0], "source_sequence": identity[1],
                          "timeline": identity[2], "events": len(records),
                          "first_seq": min(r["seq"] for r in records),
                          "last_seq": max(r["seq"] for r in records),
                          "stages": ";".join(f"{r['component_name']}:{r['event_name']}"
                                              for r in sorted(records, key=lambda x: x["seq"]))})
    write_csv(outdir / "frame_lifecycle.csv", lifecycle,
              ["source_epoch", "source_sequence", "timeline", "events", "first_seq",
               "last_seq", "stages"])

    resource_rows = []
    for identity, records in sorted(resources.items()):
        resource_rows.append({"recording_id": identity[0], "runtime_owner": identity[1],
                              "runtime_generation": identity[2], "context_generation": identity[3],
                              "event_count": len(records),
                              "events": ";".join(r["event_name"] for r in sorted(records,
                                                                              key=lambda x: x["seq"]))})
    write_csv(outdir / "resource_command_ownership.csv", resource_rows,
              ["recording_id", "runtime_owner", "runtime_generation", "context_generation",
               "event_count", "events"])

    output_slot_rows = []
    nonterminal_slots = []
    for identity, records in sorted(output_slots.items()):
        latest = max(records, key=lambda r: (r["mono_ns"], r["seq"]))
        f = latest["facts"]
        source = slot_sources.get(identity, [])
        latest_source = max(source, key=lambda row: row[7]) if source else None
        observations = (output_slot_observations.get(identity, []) +
                        output_slot_observations.get((0, identity[1], identity[2], identity[3]), []))
        readiness_rejections = [r for r in observations if r["reason"] == 203]
        producer_blocks = [r for r in observations if r["reason"] in (202, 204)]
        publications = [r for r in observations if r["reason"] == 205]
        selections = [r for r in observations if r["reason"] == 206]
        readiness = [r for r in observations if r["reason"] == 207]
        completion_observations = [r for r in observations if r["reason"] == 201]
        supersession_rejections = [r for r in observations if r["reason"] == 209]
        state_after = f[8]
        dependency = (f"completion timeline={f[9]} presentation_generation={f[10]}"
                      if state_after == 2 else
                      "acquired lease has not yet been submitted"
                      if state_after == 1 else
                      "GPU-complete target remains owned by publication/presentation consumer"
                      if state_after == 3 else
                      "contained resource; exact terminal release required"
                      if state_after == 4 else "none (FREE)")
        row = {"pool_generation": identity[0], "slot": identity[1],
               "slot_generation": identity[2], "target_generation": identity[3],
               "last_seq": latest["seq"], "last_event": latest["event_name"],
               "last_status": latest["result"], "state_before": f[7],
               "state_after": state_after, "owner": f[4], "runtime_generation": f[5],
               "context_generation": f[6], "completion_timeline": f[9],
               "completion_presentation_generation": f[10], "dependency": dependency,
               "source_epoch": latest_source[0] if latest_source else 0,
               "source_sequence": latest_source[1] if latest_source else 0,
               "source_timeline": latest_source[2] if latest_source else 0,
               "source_target_generation": latest_source[3] if latest_source else 0,
               "source_target_slot": latest_source[4] if latest_source else 0,
               "readiness_rejection_count": len(readiness_rejections),
               "last_readiness_rejection_seq": max(
                   (r["seq"] for r in readiness_rejections), default=0),
               "last_scheduler_current": (":").join(str(v) for v in
                                           max(readiness_rejections,
                                               key=lambda r: r["seq"])["facts"][7:10])
                   if readiness_rejections else "",
               "producer_block_count": len(producer_blocks),
               "last_producer_block_seq": max((r["seq"] for r in producer_blocks), default=0),
               "last_producer_block_reason": max(producer_blocks,
                                                  key=lambda r: r["seq"])["facts"][
                                                      7 if max(producer_blocks,
                                                               key=lambda r: r["seq"])["reason"] == 202
                                                      else 9]
                   if producer_blocks else "",
               "publication_count": len(publications),
               "last_publication_seq": max((r["seq"] for r in publications), default=0),
               "presentation_selection_count": len(selections),
               "last_selection_seq": max((r["seq"] for r in selections), default=0),
               "readiness_transition_count": len(readiness),
               "last_readiness_reason": max(readiness, key=lambda r: r["seq"])["facts"][10]
                   if readiness else "",
               "no_new_completion_count": len(completion_observations),
               "supersession_rejection_count": len(supersession_rejections),
               "last_supersession_rejection_seq": max(
                   (r["seq"] for r in supersession_rejections), default=0)}
        output_slot_rows.append(row)
        if state_after != 0:
            nonterminal_slots.append(row)
    write_csv(outdir / "output_slot_lifecycle.csv", output_slot_rows,
              ["pool_generation", "slot", "slot_generation", "target_generation",
               "last_seq", "last_event", "last_status", "state_before", "state_after",
               "owner", "runtime_generation", "context_generation", "completion_timeline",
               "completion_presentation_generation", "dependency", "source_epoch",
               "source_sequence", "source_timeline", "source_target_generation",
               "source_target_slot", "readiness_rejection_count",
               "last_readiness_rejection_seq", "last_scheduler_current",
               "producer_block_count", "last_producer_block_seq",
               "last_producer_block_reason", "publication_count", "last_publication_seq",
               "presentation_selection_count", "last_selection_seq",
               "readiness_transition_count", "last_readiness_reason",
               "no_new_completion_count", "supersession_rejection_count",
               "last_supersession_rejection_seq"])

    output_environment_rows = []
    output_environment_event_count = 0
    for e in events:
        if e["component"] != 12:
            continue
        output_environment_event_count += 1
        f = e["facts"]
        # Reasons 1-3 are stable-authority comparison records. Reason 4 is
        # RECIPE_REFRESH and stores a RecipeRefreshWaitReason in `result`, not
        # a StableOutputAuthorityDifference. Decoding that value through the
        # comparison table produced plausible but false labels (for example,
        # ACTIVATION_TRANSACTION_NOT_RETARGETABLE as ADAPTER_PREPARATION_PRESENCE).
        comparison_code = e["result"] if e["reason"] in (1, 2, 3) else ""
        row = {
            "seq": e["seq"], "mono_ns": e["mono_ns"], "stage": e["reason"],
            "event": EVENTS.get(e["event"], "unknown"),
            "first_difference_code": comparison_code,
            "first_difference": STABLE_OUTPUT_DIFFERENCES.get(comparison_code, "")
                if comparison_code != "" else "",
            "previous_source": f"{f[0]}:{f[1]}:{f[2]}" if e["reason"] == 1 else "",
            "candidate_source": f"{f[3]}:{f[4]}:{f[5]}" if e["reason"] == 1 else "",
            "previous_mailbox": f[6] if e["reason"] == 1 else "",
            "candidate_mailbox": f[7] if e["reason"] == 1 else "",
            "previous_target_generation": f[8] if e["reason"] == 1 else "",
            "candidate_target_generation": f[9] if e["reason"] == 1 else "",
            "recipe_revision": f[0] if e["reason"] in (4, 5) else "",
            "request_generation": f[1] if e["reason"] in (4, 5) else "",
            "requested_display_generation": f[2] if e["reason"] in (4, 5) else "",
            "requested_settings_generation": f[3] if e["reason"] in (4, 5) else "",
            "controller_state": f[4] if e["reason"] in (4, 5) else "",
            "active_runtime_generation": f[5] if e["reason"] in (4, 5) else "",
            "staged_recipe_revision": f[6] if e["reason"] in (4, 5) else "",
            "staged_owner": f[7] if e["reason"] in (4, 5) else "",
            "staged_generation": f[8] if e["reason"] in (4, 5) else "",
            "staged_state": f[9] if e["reason"] in (4, 5) else "",
            "staged_locally_quiescent": f[10] if e["reason"] in (4, 5) else "",
            "recipe_wait_reason": RECIPE_WAIT_REASONS.get(e["result"], "")
                if e["reason"] in (4, 5) else "",
            "wait_observation": ("START" if e["reason"] == 4 else
                                 "CHECKPOINT" if e["reason"] == 5 and e["event"] == 12 else
                                 "END" if e["reason"] == 5 and e["event"] == 4 else ""),
            "wait_repetitions": f[11] if e["reason"] == 5 else "",
            "facts": ":".join(str(value) for value in f),
            "repetition_count": 1, "last_seq": e["seq"], "last_mono_ns": e["mono_ns"]}
        signature = (row["stage"], row["event"], row["first_difference_code"], row["facts"])
        if output_environment_rows and signature == output_environment_rows[-1]["_signature"]:
            output_environment_rows[-1]["repetition_count"] += 1
            output_environment_rows[-1]["last_seq"] = e["seq"]
            output_environment_rows[-1]["last_mono_ns"] = e["mono_ns"]
        else:
            row["_signature"] = signature
            output_environment_rows.append(row)
    for row in output_environment_rows:
        row.pop("_signature", None)
    write_csv(outdir / "output_environment_timeline.csv", output_environment_rows,
              ["seq", "mono_ns", "stage", "event", "first_difference_code",
               "first_difference", "previous_source", "candidate_source",
               "previous_mailbox", "candidate_mailbox", "previous_target_generation",
               "candidate_target_generation", "recipe_revision", "request_generation",
               "requested_display_generation", "requested_settings_generation",
               "controller_state", "active_runtime_generation", "staged_recipe_revision",
               "staged_owner", "staged_generation", "staged_state",
               "staged_locally_quiescent", "recipe_wait_reason", "wait_observation",
               "wait_repetitions", "facts",
               "repetition_count", "last_seq", "last_mono_ns"])

    pipeline_rows, pipeline_summary = build_frame_pipeline(events)
    if any(e["component"] == 21 and e["reason"] == 82 for e in events):
        native_causality.write_report(outdir, native_causality.reconstruct(
            header, events, pipeline_rows, _percentiles))
    physical_rows, physical_summary = build_physical_presentation(
        events, presentation_start_ns, presentation_end_ns)
    wayland_output_route_rows = build_wayland_output_routes(events)
    wayland_description_presentation_rows = build_wayland_image_description_presentations(events)
    video_color_policy_rows = build_video_color_policy_decisions(events)
    native_attempt_rows = build_native_present_attempts(events)
    gui_progression = build_gui_progression_reports(events, native_attempt_rows)
    gui_progression["gui_snapshot_presentation_correlations"] = (
        build_gui_snapshot_presentation_correlations(events))
    gui_progression["generic_sdr_publication_lifecycle"] = build_generic_sdr_publication_lifecycle(events)
    gui_report_columns = {
        "gui_input_to_physical": ["input_identity", "event_type", "input_arrival_ns",
                                  "wayland_delivery_ns", "application_queue_ns",
                                  "application_consumed_ns", "application_iteration",
                                  "frame_move_start_ns", "gui_invalidation_seq",
                                  "gui_invalidation_count", "render_start_ns",
                                  "gui_render_eligibility", "gui_render_decision_seq",
                                  "gui_render_decision_facts", "application_render_result",
                                  "present_render_start_ns", "surface_commit_identity",
                                  "surface_commit_ns", "feedback_id", "native_attempt_ns",
                                  "feedback_outcome", "key_scancode", "key_symbol", "key_unicode",
                                  "key_modifiers", "action_dispatch_count", "action_ids",
                                  "action_handled", "window_before_after", "focus_before_after",
                                  "repeat_ordinal", "navigation_mutation_count",
                                  "navigation_mutation_ids", "navigation_control_ids",
                                  "navigation_action_ids", "navigation_hold_time_ms",
                                  "selection_before_after", "hold_accumulator_before_after_micros",
                                  "move_calls", "hold_frame_duration_ms", "selection_changed",
                                  "repeat_rate_cps", "repeat_delay_ms", "repeat_interval_ms",
                                  "gui_content_generation", "gui_content_target",
                                  "gui_content_generation_seq",
                                  "gui_content_navigation_mutation_identity",
                                  "gui_target_submission_seq", "gui_target_command_instance",
                                  "gui_target_completion_token", "gui_target_completion_seq",
                                  "gui_target_completed_token", "gui_target_gpu_completion",
                                  "gui_target_submission_join", "gui_target_completion_join",
                                  "join_quality"],
        "gui_navigation_mutations": ["seq", "mono_ns", "mutation_identity", "input_identity",
                                      "application_iteration", "repeat_ordinal",
                                      "container_identity", "action_id", "action_hold_time_ms",
                                      "selected_before", "selected_after", "selection_changed",
                                      "hold_accumulator_before_micros",
                                      "hold_accumulator_after_micros", "frame_duration_ms",
                                      "move_calls", "action_handled"],
        "gui_navigation_target_chain": ["mutation_identity", "input_identity",
                                         "application_iteration", "content_generation_seq",
                                         "content_generation", "target_identity", "submission_seq",
                                         "command_instance", "completion_token", "completion_seq",
                                         "completed_token", "gpu_completion_observed",
                                         "completion_join", "submission_join", "composition_join",
                                         "composition_seq", "composition_opportunity_identity",
                                         "composition_transaction_count",
                                         "composition_transaction_seqs",
                                         "composition_source_ticket", "semantic_association"],
        "gui_navigation_snapshot_bindings": ["snapshot_sequence", "bound_seq",
            "mutation_identity", "input_identity", "mutation_application_iteration",
            "coalesced_from_mutation_identity", "coalesced_mutation_count",
            "coalesced_mutation_identities", "coalescing_join", "target_identity",
            "completion_token", "submission_seq", "command_instance", "submission_join",
            "completion_seq", "completion_join", "content_generation",
            "content_materialization_seq", "materialization_join"],
        "gui_snapshot_presentation_correlations": [
            "snapshot_sequence", "snapshot_identity", "navigation_watermark",
            "content_generation", "composition_command_identity",
            "composition_completion_token", "composition_destination_identity",
            "composition_submit_seq", "composition_complete_seq",
            "output_command_identity", "output_completion_token",
            "output_source_identity", "output_target_identity", "output_submit_seq",
            "output_complete_seq", "feedback_id", "surface_generation", "wsi_submit_seq",
            "wsi_serial", "swapchain_generation", "wsi_image_index",
            "wsi_image_generation", "feedback_seq", "feedback_result",
            "source_lease_matches_composition", "output_target_matches_wsi",
            "snapshot_retired", "output_observed_at_retirement",
            "wsi_observed_at_retirement", "later_same_watermark_snapshot_count"],
        "gui_semantic_presentation": ["mutation_identity", "input_identity",
            "application_iteration", "mutation_seq", "mutation_mono_ns", "selected_before",
            "selected_after", "classification", "coalesced_into_mutation_identity",
            "coalescing_snapshot_seq", "gui_content_generation",
            "gui_target_identity", "gui_target_submit_seq", "gui_target_complete_seq",
            "gui_target_completion_join", "composition_seq", "output_publication_seq",
            "output_publication_count", "output_publication_seqs", "output_target_identity",
            "native_attempt_seq", "native_attempt_count", "native_attempt_seqs",
            "feedback_id", "feedback_outcome", "feedback_event_seq",
            "freshness_at_native_issue", "arrival_to_delivery_ms", "delivery_to_mutation_ms",
            "mutation_to_gui_submit_ms", "gui_submit_to_completion_observation_ms",
            "gui_completion_to_composition_ms", "composition_to_publication_ms",
            "publication_to_native_ms", "native_to_feedback_ms", "mutation_to_feedback_ms",
            "arrival_to_feedback_ms", "mutation_to_presented_ms", "arrival_to_presented_ms",
            "latency_evidence", "semantic_join_quality"],
        "owner_pacing": ["operation_id", "application_iteration", "operation", "reason",
                         "start_seq", "end_seq", "start_ns", "end_ns", "duration_ns",
                         "result", "facts", "interval_since_previous_ns", "calls_per_second"],
        "owner_pacing_summary": ["operation", "calls", "calls_per_second", "interval_p50_ns",
                                 "interval_p90_ns", "interval_p99_ns", "interval_max_ns"],
        "application_render_waits": ["seq", "mono_ns", "application_iteration",
                                     "wake_generation_before", "wake_generation_after",
                                     "wake_generation_changed", "wait_deadline_ns",
                                     "wait_elapsed_ns", "wait_result", "wake_source_join",
                                     "stop_observed", "facts"],
        "application_process_operations": ["span_identity", "application_iteration",
            "operation", "parent_process_identity", "owner_thread_identity",
            "related_identity", "detail", "subject_hash", "start_seq", "end_seq",
            "start_mono_ns", "end_mono_ns", "duration_ns", "result", "boundary_status"],
        "input_key_release_stages": ["input_identity", "phase", "phase_code",
                                     "ordinal_or_action_id", "handler_or_window",
                                     "key_or_focus", "vkey_or_modifiers", "operation_id",
                                     "application_iteration", "start_seq", "end_seq",
                                     "duration_ns", "result", "identity_quality"],
        "gui_transaction_lifecycle": ["seq", "mono_ns", "component", "event", "reason",
                                      "result", "application_iteration",
                                      "gui_generation_or_content", "source", "facts",
                                      "identity_join"],
        "wayland_gui_presentation": ["commit_identity", "commit_mono_ns", "application_iteration",
                                     "surface_generation", "feedback_id",
                                     "present_render_operation", "present_render_start_ns",
                                     "native_attempt_ns", "source", "swapchain_image",
                                     "feedback_outcome", "join_quality"],
        "candidate_lifecycle": ["seq", "mono_ns", "component", "event", "reason", "result",
                                "candidate_owner", "runtime_generation", "target_generation",
                                "coordinator_lifetime", "coordinator_transition",
                                "arm_predicate_mask", "source_witness_or_selected", "facts",
                                "identity_join"],
        "preparation_intent_lifecycle": ["intent_generation", "seq", "mono_ns", "event", "result",
                                         "source", "runtime_owner", "runtime_generation",
                                         "target_generation", "target_drawable",
                                         "policy_identity_or_predicate", "resource_generation",
                                         "resource_state_or_mask", "predicate_name", "facts"],
        "blocked_work": ["seq", "mono_ns", "application_iteration", "runtime_owner",
                         "runtime_generation", "active_target_generation",
                         "preparing_target_generation", "pending_mask", "pq_readiness",
                         "present_disposition", "callback_generation", "feedback_id",
                         "first_blocker", "next_legal_edge", "known_pending",
                         "not_observed_by_this_snapshot", "generic_sdr_opportunity",
                         "generic_sdr_publication_generation", "generic_sdr_output_handle",
                         "generic_sdr_acquired_image", "generic_sdr_present_release_state",
                         "generic_sdr_coordinator_state", "generic_sdr_executor_state",
                         "generic_sdr_blocker", "generic_sdr_next_edge",
                         "generic_sdr_present_release_dependency",
                         "generic_sdr_present_release_image_facts",
                         "generic_sdr_coordinator_pending", "generic_sdr_executor_pending",
                         "generic_sdr_native_submit_attempted",
                         "generic_sdr_gui_transaction_identity", "generic_sdr_gui_lease_identity",
                         "generic_sdr_gui_content_generation",
                         "generic_sdr_acquired_image_identity",
                         "generic_sdr_feedback_outstanding", "generic_sdr_callback_outstanding",
                         "generic_sdr_recipe_state", "generic_sdr_runtime_target_state",
                         "facts"],
        "generic_sdr_present_decision": [
            "opportunity_identity", "timestamp_ns", "present_render_start_ns",
            "application_iteration", "runtime_owner", "runtime_generation",
            "surface_generation", "drawable_generation", "target_generation",
            "feedback_identity", "callback_generation", "callback_outstanding",
            "frame_callback_pacing_link",
            "surface_commit_identity", "feedback_association", "feedback_association_facts",
            "feedback_outcome", "feedback_event_seq", "feedback_arrival_ns",
            "feedback_presented_timestamp_ns", "feedback_refresh_interval_ns",
            "feedback_compositor_sequence", "feedback_presentation_clock_id", "feedback_clock_known",
            "outstanding_feedback_count", "disposition", "runtime_gate",
            "publication_generation", "publication_state", "gui_transaction_identity",
            "gui_lease_identity", "output_handle",
            "gui_content_generation", "publication_available_seq", "publication_available_ns",
            "publication_event", "publication_event_facts", "owner_early_gate",
            "owner_early_gate_facts", "present_render_route", "present_render_route_facts",
            "target_preflight_gate", "target_preflight_facts",
            "target_preflight_expected_observed",
            "last_presented_handle", "last_presented_equals_current", "coordinator_state",
            "coordinator_pending_before", "coordinator_pending_after", "executor_state",
            "executor_state_before", "executor_state_after", "executor_pending_before",
            "executor_pending_after", "present_release_state", "present_release_dependency",
            "present_release_image_facts",
            "acquire_result_status", "acquire_attempted", "acquire_status", "acquire_vk_result",
            "acquire_result_facts",
            "acquired_image", "acquire_semaphore_identity", "acquire_fence_identity",
            "native_submit_attempted", "native_submit_vk_result", "reconcile_result",
            "native_submit_outcome",
            "native_wsi_call_entered", "native_wsi_call_return",
            "reconcile_executor_state_before", "reconcile_executor_state_after",
            "reconcile_acquired_image", "first_failed_predicate", "validation_first_predicate",
            "validation_target_context_publication_facts",
            "validation_extent_format_realization_facts",
            "coordinator_executor_snapshot",
            "next_legal_edge", "edge_classification", "exact_coordinator_blocker",
            "raw_runtime_gate_facts", "raw_coordinator_facts", "raw_publication_facts",
            "owner_entry_facts", "runtime_selection_facts", "runtime_progress_facts",
            "owner_stop_reason", "owner_stop_facts", "owner_output_snapshot",
            "owner_stop_dependencies"],
        "generic_sdr_progression_chain": ["opportunity_identity", "application_iteration",
            "ordinal", "seq", "mono_ns", "component", "function", "state_before",
            "attempted_edge", "result", "state_after", "synchronous_asynchronous",
            "dependency_identity", "next_legal_edge", "facts"],
        "generic_sdr_gui_returns": ["seq", "mono_ns", "diagnostic_opportunity_identity",
            "origin_opportunity_unavailable", "opportunity_identity_unavailable",
            "source_component", "function", "state_before",
            "attempted_transition", "exact_result", "result_name", "expected", "observed", "state_after",
            "pool_available", "gui_lease_valid", "current_content_available",
            "defined_content_available", "pending_work",
            "next_legal_edge_available_now", "next_edge_availability_unknown",
            "availability_missing_fact", "dependency_identity", "next_legal_edge",
            "edge_available_now", "requires_asynchronous_dependency",
            "dependency_type", "owner_stop_reason", "facts"],
        "generic_sdr_gui_internal_returns": ["seq", "mono_ns", "diagnostic_opportunity_identity",
            "origin_opportunity_unavailable", "opportunity_identity_unavailable",
            "source_component", "function", "return_site",
            "returned_status", "state_before", "state_after", "predicate", "expected", "observed",
            "predicate_name",
            "next_legal_edge", "next_legal_edge_available_now", "next_edge_availability_unknown",
            "availability_missing_fact", "requires_async_completion", "async_dependency", "identity", "facts"],
        "gui_resolver_pending_binding": ["seq", "mono_ns", "owner", "runtime_generation",
            "execution_context_generation", "source_identity", "admission_result", "entry_state",
            "upload_state", "recording_identity", "gui_resource_generation", "image_generation",
            "dependency_semaphore", "dependency_timeline_value", "queue_family", "queue_index",
            "descriptor_capacity", "descriptor_outstanding", "descriptor_available",
            "native_allocation_result", "identity_quality"],
        "owner_opportunities": ["opportunity_identity", "timestamp_ns", "application_iteration",
            "callback_generation", "callback_outstanding_entry", "rendered", "video_layer",
            "controller_state_entry", "runtime_owner_entry", "runtime_generation_entry",
            "active_target_generation_entry", "preparing_target_generation_entry",
            "runtime_selection_flags", "selected_runtime_owner", "selected_runtime_generation",
            "progress_calls", "progress_stops", "coordinator_state_exit", "gui_executor_state_exit",
            "composition_executor_state_exit", "sdr_output_executor_state_exit",
            "sdr_presenter_pending_exit", "native_disposition", "owner_stop_reason", "pending_flags",
            "synchronous_edge_recorded", "synchronous_edge_facts", "progress_entry_facts",
            "progress_stop_facts", "decision_facts", "output_owner_snapshot",
            "stop_dependency_snapshot", "video_gui_source_snapshot",
            "video_gui_capacity_snapshot", "video_gui_generation_snapshot",
            "video_gui_authority_snapshot",
            "video_gui_start_classification"],
        "gui_composition_chain": ["opportunity_identity", "application_iteration", "timestamp_ns",
            "source_ticket", "gui_content_generation", "gui_lease", "composition_submission",
            "composition_completion", "sdr_output_submission", "sdr_output_completion",
            "publication_handle", "presentation_acquire", "native_present", "feedback",
            "present_release", "first_failed_predicate", "join_quality", "facts"],
        "wsi_image_lifecycle": ["seq", "mono_ns", "opportunity_identity", "reason", "event",
            "result", "image_or_release_identity", "state_transition", "dependency", "facts"],
        "generic_sdr_composition_lifecycle": ["seq", "mono_ns", "event", "reason",
            "result", "composition_mode", "source", "admission", "gui_target", "output_target",
            "first_failed_predicate",
            "gui_content_generation", "runtime_or_context_generation", "application_iteration", "admission_record_seq",
            "output_lease_record_seq", "join_quality", "facts"],
        "generic_sdr_publication_lifecycle": ["seq", "mono_ns", "application_iteration", "event",
            "result", "output_handle", "output_transform_generation", "realization_generation",
            "completion_token", "output_valid", "publication_already_occupied", "readers",
            "owner_fact", "identity_quality", "facts"],
        "output_recipe_lifecycle": ["seq", "mono_ns", "event", "comparison_or_wait_code",
                                    "stage", "facts", "exact_identity_join", "recipe_wait_reason"],
        "wayland_events": ["seq", "mono_ns", "event", "reason", "result",
                           "application_iteration", "callback_or_commit_or_feedback", "facts",
                           "protocol_object_identity"],
    }
    for report_name, rows in gui_progression.items():
        write_csv(outdir / f"{report_name}.csv", rows, gui_report_columns[report_name])
    write_csv(outdir / "native_present_attempts.csv", native_attempt_rows,
              ["event_seq", "native_attempt_mono_ns", "submit_outcome", "vk_result_u32",
               "source_epoch", "source_sequence", "timeline_generation",
               "ticket_authority_generation", "ticket_identity", "feedback_id",
               "vulkan_present_serial", "surface_generation", "swapchain_generation",
               "image_index", "image_generation", "acquire_fence_used",
               "acquire_semaphore_used", "present_release_fence_required", "acquire_event_seq",
               "acquire_vk_result", "acquire_sync_identity", "present_release_event_seq",
               "present_release_reason", "present_release_vk_result",
               "acquired_image_release_event_seq", "acquired_image_release_result",
               "surface_commit_identity", "feedback_outcome", "feedback_callback_arrival_ns",
               "feedback_event_seq", "frame_callback_wait_event_seq", "frame_callback_wait_ns",
               "frame_callback_object_id", "later_attempt_before_feedback"])
    owner_iteration_rows = build_render_manager_owner_iterations(events)
    owner_wait_rows = build_owner_wait_observations(
        events, row_count_matches_header and all(header.get(key, 0) == 0 for key in
                                                ("dropped", "overwritten", "uncommitted",
                                                 "write_failures")))
    write_csv(outdir / "owner_wait_observations.csv", owner_wait_rows,
              ["iteration", "entry_ns", "return_ns", "duration_ns", "entry_generation",
               "return_generation", "timeout_ns", "notified", "stopped_at_return",
               "signal_closed_at_return", "signal_instance_identity",
               "return_signal_instance_identity", "matching_notification_count", "wake_sources",
               "wake_attribution", "wake_candidate_classification", "callback_notification_ids",
               "pending_callback_identity", "return_callback_identity",
               "callback_request_event_seqs", "callback_done_event_seqs",
               "callback_cancel_event_seqs", "callback_lifecycle_join",
               "frame_callback_pending_at_entry",
               "scheduler_source", "scheduler_slot", "scheduler_pts", "scheduler_media_time",
               "scheduler_speed", "scheduler_playback_state_generation", "scheduler_lifecycle",
               "scheduler_lifecycle_generation", "scheduler_result", "scheduler_reason",
               "scheduler_snapshot_readiness", "readiness_during_wait",
               "scheduler_decision_count_for_iteration", "evidence"])
    producer_capacity_rows = build_producer_capacity_waits(
        events, row_count_matches_header and all(header.get(key, 0) == 0 for key in
                                                 ("dropped", "overwritten", "uncommitted",
                                                  "write_failures")))
    write_csv(outdir / "producer_capacity_waits.csv", producer_capacity_rows,
              ["attempt_identity", "source", "request_type", "timeout_ms",
               "application_iteration", "entry_ns", "exit_ns", "duration_ns", "result",
               "branch", "capacity_at_first_check", "free_slots_at_entry",
               "retiring_slots_at_entry", "queued_at_entry", "admission_open_at_entry",
               "free_slots_at_capacity_check", "retiring_slots_at_capacity_check",
               "backend_capacity_checked", "backend_capacity_blocked", "reservation_slot",
               "reservation_generation", "identity_match", "schema_version",
               "duplicate_begin_count", "duplicate_exit_count", "evidence"])
    write_csv(outdir / "render_manager_owner_iterations.csv", owner_iteration_rows,
              ["seq", "mono_ns", "frame_move_count", "duration_ns", "current_source",
               "queued_count", "queued_front_source", "queued_front_pts", "present_step",
               "free_slot_count", "retiring_slot_count", "last_current_decision_seq",
               "last_current_decision_type", "last_current_decision_reason", "decision_pts",
               "decision_media_time", "decision_speed"])
    frame_callback_rows = build_wayland_frame_callback_timeline(events)
    write_csv(outdir / "wayland_frame_callback_timeline.csv", frame_callback_rows,
              ["wait_event_seq", "wait_mono_ns", "callback_trace_generation",
               "callback_request_event_seq", "callback_request_mono_ns", "wait_outcome",
               "callback_present_before_wait", "callback_handle_after_wait_before_owner_reset",
               "wait_duration_ns", "wait_timeout_ns", "callback_done_event_seq",
               "callback_done_mono_ns", "request_to_done_ns",
               "native_present_calls_between_request_and_done",
               "presenter_decisions_between_request_and_done", "commit_identity"])
    callback_gate_rows = build_wayland_callback_gate(events)
    write_csv(outdir / "wayland_frame_callback_gate.csv", callback_gate_rows,
              ["seq", "mono_ns", "present_opportunity_identity",
               "completed_callback_generation", "application_iteration",
               "pending_callback_after_gate", "presentation_permitted",
               "gate_result", "facts"])
    render_callback_gate_rows = build_wayland_render_callback_gate(events)
    write_csv(outdir / "wayland_render_callback_gate.csv", render_callback_gate_rows,
              ["seq", "mono_ns", "application_iteration",
               "completed_callback_generation", "current_callback_generation",
               "surface_generation", "callback_request_pending", "render_permitted",
               "gate_result", "facts"])
    callback_liveness_rows = build_wayland_callback_commit_liveness(events)
    write_csv(outdir / "wayland_callback_commit_liveness.csv", callback_liveness_rows,
              ["callback_request_id", "request_seq", "request_mono_ns", "surface_generation",
               "request_thread_hash", "first_wait_seq", "wait_count", "timeout_count",
               "signalled_wait_count", "total_wait_ns", "completion_seq",
               "completion_mono_ns", "completion_outcome", "request_reuse_count",
               "retirement_count",
               "candidate_feedback_ids", "candidate_defer_count", "first_defer_reason",
               "native_wsi_attempt_count", "direct_commit_ids_temporal",
               "wsi_surface_commit_correlations",
               "recipe_wait_codes_temporal_only", "recipe_wait_reasons_temporal_only",
               "owner_returned_after_timeout_then_candidate_progress",
               "cycle_classification", "cycle_evidence", "commit_identity_limit"])
    first_presentation_rows = build_first_presentation_liveness(events)
    write_csv(outdir / "first_presentation_liveness.csv", first_presentation_rows,
              ["runtime_owner", "runtime_generation", "candidate_target_generation",
               "candidate_creation", "first_observation_ns", "first_present_ready_ns",
               "first_presenter_decision_seq", "presenter_reasons", "defer_count",
               "callback_request_ids", "feedback_ids", "exact_target_gate_results",
               "exact_target_gate_reasons", "pq_owner_results", "pq_owner_result_names",
               "recipe_refresh_wait_count_temporal_only",
               "recipe_wait_codes_temporal_only", "recipe_wait_reasons_temporal_only",
               "first_wsi_attempt_seq", "first_surface_commit_correlation_seq",
               "surface_commit_correlation_ids",
               "wsi_attempt_feedback_ids", "feedback_outcomes", "terminal_outcome",
               "activation_event_join", "cycle_classification", "cycle_evidence"])
    causal_rows = build_first_present_causal_chain(events)
    write_csv(outdir / "first_present_causal_chain.csv", causal_rows,
              ["runtime_owner", "runtime_generation", "candidate_target_generation",
               "activation_transaction_identity", "callback_request_ids",
               "first_present_publication_generation", "first_present_output_slot",
               "first_present_output_slot_generation", "first_present_output_target_generation",
               "source_epoch", "source_sequence", "source_timeline", "ticket",
               "permit_request_ids", "permit_first_failure",
               "permit_predicate_expected_observed", "permit_identity",
               "permit_rejection_name", "pq_graph_invocations", "pq_invalid_reason",
               "pq_presentation_outcomes", "pq_owner_results",
               "surface_commit_decisions", "can_present_decisions",
               "wsi_eligibility_and_owner_result", "wsi_call_serials",
               "activation_phases", "activation_gate_first_failures",
               "activation_snapshot_sequences", "wsi_attempt_count", "feedback_ids",
               "terminal_classification", "join_basis"])
    wsi_eligibility_rows = build_wsi_present_eligibility(events)
    write_csv(outdir / "wsi_present_eligibility.csv", wsi_eligibility_rows,
              ["decision_identity", "activation_fpa_identity", "runtime_owner",
               "runtime_generation", "candidate_target_generation", "publication_generation",
               "pool_generation", "slot", "slot_generation", "output_target_generation",
               "output_source_epoch", "output_source_sequence", "output_source_timeline",
               "output_ticket_authority_generation", "output_ticket", "current_epoch",
               "current_sequence", "current_timeline", "current_ticket_authority_generation",
               "current_ticket", "permit_identity", "permit_request_id", "feedback_id",
               "pq_graph_invocation_id",
               "callback_request_generation", "recipe_correlation_lifetime",
               "recipe_correlation_generation", "recipe_refresh_request_generation",
               "recipe_policy_authority", "recipe_policy_generation",
               "recipe_environment_display_generation", "recipe_environment_settings_generation",
               "recipe_activation_correlation_lifetime", "recipe_activation_correlation_generation",
               "recipe_owner_has_separate_refresh_request_id", "recipe_matches_activation",
               "recipe_refresh_pending", "activation_phase",
               "first_presentation_authority_current", "presentation_target_matches_active",
               "presentation_target_matches_preparing", "execution_runtime_matches_permit",
               "pq_can_present_result", "pq_readiness", "surface_activation_phase",
               "surface_commit_decision", "kodi_surface_commit_trace_ids",
               "eligibility_result", "first_failed_stage",
               "image_index", "swapchain_generation", "image_generation",
               "native_call_enter_count", "native_call_return_count", "native_present_serials",
               "native_vk_results", "join_status"])
    recovery_rows = build_first_present_recovery(events)
    write_csv(outdir / "first_present_recovery.csv", recovery_rows,
              ["activation_fpa_identity", "old_candidate_owner", "old_runtime_generation",
               "old_target_generation", "old_drawable_generation", "old_source_epoch",
               "old_source_sequence", "old_source_timeline", "old_output_ticket",
               "old_output_lifetime", "old_output_correlation_lifetime",
               "old_output_correlation_generation", "activation_phase",
               "authority_current_observed", "replacement_source_epoch",
               "replacement_source_sequence", "replacement_source_timeline",
               "replacement_ticket_authority_generation", "replacement_ticket",
               "current_source_epoch", "current_source_sequence", "current_source_timeline",
               "current_ticket_authority_generation", "current_ticket", "rebind_legal",
               "binding_sealed", "replacement_considered", "result", "first_failed_predicate",
               "replacement_source_matches_current", "expected_vs_observed"])
    source_authority_rows = build_source_presentation_authority(events)
    write_csv(outdir / "source_presentation_authority.csv", source_authority_rows,
              ["source_epoch", "source_sequence", "source_timeline",
               "ticket_authority_generation", "ticket", "publication_generation",
               "runtime_owner", "runtime_generation", "pool_generation", "slot",
               "slot_generation", "target_generation", "output_published_seq",
               "current_binding_revalidation",
               "permit_request_seq", "permit_result_seq", "current_snapshot_seq",
               "current_epoch", "current_sequence", "current_timeline", "native_attempt_seq",
               "feedback_ids", "milestones_seen", "join_basis"])
    output_lifetime_rows = build_output_lifetimes(events)
    write_csv(outdir / "output_lifetimes.csv", output_lifetime_rows,
              ["diagnostic_lifetime_key", "source_epoch", "source_sequence",
               "source_timeline", "ticket_authority_generation", "ticket", "candidate_id",
               "runtime_generation", "pool_generation", "slot", "slot_generation",
               "target_generation", "created_seq", "completed_seq", "completion_token",
               "published_seq", "publication_generation", "available_seqs",
               "candidate_binding_seqs", "permit_request_ids", "permit_results",
               "native_attempt_seqs", "slot_retirement_events", "stale_disposition_events",
               "terminal_classification"])
    write_csv(outdir / "physical_presentation.csv", physical_rows,
              ["source_epoch", "source_sequence", "timeline_generation", "source_pts",
               "projected_pts_mono_ns", "current_mono_ns", "render_handle_index",
               "render_handle_generation", "ticket_authority_generation",
               "ticket_identity", "native_attempt_id", "native_submit_mono_ns", "feedback_id",
               "feedback_authority_identity", "feedback_result", "compositor_presented_ns",
               "presentation_clock_id",
               "presentation_clock_known", "recorder_clock_id", "clock_comparable",
               "refresh_interval_ns",
               "compositor_sequence", "presentation_flags", "callback_arrival_mono_ns",
               "callback_event_mono_ns", "callback_delivery_delay_ns",
               "compositor_interval_ns", "refresh_count_spacing", "source_sequence_delta",
               "source_pts_delta_clock_units", "source_skip_count",
               "source_order_classification", "native_submit_phase_ns",
               "physical_presentation_phase_ns", "pool_generation", "output_slot",
               "slot_generation", "target_generation", "candidate_generation",
               "target_identity_matches", "selected_output_source_matches",
               "runtime_owner", "runtime_generation",
               "execution_context", "completion_token"])
    write_csv(outdir / "wayland_output_routing.csv", wayland_output_route_rows,
              ["runtime_owner", "runtime_generation", "surface_generation",
               "swapchain_generation", "selection_record", "selection_seq",
               "selected_output_global", "backend_id_fnv1a64", "display_output_generation",
               "environment_display_generation", "environment_settings_generation",
               "display_capability_query_status", "supports_hdr10", "supports_hlg",
               "effective_kodi_hdr_enabled", "policy_snapshot_matches_runtime_environment",
               "hdr_output_preference", "output_policy_authority", "output_policy_generation",
               "realized_contract_record", "contract_seq", "vk_format", "vk_color_space",
               "presentation_signal", "surface_encoding", "primaries", "transfer", "range",
               "channel_depth", "semantic_authority", "wsi_color_authority", "policy_encoding",
               "policy_primaries", "explicit_transfer", "explicit_range", "opaque_alpha"])
    write_csv(outdir / "wayland_image_description_presentations.csv",
              wayland_description_presentation_rows,
              ["present_serial", "feedback_id", "runtime_owner", "runtime_generation",
               "output_policy_authority", "output_policy_generation", "capability_generation",
               "surface_generation", "drawable_generation", "presentation_generation",
               "swapchain_generation", "description_marshal_record", "description_marshal_seq",
               "description_identity_exact", "wsi_present_record", "wsi_present_seq",
               "wsi_call_result", "wsi_status", "wl_surface_commit_protocol_identity",
               "wsi_surface_commit_trace_record", "wsi_surface_commit_trace_ids",
               "wsi_surface_commit_trace_seqs", "commit_relation",
               "separate_kodi_surface_commits_joined", "feedback_record",
               "feedback_seqs", "feedback_outcomes", "attachment_binding_seq",
               "binding_details_seq", "timestamp_join_used"])
    write_csv(outdir / "video_color_policy_decisions.csv", video_color_policy_rows,
              ["seq", "mono_ns", "source_identity", "source_epoch", "source_sequence",
               "timeline_generation", "renderer_generation", "display_generation",
               "settings_generation", "source_class", "hdr_output_preference",
               "display_hdr_enabled", "tone_map_method", "sdr_output_requested",
               "color_processor_allowed", "can_tone_map_evaluated", "can_tone_map",
               "policy_disposition", "execution", "safe_fallback_execution", "policy_reason",
               "policy_reason_value", "output_encoding", "processing_tone_map", "facts"])
    current_t_reconciliation_rows = build_current_t_reconciliation(events)
    write_csv(outdir / "current_t_reconciliation.csv", current_t_reconciliation_rows,
              ["seq", "mono_ns", "thread", "source", "ticket_authority_generation",
               "ticket_identity", "producer_source", "producer_ticket_authority_generation",
               "producer_ticket_identity", "reason", "reason_detail", "reconcile_status",
               "pending_count", "attempted", "producer_transaction_before",
               "producer_transaction_after", "graph_submission_before", "graph_submission_after",
               "exact_t_before", "exact_t_after", "ticket_validated", "producer_ticket_matches",
               "current_still_exact", "prepared_candidate_matches", "reconciled_current_t",
               "current_t_ready_for_continuation", "continuation_admitted",
               "continuation_event_seq", "other_continuation_guards_pass", "classification"])
    write_csv(outdir / "frame_pipeline.csv", pipeline_rows,
              ["source_epoch", "source_sequence", "timeline_generation",
               "scheduler_current_ns", "video_t_ready_ns", "pq_output_submit_ns",
               "video_execution_submit_ns", "video_execution_submit_status",
               "video_execution_nonaccept_ns", "video_execution_nonaccept_event",
               "pq_output_complete_ns", "pq_publication_ns", "native_submit_ns",
               "pq_selected_ns", "presenter_nonaccept_ns", "presented_feedback_ns",
               "composition_mode",
               "composition_admission_ns", "composition_submit_ns", "composition_complete_ns",
               "submission_entry_ns", "present_lock_acquired_ns",
               "present_lock_release_boundary_ns", "renderer_lifecycle_lock_attempt_ns",
               "renderer_lifecycle_lock_acquired_ns", "renderer_lifecycle_lock_released_ns",
               "renderer_submit_entered_ns", "renderer_submit_returned_ns",
               "present_lock_reacquire_attempt_ns", "present_lock_reacquired_ns",
               "present_lock_wait_ns", "present_lock_held_submission_ns",
               "pre_lifecycle_lock_setup_ns", "renderer_lifecycle_lock_wait_ns",
               "renderer_lifecycle_lock_held_ns", "renderer_submit_call_ns",
               "post_lifecycle_lock_setup_ns", "present_lock_reacquire_ns",
               "scheduler_to_t_ns", "t_to_composition_admission_ns",
               "video_execution_to_t_ready_ns",
               "composition_admission_to_submit_ns", "composition_submit_to_complete_ns",
               "t_to_pq_submit_ns",
               "pq_submit_to_complete_ns", "completion_to_publication_ns",
               "publication_wait_ns", "selection_to_native_submit_ns",
               "publication_to_native_submit_ns", "pq_output_complete_to_native_submit_ns",
               "native_submit_to_presented_ns", "presentation_boundaries_current_to_composition",
               "scheduler_advances_scheduler_to_t",
               "scheduler_advances_video_execution_to_t_ready",
               "scheduler_advances_t_to_pq_submit",
               "scheduler_advances_t_to_composition_admission",
               "scheduler_advances_composition_admission_to_submit",
               "scheduler_advances_composition_submit_to_complete",
               "scheduler_advances_pq_submit_to_complete",
               "scheduler_advances_completion_to_publication",
               "scheduler_advances_publication_wait",
               "scheduler_advances_selection_to_native_submit",
               "scheduler_advances_publication_to_native_submit",
               "scheduler_advances_pq_output_complete_to_native_submit",
               "scheduler_advances_native_submit_to_presented", "physically_presented",
               "presented_feedback_count", "native_feedback_ids"])
    submission_timing_rows = build_render_manager_submission_timing(events)
    write_csv(outdir / "render_manager_submission_timing.csv", submission_timing_rows,
              ["source_epoch", "source_sequence", "timeline_generation", "slot_index",
               "slot_generation", "ticket_authority_generation", "ticket_identity",
               "ticket_conflict", "submission_entry_ns", "present_lock_acquired_ns",
               "present_lock_release_boundary_ns", "renderer_lifecycle_lock_attempt_ns",
               "renderer_lifecycle_lock_acquired_ns", "renderer_submit_entered_ns",
               "renderer_submit_returned_ns", "renderer_lifecycle_lock_released_ns",
               "present_lock_reacquire_attempt_ns", "present_lock_reacquired_ns",
               "present_lock_wait_ns", "present_lock_held_ns",
               "pre_lifecycle_lock_setup_ns", "renderer_lifecycle_lock_wait_ns",
               "renderer_lifecycle_lock_held_ns", "renderer_submit_call_ns",
               "post_lifecycle_lock_setup_ns", "present_lock_reacquire_wait_ns"])
    gpu_command_rows, gpu_command_summary = build_gpu_command_timing(events)
    poll_summaries = [row for row in gpu_command_rows if row.get("poll_attempt_count") != ""]
    gpu_command_summary.update({
        "poll_summarized_command_count": len(poll_summaries),
        "poll_opportunity_count": sum(row["poll_attempt_count"] for row in poll_summaries),
        "pending_poll_result_count": sum(
            row["pending_poll_result_count"] for row in poll_summaries),
    })
    write_csv(outdir / "gpu_command_timing.csv", gpu_command_rows,
              ["stage", "source_epoch", "source_sequence", "timeline_generation",
               "ticket_authority_generation", "ticket_identity", "completion_timeline",
               "command_instance", "execution_context_generation", "runtime_owner",
               "runtime_generation", "command_slot", "queue_family", "submit_ns",
               "first_host_poll_ns", "first_pending_poll_ns", "first_poll_result",
               "first_pending_result", "last_pending_poll_ns",
               "first_pending_transition_marker_ns",
               "poll_attempt_count", "pending_poll_result_count",
               "pending_poll_transition_marker_count", "maximum_poll_interval_ns",
               "poll_summary_observed_ns", "poll_summary_result", "queue_coordinate_packed",
               "observed_complete_ns",
               "reconciled_ns", "submit_to_observed_completion_ns",
               "last_pending_to_observed_completion_ns",
               "observed_completion_to_reconcile_ns", "token_matches_completion",
               "link_conflict"])
    cadence_rows = build_cadence_timing_breakdown(
        pipeline_rows, gpu_command_rows, gpu_timestamp_rows, queue_gap_rows)
    cadence_columns = ["source_epoch", "source_sequence", "timeline_generation",
                       "ticket_authority", "ticket", "next_current_ns",
                       "gpu_clock_calibration", "calibration_uncertainty_ns",
                       "first_causal_boundary", "first_deadline_crossing_stage",
                       "eligibility_known_ns", "owner_action_ns", "owner_action_result",
                       "eligibility_to_owner_action_ns", "margin_after_eligibility_known_ns",
                       "margin_after_owner_action_ns"]
    for field in ("scheduler_current_ns", "video_t_ready_ns", "composition_admission_ns",
                  "composition_submit_ns", "composition_complete_ns", "pq_output_submit_ns",
                  "pq_output_complete_ns", "pq_publication_ns", "native_submit_ns",
                  "presented_feedback_ns"):
        cadence_columns.extend((field, f"margin_after_{field.removesuffix('_ns')}_ns"))
    for prefix in ("composition", "pq"):
        cadence_columns.extend(f"{prefix}_gpu_{suffix}" for suffix in
                               ("timestamp_status", "start_ticks", "end_ticks", "queue",
                                "duration_ns", "first_host_poll_ns", "first_pending_poll_ns",
                                "poll_attempt_count", "pending_poll_result_count",
                                "maximum_poll_interval_ns",
                                "host_complete_observed_ns"))
    write_csv(outdir / "cadence_timing_breakdown.csv", cadence_rows, cadence_columns)
    video_producer_rows = build_video_producer_hot_path(events)
    write_csv(outdir / "video_producer_hot_path.csv", video_producer_rows,
              ["record_type", "source_epoch", "source_sequence", "timeline_generation",
               "ticket_authority_generation", "ticket_identity", "slot_index",
               "slot_generation", "renderer_execution_generation", "runtime_generation",
               "execution_context_generation", "target_generation", "work_generation",
               "stage", "thread", "start_seq", "end_seq", "start_ns", "end_ns",
               "duration_ns", "result", "detail", "completion_token"])
    video_producer_summary = build_video_producer_stage_summary(video_producer_rows)
    write_csv(outdir / "video_producer_stage_summary.csv", video_producer_summary,
              ["stage", "samples", "min_ns", "p50_ns", "p90_ns", "p99_ns", "max_ns"])
    producer_submission_rows = build_video_producer_submission_reconciliation(
        submission_timing_rows, video_producer_rows)
    write_csv(outdir / "video_producer_submission_reconciliation.csv",
              producer_submission_rows,
              ["source_epoch", "source_sequence", "timeline_generation",
               "ticket_authority_generation", "ticket_identity", "slot_index", "slot_generation",
               "renderer_execution_generation", "runtime_generation",
               "execution_context_generation", "outer_submit_ns", "graph_submit_ns",
               "instrumented_union_ns", "uncovered_outer_ns",
               "uncovered_before_first_span_ns", "uncovered_between_spans_ns",
               "uncovered_after_last_span_ns", "target_resource_disposition",
               "synchronous_log_count", "synchronous_log_ns", "import_ns",
               "target_reserve_ns", "target_realize_ns", "semaphore_create_ns",
               "libplacebo_renderer_create_ns", "executor_source_target_params_ns",
               "render_mutex_wait_ns", "pl_render_image_ns", "pl_gpu_flush_ns",
               "span_count"])
    producer_target_rows, producer_capacity_rows = build_producer_target_ownership(events)
    producer_target_columns = ["record_type", "seq", "mono_ns", "event", "reason", "reason_code",
                               "result", "snapshot_identity", "pool_identity", "entry_index",
                               "pool_capacity", "entry_count", "pool_state", "previous_state",
                               "next_state", "target_generation", "execution_context_generation",
                               "source", "attempt_source", "attempt_ticket_authority",
                               "attempt_ticket", "ticket_authority_generation", "ticket_identity",
                               "slot", "slot_generation", "renderer_execution_generation",
                               "runtime_generation", "work_generation", "borrow_count",
                               "outstanding_use_count", "reader_type", "reader_generation",
                               "reader_state", "facts"]
    write_csv(outdir / "producer_target_ownership.csv", producer_target_rows,
              producer_target_columns)
    write_csv(outdir / "producer_capacity_exhaustion.csv", producer_capacity_rows,
              ["snapshot_identity", "snapshot_seq", "pool_identity", "attempt_source",
               "attempt_ticket_authority", "attempt_ticket", "entry_index", "pool_state",
               "target_generation", "execution_context_generation", "held_source", "slot",
               "slot_generation", "work_generation", "borrow_count", "reader_type",
               "reader_source", "reader_generation", "reader_state",
               "ticket_authority_generation", "ticket_identity", "join_quality"])
    latency_summary = build_latency_summary(pipeline_rows)
    write_csv(outdir / "frame_stage_latency_summary.csv", latency_summary,
              ["stage", "samples", "missing_sources", "min_ns", "p50_ns", "p90_ns",
               "p99_ns", "max_ns"])

    scheduler_rows = build_scheduler_timing(events)
    write_csv(outdir / "scheduler_timing.csv", scheduler_rows,
              ["seq", "selected_mono_ns", "source_epoch", "source_sequence",
               "timeline_generation", "render_handle", "source_pts_clock_units",
               "clock_media_time_clock_units", "playback_speed", "frame_duration_clock_units",
               "paused", "playback_state_generation", "decision_type", "decision_reason",
               "t_ready_mono_ns", "t_ready_state", "scheduler_to_t_ns",
               "distinct_scheduler_sources_while_waiting", "scheduler_source_at_t_ready",
               "scheduler_sequence_distance", "scheduler_timeline_matches"])

    playback_control_rows = build_playback_control(events)
    write_csv(outdir / "playback_control.csv", playback_control_rows,
              ["seq", "mono_ns", "action_id", "was_paused", "speed_before_micro",
               "is_paused", "speed_after_micro", "source"])
    playback_segments = build_playback_segments(events)
    write_csv(outdir / "playback_segments.csv", playback_segments,
              ["state", "start_seq", "start_mono_ns", "start_boundary", "start_source",
               "first_scheduler_source", "end_seq",
               "end_mono_ns", "end_source", "scheduler_snapshot_count",
               "start_media_clock_units", "end_media_clock_units", "playback_speed",
               "boundary"])
    gpu_associations = build_exact_command_associations(events)
    c2a_stages = ('GUI_TARGET_COMMAND', 'SDR_OUTPUT_COMMAND', 'FP16_COMPOSITION_COMMAND',
                  'FUSED_COMPOSITION_OUTPUT_COMMAND')
    supplemental_stages = ('VULKAN_COMPOSITION_COMMAND', 'GUI_TEXTURE_UPLOAD_COMMAND')
    association_coverage = build_gpu_exact_attribution_coverage(events, gpu_timestamp_rows)
    c2a_union = set()
    for stage in c2a_stages:
        c2a_union.update(command for command, items in gpu_associations.items()
                         if any(item['stage'] == stage and item['status'] == 'EXACT' for item in items))
    attributed_union = set()
    for stage in c2a_stages + supplemental_stages:
        attributed_union.update(command for command, items in gpu_associations.items()
                                if any(item['stage'] == stage and item['status'] == 'EXACT'
                                       for item in items))
    write_csv(outdir / 'gpu_exact_attribution_coverage.csv', association_coverage,
              ['stage', 'exact_association_commands', 'ambiguous_commands',
               'missing_evidence_commands',
               'commands_with_gpu_timestamp_row', 'valid_gpu_local_intervals',
               'associated_commands_without_timestamp_row', 'capture_completeness',
               'applicability'])
    unresolved_rows = [{
        'command_instance': row['command_instance'],
        'c2a_status': 'EXACT' if int(row['command_instance']) in c2a_union else 'UNRESOLVED',
        'supplemental_status': 'EXACT' if int(row['command_instance']) in attributed_union - c2a_union
                              else 'NOT_EXACTLY_ASSOCIATED',
        'measurement_scope': row['measurement_scope'],
        'gpu_timing_status': row['gpu_timing_status'],
        'host_submit_observation_ns': row['host_submit_observation_ns'],
        'queue_handle': row['queue_handle'], 'queue_family': row['queue_family'],
        'queue_index': row['queue_index'],
    } for row in gpu_timestamp_rows if int(row['command_instance']) not in attributed_union]
    write_csv(outdir / 'gpu_unresolved_command_instances.csv', unresolved_rows,
              ['command_instance', 'c2a_status', 'supplemental_status', 'measurement_scope',
               'gpu_timing_status', 'host_submit_observation_ns', 'queue_handle',
               'queue_family', 'queue_index'])
    stage_summaries = build_gpu_execution_stage_summaries(gpu_timestamp_rows, playback_segments)
    write_csv(outdir / 'gpu_execution_stage_summary.csv', stage_summaries,
              ['stage', 'submit_phase', 'command_count',
               'aggregate_command_duration_ns_may_overlap', 'median_ns', 'p95_ns',
               'p99_ns', 'maximum_ns', 'scope'])
    overlap_rows = build_gpu_execution_overlap(gpu_timestamp_rows)
    write_csv(outdir / 'gpu_execution_overlap.csv', overlap_rows,
              ['queue_handle', 'queue_family', 'queue_index', 'context_generation',
               'previous_command_instance', 'command_instance', 'previous_duration_ns',
               'duration_ns', 'overlap_ns', 'overlap_status', 'scope'])
    typed_stage_rows = build_typed_command_stage_rows(events, gpu_timestamp_rows)
    typed_stage_coverage = build_typed_stage_coverage(typed_stage_rows)
    typed_stage_summaries = build_typed_stage_timing_summary(
        typed_stage_rows, playback_segments)
    typed_stage_fields = ['command_instance', 'stage', 'stage_id', 'association_status',
                          'association_seq', 'submit_mono_ns', 'owner_identity',
                          'runtime_generation', 'execution_context_generation',
                          'queue_sequence', 'slot', 'queue_handle', 'queue_family',
                          'queue_index', 'completion_value', 'marker_sequence',
                          'gpu_timing_status', 'gpu_command_duration_ns']
    write_csv(outdir / 'gpu_typed_command_stages.csv', typed_stage_rows, typed_stage_fields)
    write_csv(outdir / 'gpu_typed_stage_coverage.csv', typed_stage_coverage,
              ['stage_id', 'stage', 'exact_submissions', 'ambiguous_commands',
               'rejected_submissions', 'missing_evidence_commands', 'gpu_timestamp_rows',
               'valid_gpu_local_intervals',
               'submissions_without_gpu_timestamp'])
    write_csv(outdir / 'gpu_typed_stage_timing_summary.csv', typed_stage_summaries,
              ['stage', 'submit_phase', 'command_count',
               'aggregate_command_duration_ns_may_overlap', 'median_ns', 'p95_ns',
               'p99_ns', 'maximum_ns', 'scope'])

    coordinator_rows = []
    for e in events:
        if e["component"] != 7:
            continue
        coordinator_rows.append({
            "seq": e["seq"], "mono_ns": e["mono_ns"], "event": EVENTS.get(e["event"], "unknown"),
            "result_code": e["result"], "result": COORDINATOR_RESULTS.get(e["result"], "UNKNOWN"),
            "operation_code": e["reason"] % 100 if e["reason"] >= 100 else e["reason"],
            "operation": COORDINATOR_OPERATIONS.get(
                e["reason"] % 100 if e["reason"] >= 100 else e["reason"], "UNKNOWN"),
            "detail_kind": "coordinator-record" if e["reason"] >= 200 else
                           "physical-target-and-pending-state" if e["reason"] >= 100 else
                           "correlation-and-owner",
            "facts": ":".join(str(v) for v in e["facts"])})
    write_csv(outdir / "output_coordinator_timeline.csv", coordinator_rows,
              ["seq", "mono_ns", "event", "result_code", "result", "operation_code",
               "operation", "detail_kind", "facts"])

    audio_rows = [e for e in normalized if e["component"] == 8]
    write_csv(outdir / "audio_clock_timeline.csv", audio_rows,
              ["seq", "mono_ns", "thread", "component_name", "event_name",
               "result", "reason", "facts_text"])

    video_mode_events = [e for e in normalized
                         if e["component"] == 16 and e["reason"] in (0, 1)]
    video_mode_rows = []
    for e in video_mode_events:
        f = e["facts"]
        video_mode_rows.append({
            "seq": e["seq"], "mono_ns": e["mono_ns"],
            "event_kind": "flight_mode_selection" if e["reason"] == 0 else "source_mode",
            "mode": e.get("video_diagnostic_mode", "UNKNOWN"),
            "source": "" if e["reason"] == 0 else f"{f[0]}:{f[1]}:{f[2]}",
            "ticket_authority_generation": "" if e["reason"] == 0 else f[3],
            "ticket": "" if e["reason"] == 0 else f[4],
            "runtime_generation": f[0] if e["reason"] == 0 else f[5],
            "renderer_generation": "" if e["reason"] == 0 else f[6],
            "video_target_generation": "" if e["reason"] == 0 else f[7],
            "video_image_generation": "" if e["reason"] == 0 else f[8],
            "output_transform_generation": "" if e["reason"] == 0 else f[9],
            "realization_generation": "" if e["reason"] == 0 else f[10],
            "gui_content_generation": "" if e["reason"] == 0 else f[11]})
    write_csv(outdir / "video_diagnostic_mode.csv", video_mode_rows,
              ["seq", "mono_ns", "event_kind", "mode", "source", "ticket_authority_generation", "ticket",
               "runtime_generation", "renderer_generation", "video_target_generation",
               "video_image_generation", "output_transform_generation",
               "realization_generation", "gui_content_generation"])

    video_only_sources = {(e["facts"][0], e["facts"][1], e["facts"][2])
                          for e in normalized
                          if e["component"] == 16 and e["reason"] == 1 and e["result"] == 2}
    video_gui_during_video_only = [e for e in normalized
                                   if e["component"] == 13 and e["event"] == 3 and
                                   e["reason"] == 2 and
                                   (e["facts"][0], e["facts"][1], e["facts"][2]) in
                                   video_only_sources]
    gui_suppression_transitions = [e for e in normalized
                                   if e["component"] == 16 and e["reason"] == 2]

    failures = [e for e in normalized if e["event"] in (5, 6)]
    progress = [e for e in normalized if e["event"] in (3, 4)]
    report = {
        "schema": 2, "recorder_schema": header.get("schema"),
        "session": header.get("session"), "capacity": header.get("capacity"),
        "profile": header.get("profile", "FULL"),
        "profile_valid": header.get("profile_valid", True),
        "recorded": header.get("recorded"), "attempted": header.get("attempted"),
        "selected": header.get("selected", header.get("attempted")),
        "highest_occupancy": header.get("highest_occupancy"),
        "overwritten": header.get("overwritten"),
        "uncommitted": header.get("uncommitted", header.get("dropped", 0)),
        "write_failures": header.get("write_failures"), "filtered": header.get("filtered", 0),
        "dropped": header.get("dropped"),
        "trace_complete": (header.get("dropped", 0) == 0 and
                           header.get("overwritten", 0) in (None, 0) and
                           header.get("uncommitted", header.get("dropped", 0)) in (None, 0) and
                           header.get("write_failures", 0) in (None, 0) and
                           header.get("profile_valid", True) and row_count_matches_header and
                           (header.get("selected", header.get("attempted")) ==
                            header.get("recorded") if header.get("schema", 0) >= 4 else
                            header.get("attempted", header.get("recorded")) ==
                            header.get("recorded"))),
        "row_count_matches_header": row_count_matches_header,
        "ordering": "timeline sorted by source monotonic clock; seq is recorder reservation order",
        "gui_causality": gui_causality_reports,
        "gui_application_causality": gui_application_causality,
        "event_count": len(events), "first_reject_or_defer": failures[0] if failures else None,
        "last_progress": progress[-1] if progress else None,
        "invariants": build_invariants(events),
        "last_nonterminal_output_slots": nonterminal_slots,
        "output_environment_event_count": output_environment_event_count,
        "output_environment_distinct_run_count": len(output_environment_rows),
        "output_environment_aggregated_repetitions":
            output_environment_event_count - len(output_environment_rows),
        "audio_clock_event_count": len(audio_rows),
        "video_diagnostic": {
            "mode_event_count": len(video_mode_events),
            "modes_observed": sorted({row["mode"] for row in video_mode_rows}),
            "source_ticket_count": len({(row["source"], row["ticket"])
                                         for row in video_mode_rows
                                         if row["event_kind"] == "source_mode"}),
            "gui_suppression_transition_count": len(gui_suppression_transitions),
            "video_only_video_gui_composition_violations": len(video_gui_during_video_only),
            "video_only_video_gui_violation_sources": sorted({
                f"{e['facts'][0]}:{e['facts'][1]}:{e['facts'][2]}"
                for e in video_gui_during_video_only}),
            "video_only_composition_submissions": sum(
                e["component"] == 13 and e["event"] == 3 and e["reason"] == 3
                for e in events),
            # The diagnostic currently has no direct T-to-PQ contract: exact producer T is
            # converted into the existing completion-tracked composition target first.
            "video_only_direct_input_submissions": 0,
            "video_only_conversion_submissions": sum(
                e["component"] == 13 and e["event"] == 3 and e["reason"] == 3
                for e in events),
            "video_gui_composition_submissions": sum(
                e["component"] == 13 and e["event"] == 3 and e["reason"] == 2
                for e in events),
            "mode_lineage_csv": "video_diagnostic_mode.csv",
        },
        "frame_pipeline": pipeline_summary,
        "frame_pipeline_csv": "frame_pipeline.csv",
        "physical_presentation": physical_summary,
        "physical_presentation_csv": "physical_presentation.csv",
        "wayland_output_routing": {
            "activation_contract_rows": len(wayland_output_route_rows),
            "complete_selection_and_realization_rows": sum(
                row["selection_record"] == "PRESENT" and
                row["realized_contract_record"] == "PRESENT"
                for row in wayland_output_route_rows),
            "csv": "wayland_output_routing.csv",
            "join_key": "runtime owner/generation + surface/swapchain generation",
        },
        "wayland_image_description_presentations": {
            "binding_attempts": len(wayland_description_presentation_rows),
            "exact_description_matches": sum(
                row["description_identity_exact"] == 1
                for row in wayland_description_presentation_rows),
            "successful_exact_description_wsi_correlations": sum(
                row["commit_relation"] ==
                "EXACT_DESCRIPTION_WSI_AND_LOCAL_COMMIT_TRACE;PROTOCOL_SERIAL_UNAVAILABLE"
                for row in wayland_description_presentation_rows),
            "literal_protocol_commit_serial_available": False,
            "rows_with_feedback": sum(row["feedback_record"] == "MATCHED"
                                      for row in wayland_description_presentation_rows),
            "csv": "wayland_image_description_presentations.csv",
            "join_key": "exact image-description identity + surface/swapchain/present serial + feedback id",
            "protocol_commit_identity": "NOT_EXPOSED_BY_VULKAN_WSI; exact WSI-owned local commit trace is linked by feedback/surface/swapchain/runtime/target IDs",
        },
        "video_color_policy_decisions": {
            "decision_count": len(video_color_policy_rows),
            "csv": "video_color_policy_decisions.csv",
            "source_join": "exact epoch:sequence:timeline identity",
        },
        "resource_admission": {
            "attempt_count": len(admission_attempt_rows),
            "slot_observation_count": len(admission_slot_rows),
            "owner_state_observation_count": len(admission_owner_rows),
            "summary": admission_summary_rows,
            "attempts_csv": "admission_attempts.csv",
            "slots_csv": "resource_admission_slots.csv",
            "owner_state_csv": "resource_admission_owner_state.csv",
            "summary_csv": "resource_admission_summary.csv",
        },
        "native_present_attempts_csv": "native_present_attempts.csv",
        "gui_application_progression": {
            "input_rows": len(gui_progression["gui_input_to_physical"]),
            "navigation_mutation_rows": len(gui_progression["gui_navigation_mutations"]),
            "navigation_target_rows": len(gui_progression["gui_navigation_target_chain"]),
            "semantic_presentation_rows": len(gui_progression["gui_semantic_presentation"]),
            "semantic_presentation_classifications": dict(sorted(
                (label, sum(row["classification"] == label
                            for row in gui_progression["gui_semantic_presentation"]))
                for label in sorted({row["classification"]
                                     for row in gui_progression["gui_semantic_presentation"]}))),
            "semantic_presentation_summary": summarize_gui_semantic_presentation(
                gui_progression["gui_semantic_presentation"]),
            "owner_operation_rows": len(gui_progression["owner_pacing"]),
            "gui_transaction_rows": len(gui_progression["gui_transaction_lifecycle"]),
            "resolver_pending_binding_attempts": len(
                gui_progression["gui_resolver_pending_binding"]),
            "wayland_commit_rows": len(gui_progression["wayland_gui_presentation"]),
            "snapshot_presentation_correlation_rows": len(
                gui_progression["gui_snapshot_presentation_correlations"]),
            "candidate_rows": len(gui_progression["candidate_lifecycle"]),
            "preparation_intent_rows": len(gui_progression["preparation_intent_lifecycle"]),
            "blocked_work_rows": len(gui_progression["blocked_work"]),
            "recipe_rows": len(gui_progression["output_recipe_lifecycle"]),
            "input_csv": "gui_input_to_physical.csv",
            "navigation_mutations_csv": "gui_navigation_mutations.csv",
            "navigation_target_chain_csv": "gui_navigation_target_chain.csv",
            "semantic_presentation_csv": "gui_semantic_presentation.csv",
            "snapshot_presentation_correlations_csv":
                "gui_snapshot_presentation_correlations.csv",
            "owner_pacing_csv": "owner_pacing.csv",
            "owner_pacing_summary_csv": "owner_pacing_summary.csv",
            "application_render_waits_csv": "application_render_waits.csv",
            "input_key_release_stages_csv": "input_key_release_stages.csv",
            "transaction_csv": "gui_transaction_lifecycle.csv",
            "resolver_pending_binding_csv": "gui_resolver_pending_binding.csv",
            "wayland_presentation_csv": "wayland_gui_presentation.csv",
            "candidate_csv": "candidate_lifecycle.csv",
            "preparation_intent_csv": "preparation_intent_lifecycle.csv",
            "blocked_work_csv": "blocked_work.csv",
            "recipe_csv": "output_recipe_lifecycle.csv",
            "temporal_joins_labelled_and_never_promoted_to_identity": True,
        },
        "render_manager_owner_iterations_csv": "render_manager_owner_iterations.csv",
        "owner_progress": {
            "wait_observations": len(owner_wait_rows),
            "producer_capacity_attempts": len(producer_capacity_rows),
            "wake_classifications": dict(sorted(
                (name, sum(row.get("wake_attribution") == name for row in owner_wait_rows))
                for name in sorted({row.get("wake_attribution") for row in owner_wait_rows
                                    if row.get("wake_attribution")}))),
            "capacity_results": dict(sorted(
                (name, sum(row.get("result") == name for row in producer_capacity_rows))
                for name in sorted({row.get("result") for row in producer_capacity_rows
                                    if row.get("result")}))),
            "owner_wait_csv": "owner_wait_observations.csv",
            "producer_capacity_waits_csv": "producer_capacity_waits.csv",
            "readiness_during_wait": "UNKNOWN_UNLESS_SAMPLED_AT_OWNER_SNAPSHOT;NEVER_REEVALUATED",
        },
        "wayland_frame_callback_timeline_csv": "wayland_frame_callback_timeline.csv",
        "current_t_reconciliation": {
            "opportunity_count": len(current_t_reconciliation_rows),
            "reason_counts": dict(sorted(
                (reason, sum(row["reason_detail"] == detail
                             for row in current_t_reconciliation_rows))
                for reason, detail in CURRENT_T_RECONCILE_REASONS.items())),
            "classification_counts": dict(sorted(
                (name, sum(row["classification"] == name
                           for row in current_t_reconciliation_rows))
                for name in ("B_SYNCHRONOUS_T_BUT_CONTINUATION_NOT_ADMITTED",
                             "C_GENUINELY_PENDING", "UNCLASSIFIED"))),
            "csv": "current_t_reconciliation.csv",
        },
        "gpu_command_timing": gpu_command_summary,
        "completion_poll_accounting": {
            "summarized_command_count": gpu_command_summary["poll_summarized_command_count"],
            "poll_opportunity_count": gpu_command_summary["poll_opportunity_count"],
            "pending_poll_result_count": gpu_command_summary["pending_poll_result_count"],
            "csv": "gpu_command_timing.csv",
            "bounded_summary_per_command": True,
        },
        "gpu_command_timing_csv": "gpu_command_timing.csv",
        "vulkan_submission_dependencies_csv": "vulkan_submission_dependencies.csv",
        "vulkan_gpu_timestamps_csv": "vulkan_gpu_timestamps.csv",
        "vulkan_gpu_timestamp_samples": len(gpu_timestamp_rows),
        "gpu_timing_coverage_csv": "gpu_timing_coverage.csv",
        "gpu_timing_clock_domains": {
            "timestamps": "QUEUE_LOCAL_GPU_TICKS_WITH_VALID_BITS_AND_PERIOD",
            "host_cpu_and_submit_times": "RECORDER_MONOTONIC_OR_THREAD_CPU_CLOCK",
            "host_gpu_clock_mapping": "NOT_CALIBRATED;NO_CROSS_CLOCK_SUBTRACTION",
        },
        "vulkan_resource_accounting": {
            **vulkan_resource_summary,
            "image_lifetimes_csv": "vulkan_image_lifetimes.csv",
            "target_lifecycle_csv": "vulkan_target_lifecycle.csv",
            "operations_csv": "vulkan_resource_operations.csv",
            "logical_traffic_is_not_physical_bandwidth": True,
        },
        "owner_operation_attribution": {
            "rows": len(owner_operation_rows),
            "operations_with_wake_identity": sum(bool(row['notification_generation'])
                                                   for row in owner_operation_rows),
            "operations_with_thread_cpu_duration": sum(bool(row['thread_cpu_duration_ns'])
                                                         for row in owner_operation_rows),
            "csv": "owner_operation_attribution.csv",
            "dependency_identity_is_only_joined_when_producer_supplies_trace_id": True,
        },
        "gpu_exact_attribution": {
            "coverage": association_coverage,
            "c2a_distinct_exact_commands": len(c2a_union),
            "c2a_unresolved_timestamp_intervals": sum(
                int(row['command_instance']) not in c2a_union for row in gpu_timestamp_rows),
            "all_exact_distinct_commands": len(attributed_union),
            "all_exact_unresolved_timestamp_intervals": len(unresolved_rows),
            "coverage_csv": "gpu_exact_attribution_coverage.csv",
            "unresolved_commands_csv": "gpu_unresolved_command_instances.csv",
            "stage_summary_csv": "gpu_execution_stage_summary.csv",
            "overlap_csv": "gpu_execution_overlap.csv",
            "summed_gpu_duration_is_not_utilization": True,
            "typed_stage_exact_submissions": sum(
                row['association_status'] == 'EXACT' for row in typed_stage_rows),
            "typed_stage_missing_evidence_intervals": sum(
                row['association_status'] == 'MISSING_EVIDENCE' for row in typed_stage_rows),
            "typed_stage_coverage_csv": "gpu_typed_stage_coverage.csv",
            "typed_stage_summary_csv": "gpu_typed_stage_timing_summary.csv",
            "typed_command_rows_csv": "gpu_typed_command_stages.csv",
        },
        "cadence_timing_breakdown": {
            "source_rows": len(cadence_rows),
            "csv": "cadence_timing_breakdown.csv",
            "host_deadline_margins_use_recorder_monotonic_clock": True,
            "gpu_start_end_are_queue_local_ticks": True,
            "calibrated_host_gpu_correlation": "UNAVAILABLE_IN_CAPTURE",
            "uncalibrated_gpu_ticks_are_not_compared_to_host_deadlines": True,
        },
        "queue_gap_analysis": {
            "candidate_count": len(queue_gap_rows),
            "cause_counts": dict(sorted((cause, sum(
                row["first_classified_cause"] == cause for row in queue_gap_rows))
                for cause in sorted({row["first_classified_cause"] for row in queue_gap_rows}))),
            "csv": "queue_gap_analysis.csv",
            "host_gpu_clock_domains_separate": True,
        },
        "shutdown_presentation_ownership": {
            "outstanding_request_count": len(shutdown_ownership_rows),
            "wsi_release_states": dict(sorted((state, sum(
                row["wsi_release_state"] == state for row in shutdown_ownership_rows))
                for state in sorted({row["wsi_release_state"]
                                     for row in shutdown_ownership_rows}))),
            "csv": "shutdown_presentation_ownership.csv",
            "feedback_is_not_wsi_release_authority": True,
        },
        "shutdown_owner_admission": {
            "snapshot_count": len(shutdown_admission_rows),
            "quiescence_failures": sum(row["snapshot_kind"] == "QUIESCENCE_RESULT"
                                        for row in shutdown_admission_rows),
            "csv": "shutdown_owner_admission.csv",
            "observations_are_not_close_authority": True,
        },
        "vulkan_gpu_timestamp_capability_events": sum(
            e["component"] == 17 and e["reason"] == 9 for e in events),
        "video_producer_hot_path_csv": "video_producer_hot_path.csv",
        "producer_target_ownership": {
            "transition_rows": len(producer_target_rows),
            "capacity_snapshot_count": sum(row["record_type"] == "capacity_snapshot"
                                            for row in producer_target_rows),
            "capacity_entry_rows": sum(row["record_type"] == "capacity_entry"
                                        for row in producer_target_rows),
            "capacity_reader_rows": sum(row["record_type"] == "capacity_reader"
                                         for row in producer_target_rows),
            "capacity_exhaustion_rows": len(producer_capacity_rows),
            "lifecycle_csv": "producer_target_ownership.csv",
            "capacity_csv": "producer_capacity_exhaustion.csv",
            "exact_snapshot_join": "SNAPSHOT_IDENTITY_AND_ENTRY_INDEX",
            "completion_token_note": "Generic target ownership is joined to backend completion by exact source/work generation; no token is fabricated in this report.",
        },
        "video_producer_stage_summary_csv": "video_producer_stage_summary.csv",
        "video_producer_submission_reconciliation_csv":
            "video_producer_submission_reconciliation.csv",
        "video_producer_span_count": sum(row["record_type"] == "span"
                                          for row in video_producer_rows),
        "video_producer_unmatched_queue_lock_observations": sum(
            row["record_type"] in ("queue_wait", "queue_held", "queue_mutex_wait") and
            row["source_epoch"] == 0
            for row in video_producer_rows),
        "frame_stage_latency_summary_csv": "frame_stage_latency_summary.csv",
        "scheduler_decision_count": len(scheduler_rows),
        "scheduler_timing_csv": "scheduler_timing.csv",
        "limitations": [
            "Numeric facts are component-specific; see schema mapping in tools/vulkan-flight/README.md.",
            "Only instrumented call sites are observable; absence is not evidence that an uninstrumented stage did not run.",
            "No pixel readback or complete decoder packet lifecycle is included yet.",
            "Audio queue/sink and ActiveAE sync/flush are present, but authoritative device consumption, underrun detection and all master-clock decisions are not yet joined.",
            "Kodi command-pool and completion-marker submissions expose exact semaphore edges. Native libplacebo vkQueueSubmit/vkQueueSubmit2 submissions are intercepted at its proc-address boundary with exact queue arguments/results; GPU timestamps and the complete cross-resource borrow graph remain outside this recorder boundary.",
            "A sidecar shared mapping preserves available fixed records after process abort; a torn slot, unpersisted header update, machine loss, or storage failure can still lose events and is reported as incomplete.",
            "GPU query timestamps bracket each instrumented command buffer only; explicit wait-edge timestamps and calibrated host/GPU clock correlation are not provided. Completion polling remains a separate host-observation bound.",
            "cadence_timing_breakdown.csv reports the first observed host-stage deadline crossing, not a causal verdict. GPU ticks are kept in their queue-local domain; submit-to-GPU-start latency is blank unless a calibrated clock-correlation event exists.",
            "Submission edge records preserve queue identity and semaphore values; source joins are direct for command-bound executors and remain unavailable for opaque libplacebo-internal submissions.",
            "Scheduler timing snapshots are available only for RENDER_MANAGER SELECT reason 10; legacy captures cannot provide scheduler-to-T latency or clock-state joins.",
            "Scheduler PTS and media-time values use DVD clock units; elapsed stage durations use the shared recorder monotonic clock.",
        ],
    }
    (outdir / "summary.json").write_text(json.dumps(report, indent=2) + "\n", encoding="utf-8")
    (outdir / "producer_consumer_progression.csv").write_text(
        "seq,mono_ns,component,event,result,reason,facts\n" + "".join(
            f"{e['seq']},{e['mono_ns']},{e['component_name']},{e['event_name']},"
            f"{e['result']},{e['reason']},{e['facts_text']}\n" for e in normalized),
        encoding="utf-8")
    (outdir / "first_failures.csv").write_text(
        "seq,mono_ns,component,event,result,reason,component_detail,facts\n" + "".join(
            f"{e['seq']},{e['mono_ns']},{e['component_name']},{e['event_name']},"
            f"{e['result']},{e['reason']},{e['component_detail']},{e['facts_text']}\n"
            for e in failures),
        encoding="utf-8")
    # Keep the human-readable acceptance report deliberately evidence-bounded:
    # absent stages remain gaps, not inferred failures or successful handoffs.
    report_lines = [
        "# Vulkan flight analysis",
        "",
        f"- Capture session: `{header.get('session')}`",
        f"- Recorded events: {len(events):,} / selected: {header.get('selected', header.get('attempted', header.get('recorded'))):,} / attempted: {header.get('attempted', header.get('recorded')):,}",
        f"- Uncommitted event loss: {header.get('dropped', 0):,}",
        f"- Rolling-tail overwrites: {header.get('overwritten', 0) or 0:,}",
        f"- Recorder write failures: {header.get('write_failures', 0) or 0:,}",
        f"- Capture profile: {header.get('profile', 'FULL')} "
        f"(valid={header.get('profile_valid', True)})",
        f"- Integrity: **{'complete' if report['trace_complete'] else 'incomplete'}**",
        f"- Event ordering: {report['ordering']}",
        f"- Scheduler decision snapshots: {len(scheduler_rows):,} (older captures may have none)",
        f"- Explicit user pause/play transitions: {len(playback_control_rows):,}",
        f"- Playback intervals (explicit applied controls + scheduler observations): {len(playback_segments):,}",
        "",
        "## Source-qualified progress",
        "",
        f"- Unique scheduler sources: {pipeline_summary['unique_scheduler_sources']}",
        f"- Unique video-T sources: {pipeline_summary['unique_video_t_sources']}",
        f"- Unique completed PQ-output sources: {pipeline_summary['unique_pq_output_sources']}",
        f"- Unique native-submitted sources: {pipeline_summary['unique_native_submitted_sources']}",
        f"- Unique sources joined to PRESENTED feedback: {pipeline_summary['unique_presented_video_sources']}",
        f"- Repeated same-source PRESENTED feedback after first: "
        f"{pipeline_summary['repeated_presentations_after_first']}",
        f"- Feedback IDs source-joined: {pipeline_summary['source_joined_feedback_ids']}; "
        f"unmatched: {pipeline_summary['feedback_ids_unmatched_to_source_submit']}",
        f"- Exact compositor PRESENTED joins: {physical_summary['presented_feedback_count']:,}; "
        f"clock-comparable: {physical_summary['clock_comparable_presented']:,}",
        f"- Physical phase p50/p90/p95/p99/max (ns): "
        f"{physical_summary['presentation_phase_ns']}",
        f"- Callback delivery delay p50/p90/p95/p99/max (ns): "
        f"{physical_summary['callback_delivery_delay_ns']}",
        f"- Compositor refresh-sequence spacing: "
        f"{physical_summary['refresh_count_spacing_histogram']} "
        f"(2/3-refresh fraction: {physical_summary['two_or_three_refresh_spacing_fraction']})",
        f"- Physical source order comparable: {physical_summary['source_order_clock_comparable']}; "
        f"inversions: {physical_summary['source_order_inversions']}",
        f"- Exact-source latency stages with samples: "
        f"{sum(row['samples'] > 0 for row in latency_summary)}/{len(latency_summary)}",
        f"- Source/ticket-linked Vulkan commands: {gpu_command_summary['linked_command_count']}; "
        f"unlinked submitted commands: {gpu_command_summary['unlinked_submitted_command_count']}",
        "",
        "## Realized Wayland output contracts",
        "",
        f"- Activation-time output contract rows: {len(wayland_output_route_rows):,}; "
        f"complete selection/realization pairs: "
        f"{sum(row['selection_record'] == 'PRESENT' and row['realized_contract_record'] == 'PRESENT' for row in wayland_output_route_rows):,}",
        "- `wayland_output_routing.csv` joins display/output-environment facts and the selected "
        "VkFormat/VkColorSpace to runtime owner, runtime generation, surface generation, and "
        "swapchain generation. A Wayland global name is connection-local; the backend identifier "
        "is recorded as FNV-1a-64 and can be matched against the archived connector snapshot.",
        "",
        "`frame_pipeline.csv` joins only exact source-bearing events; blank stages mean the "
        "capture has no matching instrumented observation, not that the operation did not occur.",
        "RenderManager detail 31 records exact source/slot-reservation intervals and the minted "
        "ticket from renderer submission onward in `render_manager_submission_timing.csv`; lock "
        "attempt/acquire/release boundaries separate wait from held time. The recorder observations "
        "are diagnostic only and do not change authority.",
        "`video_producer_hot_path.csv` pairs monotonic spans by exact source/ticket, slot, runtime "
        "and execution context. `PL_RENDER_IMAGE` and `PL_GPU_FLUSH` are separate CPU-call "
        "durations; neither is a hardware GPU execution timestamp. Queue callback wait/held "
        "intervals receive a source identity only when an exact same-thread/context span encloses "
        "them. Queue mutex acquisition wait is measured inside `VulkanQueueAuthority::Acquire`; "
        "queue-lock held time is a separate interval through the matching unlock callback. "
        "`video_producer_submission_reconciliation.csv` joins these spans to the outer "
        "RenderManager `SubmitVideoPicture()` interval by exact source, ticket and slot, reports "
        "the union of observed span coverage and explicit uncovered time, and separates target "
        "realization from reuse. `RENDERER_LOGGING_TOTAL` sums synchronous CLog formatting and "
        "sink time inside that source/ticket-qualified call; its result field is the call count. "
        "`pl_gpu_flush()` is measured as a CPU API-call duration; neither its return nor the "
        "`pl_render_image()` duration is a hardware GPU execution timestamp. The libplacebo "
        "backend's internal queue-submit result is not exposed by these hooks; Vulkan timeline "
        "completion remains independently polled and recorded.",
        "`current_t_reconciliation.csv` contains every recorded steady-state PresentRender owner "
        "opportunity, exact CURRENT and producer ticket identities, the unchanged production "
        "reconcile status/pending count, producer/publication state snapshots, and the separate "
        "read-only mask for the continuation's remaining guards. A/B absence-of-opportunity is "
        "classified only after joining these records with exact T completion and source transitions; "
        "the event itself never infers completion from a missing poll.",
        "Feedback is associated with a Kodi presenter attempt by exact feedback ID.",
        "`frame_stage_latency_summary.csv` reports nearest-rank min/p50/p90/p99/max only from exact-source joins; missing-source counts remain explicit.",
        "",
        "## Output-environment waits",
        "",
        f"- Raw observations: {output_environment_event_count:,}",
        f"- Adjacent identical runs: {len(output_environment_rows):,}",
        f"- Repeated observations represented by run counts: "
        f"{output_environment_event_count - len(output_environment_rows):,}",
        "- Recipe-wait result codes are decoded separately from stable-authority comparison fields.",
        "",
        "## Limits",
        "",
        *[f"- {item}" for item in report["limitations"]],
        "- Explicit user pause/play actions are separate from observed scheduler clock state; internal pauses are not attributed to a user action.",
        "- Playback-segment boundaries are first observed scheduler snapshots of a new state, not inferred action times.",
        "- Missing scheduler/clock decision inputs prevent cadence and scheduler-ahead latency claims.",
        "- Native submit and Wayland PRESENTED are separate; feedback without an exact ID join is not assigned to a source.",
        "- Physical presentation phase is computed only when compositor and recorder clock IDs match; callback arrival is never used as a substitute.",
    ]
    (outdir / "report.md").write_text("\n".join(report_lines) + "\n", encoding="utf-8")
    return report


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("trace", type=Path)
    parser.add_argument("--out", type=Path, required=True)
    parser.add_argument("--presentation-start-ns", type=int,
                        help="optional inclusive monotonic start for physical-presentation summary")
    parser.add_argument("--presentation-end-ns", type=int,
                        help="optional exclusive monotonic end for physical-presentation summary")
    parser.add_argument("--gui-timeline-iteration", type=int, action="append",
                        dest="gui_timeline_iterations",
                        help="include this application iteration in the GUI causal timeline; repeatable")
    parser.add_argument("--gui-timeline-rejection-reason",
                        help="select GUI causal iterations rejected by predicate name or numeric ID")
    parser.add_argument("--native-causality-only", action="store_true")
    parser.add_argument("--phase-markers", type=Path,
                        help="operator markers, each line MONOTONIC_NS PHASE_NAME")
    args = parser.parse_args()
    if args.native_causality_only:
        header, events = read_trace(args.trace)
        intervals = []
        if args.phase_markers:
            for line in args.phase_markers.read_text().splitlines():
                stamp, name = line.split(maxsplit=1)
                intervals.append((int(stamp), name))
        pipeline, _ = build_frame_pipeline(events)
        report = native_causality.reconstruct(header, events, pipeline, _percentiles, intervals)
        native_causality.write_report(args.out, report)
        return
    result = analyze(args.trace, args.out, args.presentation_start_ns,
                     args.presentation_end_ns, args.gui_timeline_iterations,
                     args.gui_timeline_rejection_reason)
    print(json.dumps({k: result[k] for k in (
        "schema", "recorder_schema", "session", "event_count", "profile", "profile_valid",
        "attempted", "selected", "recorded", "overwritten", "uncommitted", "write_failures", "filtered", "highest_occupancy", "dropped",
        "trace_complete")}, indent=2))


if __name__ == "__main__":
    main()
