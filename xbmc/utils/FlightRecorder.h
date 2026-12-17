#pragma once

#include <algorithm>
#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <mutex>
#include <utility>
#include <string_view>

namespace KODI::UTILS
{
void InitializeFlightRecorder() noexcept;
[[nodiscard]] bool FlightRecorderIsEnabled() noexcept;
[[nodiscard]] bool FlightGuiNavigationSnapshotTraceEnabled() noexcept;
enum class FlightComponent : uint16_t
{
  RENDER_MANAGER = 1,
  VIDEO_RENDERER = 2,
  LIBPLACEBO = 3,
  VULKAN_COMMAND = 4,
  VULKAN_OUTPUT = 5,
  WAYLAND_PRESENT = 6,
  VIDEO_OUTPUT_AUTHORITY = 7,
  AUDIO_CLOCK = 8,
  RUNTIME = 9,
  DECODER = 10,
  OUTPUT_SLOT = 11,
  OUTPUT_ENVIRONMENT = 12,
  COMPOSITION = 13,
  PLAYBACK_CONTROL = 14,
  VIDEO_PRODUCER = 15,
  VIDEO_DIAGNOSTIC = 16,
  VULKAN_SUBMISSION = 17,
  LIBPLACEBO_SUBMISSION = 18,
  PRESENTATION_OWNERSHIP = 19,
  SHUTDOWN_OWNER_ADMISSION = 20,
  GUI_APPLICATION = 21,
  GUI_OUTPUT_LIFECYCLE = 22,
  PQ_GUI_COORDINATOR = 23,
  SDR_OUTPUT_LIFECYCLE = 24,
  GUI_ONLY_PQ_HANDOFF = 25,
  RESOURCE_ADMISSION = 26,
  PYTHON_LIFECYCLE = 27,
  VULKAN_RESOURCE = 28,
  DATABASE_PERFORMANCE = 29,
  MEMORY_PERFORMANCE = 30,
};

// Exact Vulkan image and command-resource observations. These records describe resources and
// commands already owned by Vulkan execution; they do not grant acquisition or retirement.
// All layouts use the recorder's fixed twelve uint64 facts:
// - IMAGE_ALLOCATED: generation, context, physical-device identity, width, height, VkFormat,
//   usage, VkMemoryRequirements::size, memoryTypeBits, selected memoryTypeIndex, VkImage, memory.
// - IMAGE_RELEASED/ABANDONED: the same resource identity and immutable image facts; allocation
//   size and memory-type facts are zero/UINT32_MAX because they are not retained in production.
//   Join to IMAGE_ALLOCATED only by context and image generation.
// - COMPOSITION_TARGET/OUTPUT_TARGET/COMPOSITION_DEPENDENT_READ: pool generation, slot,
//   slot generation, target generation, image generation, runtime owner, runtime generation,
//   context generation, state before, state after, timeline value, packed queue family/index
//   (family in high 32 bits, index in low 32 bits).
// - LAYOUT_BARRIER: raw VkCommandBuffer, image generation, old/new layout, width, height,
//   VkFormat, usage, runtime owner, runtime generation, context generation, packed source/dest
//   VkPipelineStageFlags (source in high 32 bits).
// - SWAPCHAIN_COPY: recording instance, target generation, source image generation,
//   swapchain generation, acquired image index, source/destination VkFormat, copy width/height,
//   runtime owner, runtime generation, context generation.
// - COMMAND_RECORDING: recording instance, raw VkCommandBuffer, command stage, runtime owner,
//   runtime generation, context generation, command slot, queue family/index, and whether
//   runtime-local dependencies are qualified.
// - PRESENTATION_BARRIERS: recording instance, swapchain generation, acquired image index,
//   source target/image generations, source old/new layout (only when result=2; PQ records its
//   source barrier separately as LAYOUT_BARRIER), destination old/new layout, source/destination
//   VkFormat, packed copy extent (width high 32 bits, height low 32 bits). Result is the number
//   of barriers in this event (1 for PQ destination-only, 2 for the native SDR copy pair).
enum class FlightVulkanResourceReason : uint16_t
{
  IMAGE_ALLOCATED = 1,
  IMAGE_RELEASED = 2,
  IMAGE_ABANDONED = 3,
  COMPOSITION_TARGET = 4,
  OUTPUT_TARGET = 5,
  COMPOSITION_DEPENDENT_READ = 6,
  LAYOUT_BARRIER = 7,
  SWAPCHAIN_COPY = 8,
  COMMAND_RECORDING = 9,
  PRESENTATION_BARRIERS = 10,
};

// Owner-local resource admission observations. These records describe one exact attempt and
// the pool/executor state sampled by its owning component. They are diagnostic only and never
// authorize admission, acquisition, completion, publication, or retirement.
enum class FlightResourceAdmissionReason : uint16_t
{
  COMPOSITION_ATTEMPT = 1,
  COMPOSITION_TARGET = 2,
  PQ_ATTEMPT = 3,
  PQ_TARGET = 4,
  PQ_PUBLICATION = 5,
  PQ_EXECUTOR = 6,
};

// Application, GUI and input timeline observations. These describe calls already made by the
// application/window system; their correlation identities are diagnostic only.
enum class FlightGuiPathReason : uint16_t
{
  APPLICATION_LOOP = 1,
  APPLICATION_FRAME_MOVE = 2,
  APPLICATION_RENDER = 3,
  GUI_WINDOW_PROCESS = 4,
  GUI_WINDOW_FRAME_MOVE = 5,
  GUI_WINDOW_RENDER = 6,
  GUI_REDRAW_DECISION = 7,
  WAYLAND_INPUT_QUEUED = 8,
  WAYLAND_INPUT_DELIVERED = 9,
  APP_INPUT_QUEUED = 10,
  APP_INPUT_CONSUMED = 11,
  INPUT_MANAGER_EVENT = 12,
  WAYLAND_POLL = 13,
  WAYLAND_DISPATCH = 14,
  WAYLAND_OWNER_TASK_BATCH = 15,
  GUI_DIRTY_INVALIDATION = 16,
  BEGIN_RENDER = 17,
  PRESENT_RENDER = 18,
  PROGRESS_NATIVE_FRAME_WORK = 19,
  APPLICATION_PROCESS = 20,
  BLOCKED_WORK = 21,
  CANDIDATE_BUILD = 22,
  GUI_ACTION_DISPATCH = 23,
  WAYLAND_KEY_REPEAT_CONFIG = 24,
  GUI_CONTENT_GENERATION_COMPLETED = 25,
  GUI_NAVIGATION_MUTATION = 26,
  GUI_TARGET_WORK_SUBMITTED = 27,
  GUI_TARGET_WORK_COMPLETED = 28,
  INPUT_MANAGER_KEYBOARD_STAGE = 29,
  INPUT_MANAGER_MOUSE_HANDLER = 30,
  INPUT_MANAGER_MOUSE_FALLBACK = 31,
  INPUT_MANAGER_PROCESS_MOUSE = 32,
  INPUT_MANAGER_TOUCH_TRANSLATION = 33,
  APPLICATION_WAIT_FOR_RENDER_PERMIT = 34,
  GUI_TARGET_NAVIGATION_SNAPSHOT_BOUND = 35,
  GUI_CONTENT_NAVIGATION_MATERIALIZED = 36,
  INPUT_MANAGER_KEY_EVENT_STAGE = 37,
  INPUT_MANAGER_KEY_HANDLER_REGISTRATION = 38,
  OWNER_WAIT_BOUNDARY = 39,
  OWNER_WAKE_NOTIFICATION = 40,
  // GUI_APPLICATION span; facts[2] operation code, [3] parent CApplication::Process span,
  // [4] owner thread identity, [5] related message/invoker identity, [6] operation detail,
  // [7] subject hash, and facts[11] elapsed monotonic nanoseconds on SPAN_END.
  APPLICATION_PROCESS_OPERATION = 41,
  GUI_NAVIGATION_KEY_ACTION = 42,
  GUI_NAVIGATION_CONTENT = 43,
  GUI_NAVIGATION_COMPOSITION = 44,
  GUI_NAVIGATION_GPU_SUBMIT = 45,
  GUI_NAVIGATION_GPU_COMPLETE = 46,
  GUI_NAVIGATION_OUTPUT_SUBMIT = 47,
  GUI_NAVIGATION_OUTPUT_COMPLETE = 48,
  GUI_NAVIGATION_WSI_PRESENT = 49,
  GUI_NAVIGATION_FOCUS_MUTATION = 50,
  GUI_NAVIGATION_SNAPSHOT_SELECTED = 51,
  GUI_NAVIGATION_SNAPSHOT_ADVANCED = 52,
  GUI_NAVIGATION_SNAPSHOT_RETIRED = 55,
  GUI_NAVIGATION_COMPOSITION_TARGET = 56,
  GUI_NAVIGATION_COMPOSITION_SNAPSHOT = 57,
  GUI_NAVIGATION_OUTPUT_SOURCE = 58,
  GUI_NAVIGATION_OUTPUT_SNAPSHOT = 59,
  GUI_NAVIGATION_OUTPUT_TARGET = 60,
  GUI_NAVIGATION_OUTPUT_TARGET_COMPLETE = 61,
  GUI_NAVIGATION_WSI_SNAPSHOT = 62,
  GUI_NAVIGATION_WSI_OUTPUT = 63,
  GUI_NAVIGATION_OUTPUT_SNAPSHOT_COMPLETE = 64,
  GUI_NAVIGATION_COMPOSITION_TARGET_COMPLETE = 65,
  GUI_NAVIGATION_COMPOSITION_SNAPSHOT_COMPLETE = 66,
  // GUI/application causality additions. These numeric reason IDs are additive within schema 4.
  GUI_CONTROL_DIRTY_TRANSITION = 67,
  GUI_CONTROL_PROCESS_CAUSE = 68,
  GUI_WINDOW_DIRTY_CONTRIBUTION = 69,
  GUI_INVALIDATION_LATCH = 70,
  GUI_WINDOW_LIFECYCLE = 71,
  GUI_RECONSTRUCTION_DISPOSITION = 72,
  GUI_RETENTION_ELIGIBILITY = 73,
  APPLICATION_SCHEDULER_ELIGIBILITY = 74,
  APPLICATION_WAKE_ATTRIBUTION = 75,
  APPLICATION_OUTPUT_WAIT = 76,
  GUI_DIALOG_AFTER_RENDER_PROPAGATION = 77,
  GUI_UNRENDERED_CHECK = 78,
  GUI_INACTIVE_DIALOG_PROCESS_SUMMARY = 79,
  APPLICATION_VIDEO_SELECTION_WAIT = 80,
  APPLICATION_OWNER_CONTINUATION = 81,
};

//! Diagnostic-only outcomes for exact GPU completion continuation. They grant no authority.
enum class FlightOwnerContinuationOutcome : uint16_t
{
  NO_INITIAL_BUDGET = 1,
  CURRENT_AUTHORITY_DENIED = 2,
  DOWNSTREAM_WAIT_DENIED = 3,
  DOWNSTREAM_WAIT_RETURNED = 4,
  RUNTIME_OR_CALLBACK_GUARD = 10,
  TARGET_LIFECYCLE = 11,
  SURFACE_OR_RESERVATION = 12,
  RUNTIME_OR_GRAPH_IDENTITY = 13,
  EXACT_COMPLETION = 14,
  LATCH_SOURCE_MISMATCH = 15,
  COMPOSITION_OR_OUTPUT = 16,
  CONTINUED_WITHOUT_LATCH = 17,
  CONTINUED_WITH_EXACT_LATCH = 18,
  RECONCILIATION_ATTEMPTED = 19,
};

//! First unqualified boundary of the experimental owner-local video selection wait.
//! These values are diagnostic only and grant no authority to wait or present.
enum class FlightVideoSelectionWaitQualification : uint16_t
{
  NOT_ELIGIBLE_PASS = 0,
  COMPOSITOR_WORK_PENDING = 1,
  NO_EXACT_EARLY_SELECTION = 2,
  COORDINATOR_OR_FOUNDATION_BUSY = 3,
  OUTSTANDING_OWNERSHIP = 4,
  PRODUCER_BUSY = 5,
  CLOCK_UNQUALIFIED = 6,
  DEADLINE_UNQUALIFIED = 7,
  QUALIFIED = 8,
};

enum class FlightGuiUnrenderedReason : uint8_t
{
  CLEAN = 0,
  UNRENDERED_LATCH = 1,
  DIRTY_REGION_LIST = 2,
  PENDING_INVALIDATION = 3,
  MISSING_FULLSCREEN_WINDOW = 4,
  MISSING_STANDARD_OSD_WINDOW = 5,
  FULLSCREEN_WINDOW_DIRTY = 6,
  STANDARD_OSD_DIRTY = 7,
  COMPANION_DIALOG_DIRTY = 8,
};

// Stable bit positions for the ordered, short-circuit retained-OSD qualification checks.
// A clear evaluated bit means the production expression did not reach that predicate.
enum class FlightGuiRetentionPredicate : uint8_t
{
  GUI_SCHEDULED = 0,
  NO_FORCED_RECONSTRUCTION = 1,
  FULLSCREEN_VIDEO = 2,
  RETENTION_ENABLED = 3,
  VIDEO_RENDERING = 4,
  NOT_PLAYER_MENU = 5,
  NO_PLAYER_GUI_WORK = 6,
  NO_PREVIOUS_PLAYER_GUI_WORK = 7,
  OUTPUT_NOT_BLOCKED = 8,
  NO_UNRENDERED_GUI_CHANGES = 9,
  STABLE_OSD = 10,
  STEREO_OFF = 11,
  DIRTY_VISUALIZATION_OFF = 12,
  SMART_REDRAW_OFF = 13,
  VIDEO_LAYER = 14,
  BACKEND_RETAINED_COMPOSITE = 15,
};

// Stable bit positions for the ordered VIDEO_ADMISSION owner/runtime qualification.
enum class FlightProducerWaitPredicate : uint8_t
{
  STEADY_STATE_RUNTIME = 0,
  NO_GUI_RENDER = 1,
  VIDEO_LAYER = 2,
  NO_RELEASE_LATCH = 3,
  NO_SDR_OUTPUT_IN_FLIGHT = 4,
  NO_PRESENTATION_FEEDBACK_PENDING = 5,
  NO_PROGRESSION_PERFORMED = 6,
  RENDER_MANAGER_PRESENT = 7,
  QUALIFIED_RUNTIME_MATCH = 8,
  SCHEDULER_PERMITS_WAIT = 9,
  VIDEO_NOT_ALREADY_PRESENTED = 10,
  NO_TARGET_PREPARING = 11,
  NO_TARGET_RETIRING = 12,
  PRODUCER_OBSERVATION_ACQUIRED = 13,
  PRODUCER_FACTS_AVAILABLE = 14,
  NO_PRODUCER_TRANSACTION = 15,
  NO_PENDING_SUBMISSION = 16,
  NO_PENDING_BOB = 17,
  NO_PREPARED_READ = 18,
  NO_PENDING_WORK_TICKET = 19,
  NO_PREPARED_CANDIDATE_TICKET = 20,
  NO_OUTSTANDING_READ_OWNERSHIP = 21,
  NO_OUTSTANDING_PREPARATION_RESOURCE = 22,
  COORDINATOR_PRESENT = 23,
  COORDINATOR_COMPLETE = 24,
  NO_QUEUED_VIDEO_GUI_TRANSACTION = 25,
  NO_PENDING_SDR_FLIGHT = 26,
  FOUNDATION_PRESENT = 27,
  FOUNDATION_QUIESCENT = 28,
  NO_OUTSTANDING_OWNERSHIP = 29,
  NO_OUTPUT_PUBLICATION = 30,
};

enum class FlightGuiNavigationTraceStage : uint8_t
{
  GUI_CONTENT,
  COMPOSITION,
  COMPOSITION_SUBMIT,
  COMPOSITION_COMPLETE,
  OUTPUT_SUBMIT,
  OUTPUT_COMPLETE,
  OUTPUT_REJECT,
  WSI_PRESENT,
  COUNT,
};

// Diagnostic identity for one immutable GUI image. Every member comes from the
// completed GUI snapshot and its target lease; navigation watermark alone is not
// treated as a frame identity.
struct FlightGuiNavigationSnapshotIdentity
{
  uint64_t navigationEventWatermark{};
  uint64_t watermarkInputIdentity{};
  uint64_t watermarkApplicationIteration{};
  uint64_t contentGeneration{};
  uint64_t targetPoolGeneration{};
  uint64_t targetSlot{};
  uint64_t targetSlotGeneration{};
  uint64_t targetGeneration{};
  uint64_t imageGeneration{};
  uint64_t executionContextGeneration{};

  [[nodiscard]] bool IsValid() const noexcept
  {
    return navigationEventWatermark != 0 && contentGeneration != 0 &&
           targetPoolGeneration != 0 && targetSlotGeneration != 0 && targetGeneration != 0 &&
           imageGeneration != 0 && executionContextGeneration != 0;
  }
  friend bool operator==(const FlightGuiNavigationSnapshotIdentity&,
                         const FlightGuiNavigationSnapshotIdentity&) = default;
};

enum class FlightGuiNavigationSnapshotSelection : uint8_t
{
  SELECTED,
  ALREADY_SELECTED,
  ADVANCED,
  CAPACITY_EXHAUSTED,
  INVALID,
};

// Fixed-capacity diagnostic correlation state. It does not retain or release
// Vulkan resources and cannot authorize any rendering or presentation action.
class FlightGuiNavigationSnapshotTracker
{
public:
  static constexpr std::size_t MAX_SNAPSHOTS = 256;

  [[nodiscard]] FlightGuiNavigationSnapshotSelection Select(
      const FlightGuiNavigationSnapshotIdentity& identity,
      FlightGuiNavigationSnapshotIdentity* previous = nullptr) noexcept;
  [[nodiscard]] bool IsSelected(
      const FlightGuiNavigationSnapshotIdentity& identity) const noexcept;
  [[nodiscard]] bool SelectedForWatermark(
      uint64_t navigationEventWatermark,
      FlightGuiNavigationSnapshotIdentity& identity) const noexcept;
  void MarkOutputSubmitted(const FlightGuiNavigationSnapshotIdentity& identity) noexcept;
  void MarkWsiSubmitted(const FlightGuiNavigationSnapshotIdentity& identity) noexcept;
  [[nodiscard]] std::pair<bool, bool> SubmissionObservations(
      const FlightGuiNavigationSnapshotIdentity& identity) const noexcept;
  [[nodiscard]] std::size_t SelectedCount() const noexcept;

private:
  struct SnapshotEntry
  {
    FlightGuiNavigationSnapshotIdentity identity;
    std::atomic<uint8_t> state{0}; // 0 empty, 1 being published, 2 immutable and visible
    std::atomic<bool> outputSubmitted{false};
    std::atomic<bool> wsiSubmitted{false};
  };

  std::mutex m_writeMutex;
  std::array<SnapshotEntry, MAX_SNAPSHOTS> m_snapshots{};
};

struct FlightGuiTargetResourceIdentity
{
  uint64_t poolGeneration{};
  uint64_t slot{};
  uint64_t slotGeneration{};
  uint64_t targetGeneration{};
  uint64_t imageGeneration{};
  uint64_t executionContextGeneration{};
  friend bool operator==(const FlightGuiTargetResourceIdentity&,
                         const FlightGuiTargetResourceIdentity&) = default;
};

[[nodiscard]] std::array<uint64_t, 12> MakeFlightGuiOutputSourceCorrelationFacts(
    uint64_t navigationWatermark, uint64_t outputCommandIdentity,
    const FlightGuiTargetResourceIdentity& source,
    const FlightGuiTargetResourceIdentity& output) noexcept;
[[nodiscard]] std::array<uint64_t, 12> MakeFlightGuiCompositionTargetCorrelationFacts(
    uint64_t navigationWatermark, uint64_t compositionCommandIdentity,
    uint64_t completionToken, const FlightGuiTargetResourceIdentity& destination,
    const FlightGuiNavigationSnapshotIdentity& snapshot) noexcept;
[[nodiscard]] std::array<uint64_t, 12> MakeFlightGuiCompositionSnapshotCorrelationFacts(
    uint64_t compositionCommandIdentity, uint64_t completionToken,
    const FlightGuiNavigationSnapshotIdentity& snapshot) noexcept;
[[nodiscard]] std::array<uint64_t, 12> MakeFlightGuiWsiCorrelationFacts(
    uint64_t feedbackIdentity, const FlightGuiNavigationSnapshotIdentity& snapshot,
    uint64_t surfaceGeneration) noexcept;
[[nodiscard]] std::array<uint64_t, 12> MakeFlightGuiOutputTargetCorrelationFacts(
    uint64_t navigationWatermark, uint64_t outputCommandIdentity, uint64_t completionToken,
    const FlightGuiTargetResourceIdentity& output) noexcept;
[[nodiscard]] std::array<uint64_t, 12> MakeFlightGuiWsiOutputCorrelationFacts(
    uint64_t feedbackIdentity, uint64_t surfaceGeneration,
    const FlightGuiTargetResourceIdentity& output, uint64_t presentSerial,
    uint64_t swapchainGeneration, uint64_t imageIndex, uint64_t imageGeneration) noexcept;

enum class FlightGuiOutputReason : uint16_t
{
  PREPARATION_REQUEST = 1,
  PREPARATION_INTENT = 2,
  PREPARATION_VALIDATION = 3,
  CANDIDATE_BUILD = 4,
  CANDIDATE_ARM = 5,
  BLOCKED_WORK = 6,
};

// Immutable diagnostic links from the GUI snapshot already consumed by an output transaction.
// These events observe existing output/native transitions and grant no authority.
enum class FlightGuiOutputLifecycleReason : uint16_t
{
  SDR_PUBLICATION = 101,
  PQ_PUBLICATION = 102,
  SDR_NATIVE_ATTEMPT = 103,
  PQ_NATIVE_ATTEMPT = 104,
};

enum class FlightPreparationPredicate : uint16_t
{
  NONE = 0,
  OWNER_THREAD = 1,
  INVALID_INTENT = 2,
  WAYLAND_TARGET_ABSENT = 3,
  PQ_CONTRACT_ABSENT = 4,
  PQ_CONTRACT_INVALID = 5,
  IMAGE_DESCRIPTION_OWNER_ABSENT = 6,
  COMPOSITION_GRAPH_ABSENT = 7,
  COMPOSITION_PREPARATION_ABSENT = 8,
  COMPOSITION_PREPARATION_INVALID = 9,
  OUTPUT_ENVIRONMENT_ABSENT = 10,
  GUI_ENVIRONMENT_FACTS_NOT_AUTHORITATIVE = 11,
  OUTPUT_RANGE_ABSENT = 12,
  GUI_REFERENCE_WHITE_ABSENT = 13,
  PREPARED_PQ_REPRESENTATION_ABSENT = 14,
  SURFACE_ENCODING_NOT_PQ = 15,
  PRIMARIES_NOT_BT2020 = 16,
  TRANSFER_NOT_PQ = 17,
  OUTPUT_RANGE_MISMATCH = 18,
  CHANNEL_DEPTH_MISMATCH = 19,
  PREPARATION_MODE_NOT_HDR_LINEAR_BT2020 = 20,
  OUTPUT_POLICY_ABSENT = 21,
  OUTPUT_POLICY_AUTHORITY_MISMATCH = 22,
  OUTPUT_POLICY_GENERATION_MISMATCH = 23,
  PRESENTATION_TARGET_GENERATION_MISMATCH = 24,
  PRESENTATION_TARGET_IDENTITY_MISMATCH = 25,
  RESOURCE_PENDING = 26,
  RESOURCE_NOT_READY = 27,
  READY_RESOURCE_FACTS_ABSENT = 28,
  RUNTIME_OWNER_MISMATCH = 29,
  OUTPUT_POLICY_MISMATCH = 30,
  SURFACE_OR_DRAWABLE_MISMATCH = 31,
  OUTPUT_DESCRIPTION_CONTRACT_MISMATCH = 32,
  WORKING_DOMAIN_OR_EXECUTION_CONTEXT_MISMATCH = 33,
  CANDIDATE_SCOPE_REJECTED = 34,
  UNKNOWN = 65535,
};
// Exact Vulkan vkQueueSubmit observations. SUBMIT records are emitted only while the
// opt-in recorder is enabled. Header facts identify queue order and command provenance;
// WAIT/SIGNAL records serialize each semaphore dependency without packing away values/stages.
// COMMAND_STAGE_ASSOCIATION facts are recording instance, FlightVulkanCommandStage, owner,
// runtime generation, execution-context generation, queue sequence, slot, queue family/index,
// queue handle, completion timeline value (zero when unavailable), and marker sequence. SUBMIT
// means native queue submission succeeded; REJECT means it did not. This record is diagnostic.
enum class FlightVulkanSubmitReason : uint16_t
{
  HEADER = 1,
  WAIT_BINARY = 2,
  WAIT_TIMELINE = 3,
  SIGNAL_BINARY = 4,
  SIGNAL_TIMELINE = 5,
  COMPLETION_MARKER = 6,
  SOURCE_BINDING = 7,
  // SOURCE_BINDING result: 0 legacy/unknown, 1 PQ output command, 2 native copy command.
  // GPU_TIMESTAMPS brackets the whole command (including barriers/dependency stalls),
  // uses the queue's raw timestamp domain, and is emitted only after exact completion. facts
  // 10 and 11 are availability values for the start/end queries (VK_QUERY_RESULT_WITH_AVAILABILITY_BIT).
  GPU_TIMESTAMPS = 8,
  GPU_TIMESTAMP_CAPABILITY = 9,
  COMMAND_MARKER_BINDING = 10,
  COMPLETION_FIRST_POLL = 11,
  COMPLETION_FIRST_PENDING = 12,
  // One bounded summary emitted when an exact command's completion is observed.
  // facts: instance, token value, presentation generation, slot, execution-context generation,
  // poll attempts, pending results, first poll ns, first/last pending poll-start ns,
  // maximum interval between poll starts, packed queue family/index. Event mono_ns is
  // completion observation.
  COMPLETION_POLL_SUMMARY = 13,
  COMMAND_STAGE_ASSOCIATION = 14,
};

// Typed stage attached to the exact VulkanCommandRecording identity. Zero is deliberately
// unclassified; stages are diagnostic labels and never grant execution or retirement authority.
enum class FlightVulkanCommandStage : uint8_t
{
  UNCLASSIFIED = 0,
  COMPOSITION = 1,
  GUI_FRAME_TARGET = 2,
  GUI_OFFSCREEN_DRAW = 3,
  GUI_TEXTURE_UPLOAD = 4,
  GUI_PIXEL_PROBE = 5,
  SDR_OUTPUT = 6,
  PQ_OUTPUT = 7,
  NATIVE_PRESENTATION = 8,
  OFFSCREEN_TARGET = 9,
  OFFSCREEN_DRAW = 10,
  FUSED_COMPOSITION_OUTPUT = 11,
};
// GUI_ONLY composition -> SDR output dependent-read lifecycle. These are observations of
// existing command/lease ownership; they grant no scheduling or release authority.
enum class FlightSdrOutputReason : uint16_t
{
  PENDING_COMPOSITION_HANDOFF = 1,
  DEPENDENT_READ_RESERVED = 2,
  SUBMITTED_WITH_PENDING_SOURCE = 3,
  DEPENDENT_READ_RELEASED = 4,
  SOURCE_TARGET_RETIRED = 5,
  EXECUTOR_RECONCILE = 6,
  EXECUTOR_TAKE_COMPLETED = 7,
  OUTPUT_PUBLICATION = 8,
  PRESENT_DECISION = 9,
  OWNER_RETURN = 10,
  EXECUTOR_SOURCE_IDENTITY = 12,
  DEPENDENT_READ_STATE = 13,
  SAME_OWNER_PRESENT_CONTINUATION = 14,
  NO_TARGET_AVAILABLE = 15,
  // Exact source provenance for every successfully published SDR output.
  // facts: pool generation, slot, slot generation, target generation, image generation,
  // source epoch/sequence/timeline, optional ticket authority generation/value (0/0 absent),
  // runtime generation, execution-context generation. result: 1=video source bound,
  // 2=source-less GUI_ONLY publication, 3=source-less video-mode publication. Diagnostic only.
  VIDEO_SOURCE_BINDING = 16,
  // Coordinator transaction context for a completed SDR publication. facts: transaction ID,
  // reconciliation opportunity (zero only if unavailable), exact output pool/slot/slot and
  // target generations, image generation, videoExpected, qualification decision, effective
  // composition mode, output completion token, GUI content generation. Diagnostic only.
  OUTPUT_TRANSACTION_CONTEXT = 17,
};

//! GUI_ONLY HDR/PQ pending-composition handoff. These are observations of the existing
//! composition/PQ command and lease lifecycle; they confer no completion or presentation authority.
enum class FlightGuiOnlyPqHandoffReason : uint16_t
{
  PENDING_PRODUCER = 1,
  DEPENDENT_READ_RESERVED = 2,
  OUTPUT_SUBMITTED = 3,
  HOST_COMPOSITION_COMPLETE = 4,
  OUTPUT_PUBLISHED = 5,
  DEPENDENT_READ_RELEASED = 6,
  TARGET_RETIRED = 7,
  REJECTED = 8,
  SAME_OWNER_PRESENT_REEVALUATION = 9,
  SAME_OWNER_PRESENT_RESULT = 10,
  PUBLICATION_OWNER_TRANSITION = 11,
  PUBLICATION_TARGET_PRESENTER_RESULT = 12,
  READYOUTPUT_PRESENTER_OBSERVATION = 13,
  READYOUTPUT_PRESENTER_WSI_STATE = 14,
  READYOUTPUT_RUNTIME_PROGRESS_STATE = 15,
  POST_TAKE_CONTINUATION = 16,
};

// Owner-side PQ VIDEO_GUI coordinator reconciliation. Facts are numeric snapshots only; these
// events do not grant admission, completion, publication, or retirement authority. The first
// fact on every event is a recorder-local invocation identity, followed by the exact owner
// opportunity when one was propagated (zero means unavailable).
enum class FlightPqGuiReconcileReason : uint16_t
{
  ENTRY = 1,
  COMPOSITION_RECONCILE = 2,
  EXECUTION_CAPACITY = 3,
  EXECUTE_PENDING_COMPOSITION = 4,
  WAITING_FOR_SUBMISSION = 5,
  PUBLICATION_MATCH = 6,
  SOURCE_RELEASE = 7,
  EXECUTOR_REARM = 8,
  TERMINAL = 9,
  ENTRY_EXECUTOR_STATE = 10,
  PUBLICATION_IDENTITY_DETAILS = 11,
  PUBLICATION_SOURCE_DETAILS = 12,
  CAPACITY_LIFETIME_DETAILS = 13,
  PENDING_SOURCE_DETAILS = 14,
};
// LIBPLACEBO_SUBMISSION event reasons. Header facts are execution ID, Vulkan context
// generation, queue handle/family/index, per-queue sequence, API, submit/command/wait/signal
// counts, and host timestamp immediately before the native call. Dependency records are keyed
// by execution ID + queue sequence; source binding records carry that same key and the complete
// FlightVideoWorkIdentity split over two events. Reason FULL_RESULT stores all 32 VkResult bits;
// the event result field remains a compact signed-16-compatible summary.
enum class FlightLibplaceboSubmitReason : uint16_t
{
  HEADER = 1,
  WAIT = 2,
  SIGNAL = 3,
  COMMAND_BUFFER = 4,
  SOURCE_BIND_BEGIN = 5,
  SOURCE_BIND_DETAIL = 6,
  SOURCE_BIND_END = 7,
  FENCE = 8,
  EXECUTION_CONTEXT = 9,
  FULL_RESULT = 10,
  INTERCEPT_UNAVAILABLE = 11,
};
// Shutdown-only, read-only snapshots of an already-owned PQ presentation request.
// REQUEST identifies the exact source/ticket and WSI image; EXECUTION_STATE and
// OUTPUT_STATE repeat the owner/runtime/image key and expose current executor, GPU,
// target, permit, and WSI facts. These observations grant no release authority.
enum class FlightPresentationOwnershipReason : uint16_t
{
  REQUEST = 1,
  EXECUTION_STATE = 2,
  OUTPUT_STATE = 3,
};
enum class FlightShutdownOwnerAdmissionReason : uint16_t
{
  QUIESCENCE_RESULT = 1,
  ACTIVE_OUTPUT = 2,
  GUI_PARTICIPANT = 3,
  PREPARATION_OWNER = 4,
  RETIREMENT = 5,
  GUI_CONSUMER = 6,
  WAYLAND_OWNER_REQUEST = 7,
  GUI_RETIREMENT_PROGRESS = 8,
};
enum class FlightGuiRetirementRejectReason : uint16_t
{
  NONE = 0,
  RESOURCE_IDENTITY_UNAVAILABLE = 1,
  OWNER_INSTANCE_MISMATCH = 2,
  CREATION_OWNER_MISMATCH = 3,
  RESOURCE_GENERATION_MISMATCH = 4,
  RUNTIME_NOT_QUIESCENT = 5,
  COMPOSITION_GRAPH_UNAVAILABLE = 6,
  TARGET_OWNERSHIP_OUTSTANDING = 7,
  PARTICIPANT_SNAPSHOT_UNAVAILABLE = 8,
  RETIRING_RECORD_ABSENT = 9,
  PARTICIPANT_STILL_OWNS_RESOURCE = 10,
  COMPLETION_STATUS_REJECTED = 11,
  COMPLETION_ACCEPTED_RESOURCE_NOT_TERMINAL = 12,
  CONSUMER_USE_OUTSTANDING = 13,
};
enum class FlightEvent : uint16_t
{
  ADMIT = 1,
  SELECT = 2,
  SUBMIT = 3,
  COMPLETE = 4,
  REJECT = 5,
  DEFER = 6,
  SUPERSEDE = 7,
  REVOKE = 8,
  TRANSFER = 9,
  RETIRE = 10,
  FREE = 11,
  STATE = 12,
  SPAN_BEGIN = 13,
  SPAN_END = 14,
};

// Bounded capture selections. FULL preserves the original opt-in recorder behavior.
// Focused profiles are deliberately explicit and are serialized in the capture header.
enum class FlightRecorderProfile : uint32_t
{
  FULL = 0,
  CLOCK_CADENCE = 1,
  VULKAN_PRESENTATION = 2,
  SHUTDOWN_OWNERSHIP = 3,
  SLOT_ADMISSION = 4,
  OWNER_PROGRESS = 5,
  RENDERER_COMPARISON = 6,
  GUI_NAVIGATION = 7,
  VIDEO_QUALIFICATION = 8,
  AV_STARTUP_QUALIFICATION = 9,
  GUI_CAUSALITY = 10,
  APPLICATION_LATENCY = 11,
  DATABASE_PERFORMANCE = 12,
  MEMORY_PERFORMANCE = 13,
};

// Performance aggregates are emitted once at normal recorder shutdown. The key is three
// opaque numeric identities; values are saturating sums. No raw SQL, path, label, or user data
// is stored. The fixed aggregate table bounds memory independently of workload size.
inline constexpr std::size_t FLIGHT_PERFORMANCE_AGGREGATE_CAPACITY = 1024;
inline constexpr uint16_t FLIGHT_PERFORMANCE_AGGREGATION_STATUS_REASON = 65535;

enum class FlightDatabasePerformanceReason : uint16_t
{
  // All reasons use facts[0..2] as opaque grouping keys, facts[3..10] as saturating sums,
  // and facts[11] as a maximum. No SQL text, database path, or result value is recorded.
  // OPERATION_SUMMARY keys: database-family hash, operation ID, caller ID; values:
  // count, wall ns, thread CPU ns, failures, then four reserved zeros; max wall ns.
  // QUERY_SUMMARY keys: database-family hash, caller ID, query-family hash; values:
  // count, wall ns, thread CPU ns, prepare ns, SQLite execute ns, Kodi materialize ns,
  // finalize ns, failures; max total wall ns.
  // SQLITE_COUNTER_SUMMARY uses the same keys; values: count, VM steps, full-scan steps,
  // sort operations, automatic-index operations, reprepares, statement-memory bytes sum,
  // reserved zero; max single statement-memory sample.
  // RESULT_LIFETIME_SUMMARY uses the same keys; values: releases, rows, columns,
  // navigation calls, cursor position, then three reserved zeros.
  // QUERY_DETAIL_SUMMARY uses the same keys; values: count, result rows, columns,
  // navigation calls, release count, released rows, released fields, maximum cursor.
  OPERATION_SUMMARY = 1,
  QUERY_SUMMARY = 2,
  SQLITE_COUNTER_SUMMARY = 3,
  RESULT_LIFETIME_SUMMARY = 4,
  QUERY_DETAIL_SUMMARY = 5,
};

enum class FlightMemoryPerformanceReason : uint16_t
{
  // All reasons use facts[0..2] as grouping keys, facts[3..10] as saturating sums, and
  // facts[11] as a maximum. FILE_ITEM_LIFETIME keys are reserved zeros; values are constructed,
  // destroyed, then six reserved zeros. FILE_ITEM_COPY uses key0=construction(0)/assignment(1),
  // with amount 1; values are count, wall ns, thread CPU ns, amount, then four zeros.
  // MEDIA_TAG_COPY keys are tag-family ID and allocated/detached outcome; values are count,
  // allocation outcomes, then six zeros. FILE_ITEM_LIST keys are copy(1)/rvalue-add(2) and
  // copy-enabled; values are count, wall ns, CPU ns, number of list items, then four zeros.
  // GUI_LIST_ITEM_COPY uses amount 1 with the same timing values. TEXTURE_LIFECYCLE keys are
  // operation, outcome, reserved zero; values are count, wall ns, CPU ns, active map count,
  // unused map count, active estimated bytes, unused estimated bytes, operation amount.
  // Texture byte values are manager estimates, not measured heap size or GPU VRAM.
  FILE_ITEM_LIFETIME_SUMMARY = 1,
  FILE_ITEM_COPY_SUMMARY = 2,
  MEDIA_TAG_COPY_SUMMARY = 3,
  FILE_ITEM_LIST_SUMMARY = 4,
  GUI_LIST_ITEM_COPY_SUMMARY = 5,
  TEXTURE_LIFECYCLE = 6,
};

[[nodiscard]] constexpr bool FlightRecorderProfileIncludesGuiNavigation(
    FlightRecorderProfile profile) noexcept
{
  return profile == FlightRecorderProfile::FULL ||
         profile == FlightRecorderProfile::GUI_NAVIGATION;
}

// Shared A/V startup diagnostics. These reason IDs use existing playback timeline, packet,
// stream, output-generation and physical-receipt identities; they do not create authority.
enum class FlightAvStartupReason : uint16_t
{
  TIMELINE_BOUNDARY = 600,
  CLOCK_FRONTIER = 601,
  CLOCK_RESYNC_SENT = 602,
  AUDIO_RESYNC_DECISION = 603,
  AUDIO_DEMUX_PACKET = 604,
  AUDIO_CODEC_INPUT = 605,
  AUDIO_CODEC_OUTPUT = 606,
  AUDIO_ACTIVEAE_SUBMISSION = 607,
  AUDIO_STARTED = 608,
  AUDIO_SINK_OPEN = 609,
  AUDIO_SYNC_BARRIER = 610,
  AUDIO_PHYSICAL_RECEIPT = 611,
  AUDIO_BACKEND_UNDERRUN = 612,
  AUDIO_SYNC_CORRECTION = 613,
};

// Renderer-comparison-only additions. RenderManager reasons bracket the exact
// backend RenderUpdate transaction for one selected source. Wayland reasons
// bracket EGL's callback-gated swap decision/result and protocol feedback.
// They are observations, not presentation authority.
enum class FlightRendererComparisonReason : uint16_t
{
  RENDER_MANAGER_BACKEND_BEGIN = 360,
  RENDER_MANAGER_BACKEND_END = 361,
  EGL_PRESENT_DECISION = 362,
  EGL_PRESENT_RESULT = 363,
  WAYLAND_FEEDBACK_PRESENTED = 364,
  WAYLAND_FEEDBACK_DISCARDED = 365,
};

// One pair of bounded activation-time witnesses for a realized Wayland output. Both events are
// keyed by runtime owner/generation plus surface/swapchain generation; they grant no authority.
// OUTPUT_SELECTION facts: owner, runtime generation, surface generation, swapchain generation,
// selected wl_output global name (0 unknown), backend-id FNV-1a hash (0 absent), display-output
// snapshot generation, output-environment display/settings generations, packed capability/query
// flags, output-policy authority identity and generation. Packed capability/query flags: bits
// 0..7 DisplayCapabilityQueryStatus, bits 8..10 SupportsHDR10/SupportsHLG/effective Kodi
// hdrEnabled, bit 11 says the published policy snapshot had the exact runtime environment identity,
// bits 16..23 carry HdrOutputPreference only when that identity matched.
// REALIZED_CONTRACT facts: owner, runtime generation, surface generation, swapchain generation,
// selected VkFormat, selected VkColorSpaceKHR, signal, realized surface encoding/primaries/
// transfer/range, and packed channel depth/semantic authority/WSI authority/output-policy
// encoding/output-policy primaries/explicit transfer/explicit range/opaque alpha.
enum class FlightWaylandOutputDiagnosticReason : uint16_t
{
  OUTPUT_SELECTION = 350,
  REALIZED_CONTRACT = 351,
  // Exact prepared Wayland image-description identity and its association with the first WSI
  // present attempt. Reasons 353/354 share serial, feedback, surface and swapchain identities.
  IMAGE_DESCRIPTION_MARSHALLED = 352,
  IMAGE_DESCRIPTION_PRESENT_BINDING = 353,
  IMAGE_DESCRIPTION_PRESENT_BINDING_DETAILS = 354,
};

//! Sparse owner progression for an exact armed presentation candidate. These observations
//! carry candidate/runtime/transition/PTA identity and confer no presentation authority.
enum class FlightWaylandPresentationProgressReason : uint16_t
{
  CANDIDATE_ARMED_WAKE = 355,
  CANDIDATE_OWNER_PROGRESS = 356,
  CALLBACK_INDEPENDENT_FIRST_PRESENT = 357,
  CANDIDATE_ATTACHMENT_OWNER_COMPLETION = 358,
};

enum class FlightWaylandCandidateProgressResult : uint16_t
{
  OWNER_PROGRESS_INVOKED = 0,
  STAGED_OBSERVATION_MISSING = 1,
  FIRST_PRESENTATION_AUTHORITY_MISSING = 2,
  FIRST_PRESENTATION_AUTHORITY_INVALID = 3,
  CANDIDATE_RUNTIME_MISMATCH = 4,
  PREPARING_TARGET_MISMATCH = 5,
  DRAWABLE_MISMATCH = 6,
  AUTHORITY_STALE = 7,
  PQ_VIDEO_AUTHORITY_MISSING = 8,
  RETAINED_OUTPUT_MISSING = 9,
  RETAINED_OUTPUT_MISMATCH = 10,
  RETENTION_LEASE_MISMATCH = 11,
  CALLBACK_INDEPENDENT_OPPORTUNITY = 12,
  OWNER_WAKE_DISPATCHED = 13,
  CALLBACK_ALREADY_READY = 14,
  OWNER_THREAD_UNAVAILABLE = 15,
};

[[nodiscard]] FlightRecorderProfile ParseFlightRecorderProfile(std::string_view value,
                                                               bool& valid) noexcept;
[[nodiscard]] const char* FlightRecorderProfileName(FlightRecorderProfile profile) noexcept;
[[nodiscard]] bool FlightRecorderProfileIsEnabled(FlightRecorderProfile profile) noexcept;
[[nodiscard]] bool FlightRecorderProfileAllows(FlightRecorderProfile profile,
                                               FlightComponent component,
                                               FlightEvent event,
                                               uint16_t reason) noexcept;
// Accumulate bounded, allocation-free performance facts. Callsites must gate expensive fact
// collection (clocks, hashing, snapshots) with FlightRecorderProfileIsEnabled first.
[[nodiscard]] bool AccumulateFlightPerformanceAggregate(
    FlightComponent component,
    uint16_t reason,
    uint64_t key0,
    uint64_t key1,
    uint64_t key2,
    const std::array<uint64_t, 8>& values,
    uint64_t maximum = 0) noexcept;
[[nodiscard]] bool FlightRecorderSaturatingAdd(std::atomic<uint64_t>& target,
                                               uint64_t value) noexcept;

// WAYLAND_PRESENT reason 117's result is this source-derived first presenter gate. Values 1-8
// are pre-WSI deferrals/failures; 9 is SUBMITTED; 10 means this was not a deferred/first-present
// decision; 11/12 describe callback retries and 13 the first-candidate callback bootstrap. These
// labels describe the actual caller branch, not an inferred compositor cause.
enum class FlightWaylandPresenterDecision : uint16_t
{
  ACTIVE_RUNTIME_MISSING = 1,
  FIRST_FEEDBACK_MISSING = 2,
  FIRST_FEEDBACK_ASSOCIATION_REJECTED = 3,
  PQ_READINESS_WAITING = 4,
  PQ_READINESS_FAILED_CLOSED = 5,
  ACTIVATION_COMMIT_BARRIER = 6,
  RUNTIME_PRESENTATION_DEFERRED = 7,
  RUNTIME_PRESENTATION_FAILED = 8,
  NATIVE_SUBMITTED = 9,
  OTHER = 10,
  WSI_ACQUIRE_NO_IMAGE_CALLBACK_RETRY = 11,
  FIRST_CANDIDATE_OUTPUT_CALLBACK_RETRY = 12,
  FIRST_CANDIDATE_CALLBACK_BOOTSTRAP = 13,
};

// Generic SDR GUI presenter diagnostics. These events are observational only and are emitted
// only with the opt-in recorder. Reason 297 is one row per PresentRender opportunity; facts are
// opportunity ID, PresentRender start ns, app iteration, runtime owner/generation, surface and
// drawable generation, target generation, feedback ID, callback trace generation, outstanding
// feedback count, and packed callback/render/video flags. Reasons 298/299 are emitted by the SDR
// presentation coordinator for the exact result and publication/image synchronization identity.
// Reason 300 is the runtime's first no-submit gate or dispatch decision. None of these IDs are
// Wayland protocol object IDs or authority.
enum class FlightGenericSdrPresentReason : uint16_t
{
  PRESENT_RENDER_OPPORTUNITY = 297,
  COORDINATOR_RESULT = 298,
  PUBLICATION_AND_SYNC = 299,
  RUNTIME_GATE = 300,
  PUBLICATION_HANDLE = 301,
  RECONCILE_RESULT = 302,
  VALIDATION_PREDICATE = 303,
  EXECUTOR_EXECUTE_RESULT = 304,
  EXECUTOR_RECONCILE_RESULT = 305,
  NATIVE_PRESENT_CALL_RETURN = 306,
  NATIVE_PRESENT_CALL_ENTER = 307,
  ACQUIRE_CALL_ENTER = 308,
  ACQUIRE_CALL_RETURN = 309,
  COORDINATOR_EXECUTOR_SNAPSHOT = 310,
  SDR_OUTPUT_PUBLICATION_OWNER = 312,
  GUI_COMPOSITION_TRANSACTION_IDENTITY = 313,
  VALIDATION_TARGET_CONTEXT_PUBLICATION_DETAILS = 314,
  VALIDATION_EXTENT_FORMAT_REALIZATION_DETAILS = 315,
  FEEDBACK_ASSOCIATION_RESULT = 317,
  PRESENTATION_FEEDBACK_OPPORTUNITY = 318,
  PRESENT_RENDER_ROUTE = 320,
  PRESENT_RELEASE_IMAGE_SNAPSHOT = 321,
  PRESENT_RENDER_OWNER_ENTRY = 322,
  PRESENT_RENDER_RUNTIME_SELECTION = 323,
  RUNTIME_PROGRESS_OWNER_ENTRY = 324,
  RUNTIME_PROGRESS_OWNER_STOP = 325,
  PRESENT_RENDER_OWNER_STOP = 326,
  PRESENT_RENDER_ENVIRONMENT = 327,
  RUNTIME_PROGRESS_INITIAL_SKIP = 329,
  RUNTIME_PROGRESS_GUI_POLL = 330,
  RUNTIME_PROGRESS_COORDINATOR_RECONCILE = 331,
  PRESENT_RENDER_FRAME_CALLBACK_LINK = 332,
  PRESENT_TARGET_PREFLIGHT_DETAIL = 333,
  PRESENT_RENDER_OUTPUT_OWNER_SNAPSHOT = 334,
  PRESENT_RENDER_STOP_DEPENDENCIES = 335,
  FRAME_COORDINATOR_START_RESULT = 336,
  FRAME_COORDINATOR_RECONCILE_RESULT = 337,
  GUI_COMPOSITION_OPPORTUNITY_LINK = 338,
  SDR_COORDINATOR_NEXT_EDGE = 342,
  SDR_GUI_RETURN = 343,
  VIDEO_GUI_OWNER_SOURCE_SNAPSHOT = 344,
  VIDEO_GUI_OWNER_CAPACITY_SNAPSHOT = 345,
  VIDEO_GUI_OWNER_GENERATION_SNAPSHOT = 346,
  VIDEO_GUI_OWNER_AUTHORITY_SNAPSHOT = 347,
  FRAME_CALLBACK_PRESENTATION_GATE = 348,
  FRAME_CALLBACK_RENDER_GATE = 349,
  // Independent release ADMIT/COMPLETE: opportunity, iteration, runtime owner/generation,
  // presentation generation, source epoch/sequence/timeline; [8] callback generation
  // on ADMIT or feedback ID on COMPLETE, [9] latch-held on COMPLETE.
  OWNER_PRESENTATION_RELEASE = 366,
};

enum class FlightGuiCompositionDiagnosticReason : uint16_t
{
  ADMISSION_ATTEMPT = 310,
  OUTPUT_LEASE_ACQUIRED = 311,
  TRANSACTION_IDENTITY = 313,
};

// Stable diagnostic subreasons for the first-presentation permit/PQ validation corridor.
// These values are telemetry only and never participate in admission or lifetime decisions.
enum class FlightVideoPermitRejectReason : uint16_t
{
  NONE = 0,
  TICKET_INVALID = 1,
  OUTPUT_INVALID = 2,
  FEEDBACK_ID_ZERO = 3,
  SCHEDULER_NOT_RUNNING = 4,
  TICKET_AUTHORITY_GENERATION = 5,
  SCHEDULER_LIFECYCLE_GENERATION = 6,
  TIMELINE_GENERATION = 7,
  OUTPUT_DISPOSITION_NOT_ELIGIBLE = 8,
  RUNTIME_OWNER_MISMATCH = 9,
  RUNTIME_GENERATION_MISMATCH = 10,
  EXECUTION_CONTEXT_MISMATCH = 11,
  WORK_TICKET_MISMATCH = 12,
  SOURCE_MISMATCH = 13,
  OUTPUT_TARGET_GENERATION_ZERO = 14,
  PRESENTATION_TARGET_INVALID = 15,
  DUPLICATE_FEEDBACK_ID = 16,
  PERMIT_ID_EXHAUSTED = 17,
  SLOT_INDEX_INVALID = 18,
  SLOT_STATE_OR_BINDING_MISMATCH = 19,
  EXISTING_PERMIT_NOT_REUSABLE = 20,
  PERMIT_STRUCTURALLY_INVALID = 21,
};

enum class FlightPqPresentInvalidReason : uint16_t
{
  NONE = 0,
  FOUNDATION_MISSING = 1,
  WAYLAND_MISSING = 2,
  OUTPUT_GRAPH_MISSING = 3,
  EXECUTION_CONTEXT_MISMATCH = 4,
  VIDEO_OUTPUT_WITHOUT_PERMIT = 5,
  SWAPCHAIN_MISSING = 6,
  LIFECYCLE_MISSING = 7,
  PRESENT_QUEUE_FAMILY_INVALID = 8,
  PRESENT_QUEUE_NOT_AUTHORIZED = 9,
  CANDIDATE_IDENTITY_INVALID = 10,
  RUNTIME_GENERATION_INVALID = 11,
  OUTPUT_FORMAT_MISMATCH = 12,
  REALIZATION_FORMAT_MISMATCH = 13,
  SURFACE_ENCODING_MISMATCH = 14,
  TRANSFER_MISMATCH = 15,
  PRIMARIES_MISMATCH = 16,
  CHANNEL_DEPTH_MISMATCH = 17,
  REPRESENTATION_ABSENT = 18,
  REPRESENTATION_INVALID = 19,
  REPRESENTATION_FORMAT_MISMATCH = 20,
  REPRESENTATION_EXTENT_MISMATCH = 21,
  REPRESENTATION_SIGNAL_MISMATCH = 22,
};

enum class FlightPqActivationGate : uint16_t
{
  NONE = 0,
  CANDIDATE_DESCRIPTION_READY = 1,
  PQ_OUTPUT_AND_DESTINATION_READY = 2,
  ACTIVATION_IDENTITY_VALID = 3,
  FIRST_PRESENT_NOT_ALREADY_SUBMITTED = 4,
  TRANSITION_SLOT_AVAILABLE = 5,
  TARGET_NOT_POISONED = 6,
};

// First-presentation corridor extensions (FlightComponent::WAYLAND_PRESENT unless noted):
// Reasons 290/291/295 are the bounded records of one WSI_PRESENT_ELIGIBILITY decision. They
// share facts[0] decisionIdentity; 290 carries runtime/target/output/permit identity, 291 carries
// output and scheduler CURRENT source/tickets, 295 carries activation/callback/PQ gates, 296
// carries the runtime-recipe owner identity tuple and exact correlation match, and 297 joins the
// actual PQ graph invocation ID. Reason 294
// immediately precedes VulkanWaylandFrameLifecycle::Present and joins the decision to the acquired
// swapchain image. Existing 274/275 remain actual vkQueuePresent enter/return. Reasons 292/293
// capture sealed candidate/target authority loss and absence of a production retarget edge.
// Their recorded source is the qualification witness. Source advancement alone does not emit
// these events; the actual presentation source/output is bound by the permit/native attempt.
// 270 is one evaluated RenderManager permit predicate; facts[0..4] are request ID, predicate
// index, pass, expected scalar, observed scalar and facts[5..11] retain source/ticket/output
// identity. 271 is the ordered CanPresent() result; facts[0] is its diagnostic call ID, facts[1]
// the passed-predicate mask and facts[2] the first failed predicate (0 means admitted), followed
// by candidate/runtime/source/ticket/target/swapchain/execution identity. 283 records each
// evaluated CanPresent predicate with call ID, expected and observed booleans, and available
// candidate/output identity. 272/273 bracket the owner-side exact-target presentation
// dispatch with candidate, source/ticket, permit, feedback, readiness and activation phase.
// 274/275 bracket the actual vkQueuePresentKHR invocation using its allocated WSI serial and
// exact surface/swapchain/image generations. 276 (RENDER_MANAGER) revalidates each outstanding
// permit against the authoritative output disposition at a CURRENT transition; it is an
// observation only, not a permit revocation. 286 records the detailed PQ presentation-graph
// result, including its invocation and underlying executor status. 287 records the rejected
// output's expected source/ticket and the actual scheduler CURRENT source/ticket alongside the
// production disposition state/reason. Existing
// BeginVideoPresentationIssue remains the sole state-changing authority for permit revocation.
// 288/289 record the pre-issue Begin/Validate callback's first failed authoritative stage against
// the exact permit, active/preparing presentation-target generations, runtime identity and ticket.

// WAYLAND_PRESENT reason 112 joins a source/ticket (when carried by that output owner) and
// feedback ID to the exact vkQueuePresentKHR operation. facts[0..4] are source/ticket, [5]
// feedback ID, [6] Vulkan present serial, [7..10] surface/swapchain/image index/image generation,
// and [11] the low 32-bit VkResult plus acquire-fence/semaphore and release-fence-required bits
// 32..34. The generic SDR publication carries exact source identity but no work-ticket field, so
// its ticket facts are zero rather than inferred. This local serial is not a wl_surface commit ID;
// the Vulkan WSI implementation does not expose that ID.
// RENDER_MANAGER reason 11 / SPAN_END records one FrameMove owner iteration. facts are frame-move
// count, duration ns, CURRENT S/I/G, queued count and front S/I/G/PTS, presentstep, then packed
// FREE/RETIRING slot counts (low/high 32 bits). Scheduler decision type/reason and clock/PTS are
// joined from the existing reason-10 SELECT observation for that exact CURRENT source.
// WAYLAND_PRESENT reason 113 records each existing 50ms frame-callback wait: callback trace
// generation, callback-present-before, wait-signalled, callback-handle-still-present-before-owner-
// reset, elapsed ns, timeout ns. Reason 114 is the on_done wake event and reason 115 is callback
// request admission, both carrying the same diagnostic generation. Reason 116 records the local
// callback proxy's owner-side destroy/clear. Reason 117 is the per-PresentRender candidate/commit
// decision snapshot, reason 118 a result-tagged commit trace, and reason 119 the exact
// PQ runtime present progression result. Reason 120 is the corresponding target/readiness result
// at PresentCompletedOutputForPresentationTarget(). Reason 121 brackets the caller's pacing
// operation with exact source/ticket/runtime/PTA/callback context; reason 122 snapshots PQ
// readiness, candidate description and activation phase at that owner opportunity. All IDs are local correlations;
// no event claims a compositor commit serial or grants authority. Callback generation is not a
// Wayland object ID or scheduling authority.
// Reason 118 result=2 (SUBMIT) is the WSI-owned commit correlation: facts are local trace ID,
// surface generation, presentation-target generation, swapchain generation, feedback ID, runtime
// owner/generation, selected-output identity, callback generation and application iteration.
// Other reason-118 SUBMIT results describe separate Kodi-issued commits: facts[4] is application
// iteration and facts[5] is presentation-opportunity identity. Vulkan WSI exposes no raw
// protocol wl_surface.commit request serial.

// Compact owner-opportunity diagnostics for the steady-state VIDEO_ONLY continuation and
// runtime-owner progression. While flight recording is enabled, each source-correlated owner
// invocation is recorded, including repeated identical states. These codes identify
// flight-recorder reason fields only; they do not participate in runtime eligibility or ownership.
enum class FlightVideoProgressReason : uint16_t
{
  PRESENT_RENDER_CONTINUATION = 240,
  RUNTIME_PROGRESS_CALL = 241,
  PQ_PRESENT_READINESS = 242,
  PQ_FRAME_CALLBACK_PACING = 243,
  CURRENT_T_RECONCILIATION = 244,
  // Every coordinator Start attempt: decision is the production VIDEO_GUI qualification
  // result, including an explicit GUI_ONLY request versus a VIDEO_GUI-to-GUI_ONLY fallback.
  // facts: diagnostic transaction, owner opportunity, source epoch/sequence/timeline,
  // ticket authority/value, videoExpected, requested/effective mode, decision, coordinator
  // state before, exact producer publication present. Diagnostic only.
  COMPOSITION_START_DECISION = 245,
  // Exact RenderManager CURRENT-to-runtime-input resolution at the owner boundary.
  // facts: owner opportunity, runtime owner/generation, CURRENT source/ticket, exact T target
  // and image generation, runtime target generation, and execution context. Diagnostic only.
  VIDEO_FRAME_INPUT_RESOLUTION = 246,
  // SetPresentedVideoFrame transfer result, correlated to the same owner opportunity.
  // facts: owner opportunity, runtime owner/generation, expected, previous frame/source,
  // accepted new frame/source. Diagnostic only.
  VIDEO_FRAME_INPUT_TRANSFER = 247,
  // Resolution predicates paired with VIDEO_FRAME_INPUT_RESOLUTION.
  // facts: owner opportunity, videoExpected, CURRENT, ticket-valid, exact T, frame-resolved,
  // coordinator state; result is FlightVideoFrameResolutionReason. Diagnostic only.
  VIDEO_FRAME_INPUT_STATE = 248,
  // One bounded steady-state NORMAL VIDEO_GUI late-T admission decision at PresentRender.
  // facts: opportunity, source epoch/sequence/timeline, ticket authority/value (zero when the
  // canonical NORMAL path is ticketless), exact-T/geometry/runtime/source/coordinator/GUI and
  // target-capacity predicate mask, blocker result, runtime owner/generation, active PTA target
  // generation. This is diagnostic only; native presentation still uses the existing presenter.
  NORMAL_VIDEO_GUI_LATE_T_CONTINUATION = 249,
};

enum class FlightNormalVideoGuiContinuationResult : uint16_t
{
  ADMITTED = 0,
  STEADY_STATE_RUNTIME_UNAVAILABLE = 1,
  CURRENT_UNAVAILABLE = 2,
  EXACT_T_UNAVAILABLE = 3,
  TICKET_REVOKED = 4,
  GEOMETRY_INVALID = 5,
  PRESENTED_SOURCE_MISMATCH = 6,
  FIRST_CANDIDATE = 7,
  COORDINATOR_NOT_COMPLETE = 8,
  GUI_CONTENT_UNAVAILABLE = 9,
  COMPOSITION_TARGET_UNAVAILABLE = 10,
  OUTPUT_TARGET_UNAVAILABLE = 11,
  CURRENT_CHANGED_BEFORE_ADMISSION = 12,
  RUNTIME_REPLACED = 13,
};

enum class FlightVideoFrameResolutionReason : uint16_t
{
  RESOLVED = 0,
  PRESENTATION_INVALID = 1,
  RETAINED_WORK_NOT_ELIGIBLE = 2,
  GEOMETRY_PUBLICATION_ABSENT = 3,
  GEOMETRY_PUBLICATION_INVALID = 4,
  PUBLICATION_FRAME_IDENTITY_MISMATCH = 5,
  RENDERER_EXECUTION_GENERATION_ABSENT = 6,
  COMPOSITION_GRAPH_ABSENT = 7,
  EXACT_COMPLETED_VIDEO_TARGET_ABSENT = 8,
  EXACT_COMPLETED_VIDEO_TARGET_INVALID = 9,
  RUNTIME_TARGET_IDENTITY_INVALID = 10,
  RUNTIME_TARGET_GENERATION_ABSENT = 11,
  RENDER_MANAGER_WORK_TICKET_REVOKED = 12,
  CANONICAL_GEOMETRY_OR_PLACEMENT_REJECTED = 13,
};

// One event per steady-state PresentRender owner opportunity. The event observes the existing
// producer reconciliation gate/result; it never polls completion or changes eligibility.
// result is FlightCurrentTReconcileReason. facts[0..2] are the
// RenderManager CURRENT source, [3..4] its exact ticket authority/value, [5..7] the producer's
// pending-ticket source, [8..9] its ticket authority/value, [10] the production result's pending
// count (zero when not called) in bits 8+, with the production result enum in bits 0..7 (0xff
// when not called), and [11] flags: attempted, active producer transaction before/after,
// pending graph submission before/after, exact completed T before/after, RenderManager ticket
// validated, producer ticket exactly matched, CURRENT still exact after the call, matching
// prepared candidate existed before, and reconciledCurrentT (bits 0..11 respectively).
enum class FlightCurrentTReconcileReason : uint16_t
{
  NO_CURRENT_SOURCE = 1,
  NO_CURRENT_TICKET = 2,
  NO_PENDING_PRODUCER_TICKET = 3,
  PRODUCER_TICKET_MISMATCH = 4,
  RENDER_MANAGER_TICKET_INVALID = 5,
  EXACT_T_ALREADY_AVAILABLE = 6,
  RECONCILE_PENDING = 7,
  RECONCILE_CONTAINED = 8,
  RECONCILE_STALE_CONTEXT = 9,
  RECONCILE_STALE_IDENTITY = 10,
  RECONCILE_INVALID_RESULT = 11,
  CURRENT_CHANGED_DURING_RECONCILE = 12,
  SUCCESS_EXACT_T_AVAILABLE = 13,
  SUCCESS_EXACT_T_UNAVAILABLE = 14,
  RECONCILE_GRAPH_OPERATION_BUSY = 15,
};

// PQ_PRESENT_READINESS is emitted for every steady-state presenter readiness evaluation while
// recording is enabled; unlike the human-readable summary, it is not state-change deduplicated.
// result is the exact first blocker already selected by the production readiness predicate:
// 1 READY, 2 OUTPUT_GRAPH_MISSING, 3 PRESENTATION_GRAPH_MISSING,
// 4 PRESENTATION_GRAPH_NOT_READY, 5 COMPLETED_OUTPUT_NOT_READY,
// 6 EXPECTED_VIDEO_OUTPUT_NOT_CURRENT, 7 CANDIDATE_OWNER_MISMATCH,
// 8 RUNTIME_GENERATION_MISMATCH, 9 EXECUTION_CONTEXT_MISMATCH,
// 10 TARGET_GENERATION_MISMATCH, 11 PRESENTATION_TARGET_INVALID, 12 UNKNOWN.
// facts[0..2] are completed-output source; [3..4] output ticket authority/value; [5..7] exact
// RenderManager CURRENT source; [8..9] its exact ticket authority/value; [10..11] runtime owner/
// generation. Missing output/current/ticket identities are zero. This is observation only and
// does not invoke or reproduce eligibility checks.
// PQ_FRAME_CALLBACK_PACING records the existing PrepareRuntimeFramePresentation(false,true)
// duration between the first and second steady-state readiness checks. facts[0..2] are CURRENT
// source; [3..4] its ticket authority/value; [5..6] runtime owner/generation; [7] call duration
// in ns; [8..9] the wait-for-callback/request-feedback arguments. It records the call duration,
// but does not add a wait or change the pacing decision.

// GUI lifetime events use FlightComponent::RUNTIME / STATE. Reasons 250..256 are bounded
// ownership censuses/qualification snapshots. Reason 260 is every pool lifecycle attempt/result
// (value low byte=operation, next byte=VulkanGuiTargetPoolStatus; never deduplicated). Facts:
// owner, runtime generation, pool generation, slot, slot generation, target generation, lease
// identity, content generation, packed previous/requested/resulting states, packed consumer
// before/after, packed current-slot before/after, packed ready/content-valid before/after. Reasons:
// 250 pool summary,
// 251 nonterminal pool slot, 252 exact consumer lease, 253 resolver summary, 254 pending resolver
// entry, 255 retained-content qualification, 256 slot target readiness/context, 257 exact GUI and
// pixel-probe completion dependencies for each outstanding slot. Slot facts: owner, runtime generation, PTA target
// generation, pool generation, slot, slot generation, target generation, content generation,
// content-valid, current-slot, reader count, image generation. Lease facts: owner/runtime/PTA,
// pool/slot/slot generation, lease ID, completion value, pending, completion-recorded, current,
// layout. Resolver-entry facts: owner/runtime/PTA, source key/access ordinal, retired,
// upload-state, upload-command-pending, completed resource, binding, context generation. The
// retained-qualification event carries evaluated/pass masks followed by exact pool/slot/content/
// Lease/count identities; qualification bits 0..1 are resolver-clear/frame-ready, bits 2..3 are
// bridge lease exists/valid, and bits 4..15 are pool lease validity, current slot, content/target,
// single reader, no pending completion, consumer-owned state, ready target, image, context, layout,
// working-target contract and exactly-one-owned-slot predicates. Reason 261 records each consumer
// operation with exact lease/token and present/pending/recorded before/after. Reason 262 records
// resolver lifecycle (value low byte=operation, next byte=upload/publication result); facts include
// exact source key and pending Vulkan command-recording instance for joining completion evidence.
enum class FlightGuiOwnershipReason : uint16_t
{
  POOL_SUMMARY = 250,
  POOL_SLOT = 251,
  CONSUMER_LEASE = 252,
  RESOLVER_SUMMARY = 253,
  RESOLVER_ENTRY = 254,
  RETAINED_QUALIFICATION = 255,
  SLOT_TARGET = 256,
  SLOT_DEPENDENCY = 257,
  SLOT_LIFECYCLE = 260,
  CONSUMER_LIFECYCLE = 261,
  RESOLVER_LIFECYCLE = 262,
  //! Each pending-draw binding admission attempt; value is its exact result enum.
  PENDING_BINDING_ADMISSION = 263,
  //! Completed image cache: owner, runtime, context, source, image, bytes, used, budget.
  RESIDENT_IMAGE = 264,
};
// Lifecycle-event facts use a single monotonic recorder timestamp. SLOT_LIFECYCLE packs the
// operation in value[7:0] and VulkanGuiTargetPoolStatus in value[15:8]; slot/read state and
// count fields contain before/after pairs. CONSUMER_LIFECYCLE records exact lease and completion
// token plus present/pending/recorded before/after. RESOLVER_LIFECYCLE packs operation in
// value[7:0] and upload/publication result in value[15:8]; facts include source identity and the
// exact Vulkan command recording instance while upload work is pending. PENDING_BINDING_ADMISSION
// records each pending-draw binding result: facts are owner/runtime/context/source, packed resolver
// and upload state, command recording, upload/image generation, semaphore/timeline, packed queue,
// and packed descriptor capacity/outstanding/native VkResult. These are transition/attempt
// records, not state-change-deduplicated snapshots.
enum class FlightGuiOwnershipOperation : uint16_t
{
  GUI_TARGET_ACQUIRE = 1,
  GUI_TARGET_MARK_PENDING = 2,
  GUI_TARGET_CANCEL = 3,
  GUI_TARGET_COMPLETE = 4,
  GUI_CONTENT_LEASE_ACQUIRE = 5,
  GUI_CONTENT_LEASE_RELEASE = 6,
  GUI_READ_RECORD = 7,
  GUI_READ_PENDING = 8,
  GUI_READ_COMPLETE = 9,
  GUI_SLOT_CONTAIN = 10,
  GUI_RESOLVER_TRANSITION = 11,
  GUI_READ_RECONCILE_PENDING = 12,
  GUI_TARGET_RECONCILE_PENDING = 13,
};
enum class FlightGuiResolverOperation : uint16_t
{
  ENTRY_CREATED = 1,
  RETIRED_UPLOAD_REMOVED = 2,
  PUBLICATION_READY = 3,
  PUBLICATION_FAILED = 4,
  UPLOAD_MISSING = 5,
  RETIRED_UPLOAD_COMPLETED = 6,
  INVALID_COMPLETED_RESOURCE = 7,
  UPLOAD_TO_PUBLICATION_PENDING = 8,
  PUBLICATION_FAILED_AFTER_UPLOAD = 9,
  UPLOAD_CONTAINED = 10,
  UPLOAD_FAILED = 11,
  SOURCE_RETIRED = 12,
  RETIRED_ENTRY_REMOVED = 13,
  EVICTION_FAILED = 14,
  READY_ENTRY_EVICTED = 15,
  PUBLICATION_DEFERRED = 16,
  UPLOAD_RECONCILE_PENDING = 17,
};

// PRESENT_RENDER_CONTINUATION facts[5] is the passed-predicate mask and facts[6] is
// its complement over bits 0..26; facts[7] is a mask of short-circuit predicates not evaluated
// at this decision. Bits, in order: producer reconciliation yielded exact
// current T; not first-candidate lane; runtime selected; controller ACTIVE; controller
// executing; no activation phase; no staged successor; no PQ surface transition; no pending
// FPA; first promotion consumed; active PTA target exists; target lifecycle ACTIVE; no PTA
// preparing target; committed runtime is current execution runtime; selected runtime ACTIVE;
// VIDEO_ONLY; video expected; committed-target generation matches; committed-target identity
// matches; RenderManager current; ticket present; RenderManager validates ticket; presented
// identity exists; presented identity matches current; selected runtime is committed owner;
// RenderManager exists; selected target matches the captured ACTIVE target. facts[0..4] are source
// and ticket identity; facts[8..11] are runtime owner/generation, producer-reconciliation-attempted,
// and a bitfield (bit 0 exact current T reconciled, bit 1 steady-state eligible before publication,
// bit 2 continuation invoked).
//
// RUNTIME_PROGRESS_CALL is emitted at each source-correlated function exit as one joined
// entry/exit observation; repeated equal observations remain separate owner opportunities.
// facts[0..4] are source/ticket; [5..6] owner/runtime generation; [7] call mode in low 16 bits
// and call origin in the next 8 bits; [8..9]
// coordinator entry/exit states (+1, zero means unavailable); [10] bitfield: bit 0 entry
// coordinator pending at entry, 1 coordinator pending at reconcile decision/reconcile attempted,
// 2 reached COMPLETE, 3 reached COMPOSITION_COMPLETE, 4 VIDEO_UNAVAILABLE from reconcile,
// 5 PQ admission queried, 6 capacity admitted, 7 publication occupied, 8 output lease held,
// 9 completed output held, 10 same-call Start's non-mutating prerequisites appear ready (not a
// promise that lease acquisition will succeed), 11 Start attempted, 12 VIDEO_UNAVAILABLE from
// Start, 13 PQ handoff attempted, 14..16 PQ admission blocker enum, 17..20/21..24 composition
// executor entry/exit state, 25..28/29..32 GUI executor entry/exit state, 33..36/37..40 PQ
// executor entry/exit state, 41..48 last composition decision, 49..55 reconcile result (+1),
// 57..60 Start result (+1). facts[11] is the last coordinator/PQ result (+1).

// Stable diagnostic stage identifiers for the synchronous Vulkan Video producer path.
// These are observations only; they grant no execution or completion authority.
enum class FlightVideoStage : uint16_t
{
  RENDERER_LOGGING_TOTAL = 100,
  RENDERER_PENDING_RECONCILE = 1,
  RENDERER_GRAPH_SUBMIT = 2,
  GRAPH_ADMISSION = 3,
  PRODUCER_SLOT_STAGE = 4,
  IMPORT_ADMISSION = 5,
  DECODED_FRAME_IMPORT = 6,
  IMPORTED_RESOURCE_ATTACH = 7,
  TARGET_RECLAIM_AND_RESERVE = 8,
  TARGET_REALIZE = 9,
  TIMELINE_SEMAPHORE_CREATE = 10,
  LIBPLACEBO_RENDERER_CREATE = 11,
  EXECUTOR_PRIMARY = 12,
  EXECUTOR_SOURCE_TARGET_PARAMS = 13,
  EXECUTOR_BACKEND_LEASE = 14,
  EXECUTOR_WORK_COMPLETION_RESERVATION = 15,
  RENDER_MUTEX_WAIT = 16,
  RENDER_PEAK_STATE_PREPARE = 17,
  LIBPLACEBO_EXECUTION_PREPARE = 18,
  PL_RENDER_IMAGE = 19,
  LIBPLACEBO_EXECUTION_FINALIZE = 20,
  PL_GPU_FLUSH = 21,
  TARGET_HOLD_AFTER_FLUSH = 22,
  TARGET_RECONCILE_AND_RECLAIM = 23,
  PQ_GRAPH_EXECUTE = 24,
  PQ_EXECUTOR_EXECUTE = 25,
  PQ_COMMAND_RECORD = 26,
  PQ_VULKAN_QUEUE_SUBMIT = 27,
  PRODUCER_EXECUTE_PRODUCTION = 28,
  LIBPLACEBO_RENDERER_DESTROY = 29,
  TIMELINE_SEMAPHORE_DESTROY = 30,
  LIBPLACEBO_SIGNAL_BOUND = 31,
  PRODUCER_COMPLETION_POLL = 32,
  PRODUCER_TARGET_RECLAIM = 33,
  GRAPH_COMPLETION_RECONCILE = 34,
  LIBPLACEBO_WORK_SIGNAL_BINDING = 35,
  LIBPLACEBO_RENDERER_REUSE = 36,
  GRAPH_PENDING_RENDER_DEFER = 37,
  VULKAN_QUEUE_LOCK_ATTEMPT = 90,
  VULKAN_QUEUE_LOCK_ACQUIRED = 91,
  VULKAN_QUEUE_LOCK_RELEASED = 92,
  VULKAN_QUEUE_MUTEX_WAIT_BEGIN = 93,
  VULKAN_QUEUE_MUTEX_WAIT_END = 94,
};

// Sparse exact-operation and contributor witnesses for VIDEO_QUALIFICATION captures.
// Facts are owned by the already-authorised renderer execution; these records grant no policy
// or resource authority.
enum class FlightVideoQualificationReason : uint16_t
{
  AUTHORIZED_OPERATION = 500,
  // facts[0..2] exact frame identity; facts[3] kind (1 primary, 2 enhancement, 3 source-bound
  // Dolby Vision RPU metadata); remaining facts carry contributor or RPU status/role/size and
  // the ticket/renderer/runtime identities available at the producer boundary.
  CONTRIBUTOR = 501,
  SIGNAL_ENVELOPE = 502,
  // One policy decision per exact source picture. facts[0..2] source identity; [3..5] renderer,
  // display and settings generations; [6] source class; [7] packed raw/effective inputs
  // (hdr-output preference, display HDR enabled, tone-map method, SDR request, processor allowed,
  // CanToneMap evaluated/value); [8] packed disposition/execution/fallback; [9] policy reason;
  // [10] selected output encoding; [11] selected processing tone-map operation.
  POLICY_DECISION = 503,
};

// Sparse first-failure attribution for Vulkan/libplacebo INVALID_REQUEST results. These
// records use FlightComponent::VIDEO_RENDERER and are retained by OWNER_PROGRESS.
enum class FlightVideoInvalidRequestBoundary : uint16_t
{
  PRODUCER_INITIAL_GUARD = 1,
  PRODUCER_IMPORTED_LAYOUT = 2,
  SOURCE_FRAME_DESCRIPTION = 3,
  EXECUTOR_SOURCE_FRAME = 4,
  EXECUTOR_TARGET_FRAME = 5,
  EXECUTOR_RENDER_PARAMS = 6,
  EXECUTOR_RESOURCE_BORROW = 7,
  EXECUTOR_WORK_RESERVATION = 8,
};

// Reason codes for the owner-thread queued VIDEO_GUI preparation bridge.
// These are observations only and deliberately do not imply readiness or authority.
enum class FlightQueuedPreparationReason : uint16_t
{
  NONE = 0,
  NO_PRODUCER_CANDIDATE = 210,
  SNAPSHOT_UNAVAILABLE = 211,
  T_COMPLETION_PENDING = 212,
  CURRENT_SELECTION_UNAVAILABLE = 213,
  SOURCE_ALREADY_CURRENT = 214,
  SOURCE_SELECTION_ADVANCED = 215,
  PREPARATION_ALREADY_OWNED = 216,
  COMPOSITION_RESOURCE_OCCUPIED = 217,
  AUTHORITY_INVALIDATED = 218,
  PREPARATION_READ_UNAVAILABLE = 219,
  GEOMETRY_OR_TARGET_UNAVAILABLE = 220,
  COMPOSITION_SUBMITTED = 221,
  COMPOSITION_COMPLETED = 222,
  PREPARED_RESULT_ADOPTED = 223,
  COMPOSITION_FAILED = 224,
  PRODUCER_COMPLETION_CONTAINED = 225,
  GUI_CONTENT_UNAVAILABLE = 226,
  GRAPH_OPERATION_BUSY = 227,
};

// Producer isolated-target ownership observations. These records describe the existing pool
// entries and target reader records; they do not reserve, release, or otherwise mutate them.
// A capacity snapshot is a linked summary (reason 40), one row per pool entry (41), followed by
// one row per exact outstanding reader (42). facts are documented at the emitting call sites.
enum class FlightProducerTargetReason : uint16_t
{
  CAPACITY_SNAPSHOT = 40,
  CAPACITY_ENTRY = 41,
  CAPACITY_READER = 42,
  RESERVATION = 43,
  COMMIT = 44,
  RELEASE_REQUEST = 45,
  CANCEL = 46,
  RECLAIM_FREE = 47,
  RESERVATION_RESULT = 48,
  STABLE_PROMOTION = 49,
  PRESENTATION_USE = 50,
};

// Facts for VIDEO_PRODUCER events: source epoch/sequence/timeline, ticket
// authority/value, renderer slot index/generation, renderer execution generation,
// runtime generation, graphics execution-context generation, target generation,
// and work generation (in that order). NO_PRODUCER_CANDIDATE (reason 210) is the
// deliberate exception: source/ticket/slot/renderer/work fields are zero because no candidate
// exists; runtime generation, execution-context generation, target generation and runtime owner
// occupy facts 8-11.
struct FlightVideoWorkIdentity
{
  uint64_t sourceEpoch{};
  uint64_t sourceSequence{};
  uint64_t timelineGeneration{};
  uint64_t ticketAuthorityGeneration{};
  uint64_t ticketValue{};
  uint64_t slotIndex{};
  uint64_t slotGeneration{};
  uint64_t rendererExecutionGeneration{};
  uint64_t runtimeGeneration{};
  uint64_t executionContextGeneration{};
  uint64_t targetGeneration{};
  uint64_t workGeneration{};

  [[nodiscard]] std::array<uint64_t, 12> Facts() const noexcept
  {
    return {sourceEpoch,        sourceSequence,
            timelineGeneration, ticketAuthorityGeneration,
            ticketValue,        slotIndex,
            slotGeneration,     rendererExecutionGeneration,
            runtimeGeneration,  executionContextGeneration,
            targetGeneration,   workGeneration};
  }
};

// The exact bounded-index/loss accounting used by the recorder, exposed as a tiny value
// contract so its overflow and event identity guarantees can be tested without enabling I/O.
class FlightRecorderBudget
{
public:
  void Configure(uint64_t capacity) noexcept
  {
    m_capacity = capacity;
    m_next.store(0, std::memory_order_relaxed);
    m_dropped.store(0, std::memory_order_relaxed);
  }
  [[nodiscard]] uint64_t Next() noexcept { return m_next.fetch_add(1, std::memory_order_relaxed); }
  [[nodiscard]] static bool SlotFor(uint64_t sequence, uint64_t capacity, uint64_t& slot) noexcept
  {
    if (capacity == 0)
      return false;
    const uint64_t head = std::max<uint64_t>(1, capacity / 2);
    if (sequence < head)
    {
      slot = sequence;
      return true;
    }
    const uint64_t tail = capacity - head;
    if (tail == 0)
      return false;
    slot = head + (sequence - head) % tail;
    return true;
  }
  [[nodiscard]] bool Reserve(uint64_t& index) noexcept
  {
    index = Next();
    if (index < m_capacity)
      return true;
    m_dropped.fetch_add(1, std::memory_order_relaxed);
    return false;
  }
  [[nodiscard]] uint64_t Reserved() const noexcept
  {
    return m_next.load(std::memory_order_acquire);
  }
  [[nodiscard]] uint64_t Dropped() const noexcept
  {
    return m_dropped.load(std::memory_order_relaxed);
  }

private:
  uint64_t m_capacity{};
  std::atomic<uint64_t> m_next{0};
  std::atomic<uint64_t> m_dropped{0};
};

// Diagnostic-only state-change suppression. The key describes an observation already made
// authoritative elsewhere; this cache grants no playback or resource authority.
class FlightRecorderTransitionDeduplicator
{
public:
  static constexpr std::size_t SLOT_COUNT = 32;
  using Key = std::array<uint64_t, 16>;

  [[nodiscard]] bool ShouldRecord(std::size_t slot, const Key& key) noexcept
  {
    if (slot >= m_keys.size() || (m_keys[slot] && *m_keys[slot] == key))
      return false;
    m_keys[slot] = key;
    return true;
  }

  void Reset(std::size_t slot) noexcept
  {
    if (slot < m_keys.size())
      m_keys[slot].reset();
  }

  void ResetAll() noexcept
  {
    for (auto& key : m_keys)
      key.reset();
  }

private:
  std::array<std::optional<Key>, SLOT_COUNT> m_keys;
};

// Fixed-capacity state-change suppression for observations interleaved across independent
// runtime owners. Eviction can only cause an extra diagnostic record; it cannot suppress a
// changed owner state. This is diagnostic-only and carries no playback or resource authority.
class FlightRecorderOwnerTransitionDeduplicator
{
public:
  static constexpr std::size_t OWNER_COUNT = 16;
  using Key = std::array<uint64_t, 16>;

  [[nodiscard]] bool ShouldRecord(uint64_t owner, const Key& key) noexcept
  {
    Entry* available{};
    Entry* leastRecentlyUsed{};
    for (auto& entry : m_entries)
    {
      if (entry.occupied && entry.owner == owner)
      {
        if (entry.key == key)
        {
          entry.age = ++m_clock;
          return false;
        }
        entry.key = key;
        entry.age = ++m_clock;
        return true;
      }
      if (!entry.occupied && !available)
        available = &entry;
      if (entry.occupied && (!leastRecentlyUsed || entry.age < leastRecentlyUsed->age))
        leastRecentlyUsed = &entry;
    }

    Entry* entry = available ? available : leastRecentlyUsed;
    if (!entry)
      return true;
    *entry = Entry{owner, key, ++m_clock, true};
    return true;
  }

  void ResetAll() noexcept
  {
    m_entries = {};
    m_clock = 0;
  }

private:
  struct Entry
  {
    uint64_t owner{};
    Key key{};
    uint64_t age{};
    bool occupied{};
  };

  std::array<Entry, OWNER_COUNT> m_entries{};
  uint64_t m_clock{};
};

// OWNER_PROGRESS may suppress repeated selection snapshots for one unchanged exact PQ output.
// The key excludes only the per-opportunity feedback ID; output/source/completion identities
// remain in the key. All other recorder profiles preserve every event.
[[nodiscard]] bool FlightRecorderProfileAllowsTransition(
    FlightRecorderProfile profile,
    FlightComponent component,
    FlightEvent event,
    uint16_t reason,
    const std::array<uint64_t, 12>& facts,
    FlightRecorderTransitionDeduplicator& deduplicator,
    std::size_t deduplicationSlot) noexcept;

void RecordFlightEventDeduplicated(FlightRecorderTransitionDeduplicator& deduplicator,
                                   std::size_t deduplicationSlot,
                                   FlightComponent component,
                                   FlightEvent event,
                                   uint16_t result,
                                   uint16_t reason,
                                   const std::array<uint64_t, 12>& facts = {}) noexcept;

// Fixed numeric fact tuple, interpreted at each call site and documented alongside its source.
void RecordFlightEvent(FlightComponent component,
                       FlightEvent event,
                       uint16_t result,
                       uint16_t reason,
                       const std::array<uint64_t, 12>& facts = {}) noexcept;

class FlightVideoSpan
{
public:
  FlightVideoSpan(FlightVideoStage stage, FlightVideoWorkIdentity identity) noexcept;
  FlightVideoSpan(FlightVideoStage stage, std::optional<FlightVideoWorkIdentity> identity) noexcept;
  ~FlightVideoSpan();
  FlightVideoSpan(const FlightVideoSpan&) = delete;
  FlightVideoSpan& operator=(const FlightVideoSpan&) = delete;

  void SetResult(uint16_t result) noexcept { m_result = result; }
  void Finish() noexcept;
  void SetRendererSlot(uint64_t index, uint64_t generation) noexcept
  {
    m_identity.slotIndex = index;
    m_identity.slotGeneration = generation;
  }
  void SetTargetGeneration(uint64_t value) noexcept { m_identity.targetGeneration = value; }
  void SetWorkGeneration(uint64_t value) noexcept { m_identity.workGeneration = value; }

private:
  FlightVideoStage m_stage;
  FlightVideoWorkIdentity m_identity;
  uint16_t m_result{};
  bool m_active{};
};

class FlightVideoTraceScope
{
public:
  explicit FlightVideoTraceScope(FlightVideoWorkIdentity identity) noexcept;
  ~FlightVideoTraceScope();
  FlightVideoTraceScope(const FlightVideoTraceScope&) = delete;
  FlightVideoTraceScope& operator=(const FlightVideoTraceScope&) = delete;

private:
  friend void RecordFlightVideoLogDuration(uint64_t durationNs) noexcept;
  friend std::optional<FlightVideoWorkIdentity> CurrentFlightVideoWorkIdentity() noexcept;
  FlightVideoWorkIdentity m_identity;
  FlightVideoTraceScope* m_previous{};
  uint64_t m_logDurationNs{};
  uint32_t m_logCount{};
  bool m_active{};
};

[[nodiscard]] bool HasFlightVideoTraceScope() noexcept;
[[nodiscard]] std::optional<FlightVideoWorkIdentity> CurrentFlightVideoWorkIdentity() noexcept;
void RecordFlightVideoLogDuration(uint64_t durationNs) noexcept;
[[nodiscard]] uint64_t FlightRecorderMonotonicNowNs() noexcept;
//! Clock identifier used by FlightRecorderMonotonicNowNs(), or zero when not comparable.
[[nodiscard]] uint64_t FlightRecorderMonotonicClockId() noexcept;
[[nodiscard]] uint64_t NextFlightDiagnosticIdentity() noexcept;
[[nodiscard]] uint64_t CurrentFlightApplicationIteration() noexcept;
[[nodiscard]] uint64_t CurrentFlightDiagnosticOpportunityIdentity() noexcept;

class FlightDiagnosticOpportunityScope
{
public:
  explicit FlightDiagnosticOpportunityScope(uint64_t identity) noexcept;
  ~FlightDiagnosticOpportunityScope();
  FlightDiagnosticOpportunityScope(const FlightDiagnosticOpportunityScope&) = delete;
  FlightDiagnosticOpportunityScope& operator=(const FlightDiagnosticOpportunityScope&) = delete;

private:
  uint64_t m_previous{};
};
[[nodiscard]] uint64_t CurrentFlightInputIdentity() noexcept;
[[nodiscard]] uint64_t CurrentFlightKeyRepeatOrdinal() noexcept;
[[nodiscard]] uint64_t CurrentFlightGuiNavigationMutationIdentity() noexcept;
struct FlightGuiNavigationProvenance
{
  uint64_t mutationIdentity{};
  uint64_t inputIdentity{};
  uint64_t applicationIteration{};
  uint64_t coalescedFromMutationIdentity{};
  uint64_t coalescedMutationCount{};
  // The latest materialized navigation watermark is retained for subsequent animation frames.
  // The fields above remain the pending mutation mailbox and are cleared after materialization.
  uint64_t navigationEventWatermark{};
  uint64_t watermarkInputIdentity{};
  uint64_t watermarkApplicationIteration{};
};
//! Cross-owner diagnostic mailbox. This is observation only and never drives GUI state.
[[nodiscard]] FlightGuiNavigationProvenance CurrentFlightGuiNavigationProvenance() noexcept;
void SetCurrentFlightGuiNavigationMutationIdentity(uint64_t identity,
                                                   uint64_t inputIdentity = 0,
                                                   uint64_t applicationIteration = 0) noexcept;
[[nodiscard]] uint64_t RecordFlightGuiNavigationFocusMutation(
    uint64_t inputIdentity,
    uint64_t applicationIteration,
    uint64_t repeatOrdinal,
    uint64_t actionIdentity,
    int64_t windowId,
    int64_t focusBefore,
    int64_t focusAfter,
    bool handled) noexcept;
[[nodiscard]] uint64_t CurrentFlightGuiNavigationInputIdentity() noexcept;
[[nodiscard]] uint64_t CurrentFlightGuiNavigationApplicationIteration() noexcept;
void ClearCurrentFlightGuiNavigationProvenance() noexcept;
void ClearCurrentFlightGuiNavigationProvenanceIfMatches(uint64_t mutationIdentity) noexcept;
[[nodiscard]] bool ShouldRecordFlightGuiNavigationSample(
    FlightGuiNavigationTraceStage stage, uint64_t navigationEventWatermark) noexcept;
[[nodiscard]] bool ShouldRecordFlightGuiNavigationSnapshotSample(
    FlightGuiNavigationTraceStage stage,
    const FlightGuiNavigationSnapshotIdentity& identity) noexcept;
[[nodiscard]] FlightGuiNavigationSnapshotSelection SelectFlightGuiNavigationSnapshot(
    const FlightGuiNavigationSnapshotIdentity& identity,
    FlightGuiNavigationSnapshotIdentity* previous = nullptr) noexcept;
[[nodiscard]] bool IsSelectedFlightGuiNavigationSnapshot(
    const FlightGuiNavigationSnapshotIdentity& identity) noexcept;
void MarkFlightGuiNavigationOutputSubmitted(
    const FlightGuiNavigationSnapshotIdentity& identity) noexcept;
void MarkFlightGuiNavigationWsiSubmitted(
    const FlightGuiNavigationSnapshotIdentity& identity) noexcept;
[[nodiscard]] std::pair<bool, bool> FlightGuiNavigationSubmissionObservations(
    const FlightGuiNavigationSnapshotIdentity& identity) noexcept;

class FlightKeyRepeatOrdinalScope
{
public:
  explicit FlightKeyRepeatOrdinalScope(uint64_t ordinal) noexcept;
  ~FlightKeyRepeatOrdinalScope();
  FlightKeyRepeatOrdinalScope(const FlightKeyRepeatOrdinalScope&) = delete;
  FlightKeyRepeatOrdinalScope& operator=(const FlightKeyRepeatOrdinalScope&) = delete;

private:
  uint64_t m_previous{};
};

class FlightApplicationIterationScope
{
public:
  explicit FlightApplicationIterationScope(uint64_t identity) noexcept;
  ~FlightApplicationIterationScope();
  FlightApplicationIterationScope(const FlightApplicationIterationScope&) = delete;
  FlightApplicationIterationScope& operator=(const FlightApplicationIterationScope&) = delete;

private:
  uint64_t m_previous{};
};

class FlightInputEventScope
{
public:
  explicit FlightInputEventScope(uint64_t identity, uint64_t repeatOrdinal = 0) noexcept;
  ~FlightInputEventScope();
  FlightInputEventScope(const FlightInputEventScope&) = delete;
  FlightInputEventScope& operator=(const FlightInputEventScope&) = delete;

private:
  uint64_t m_previous{};
  uint64_t m_previousRepeatOrdinal{};
};

// Span facts reserve [0] for operation identity, [1] for the application-loop correlation,
// [2..10] for call-site facts and [11] for duration on SPAN_END.
class FlightDiagnosticSpan
{
public:
  FlightDiagnosticSpan(FlightGuiPathReason reason,
                       const std::array<uint64_t, 9>& facts = {}) noexcept;
  ~FlightDiagnosticSpan();
  FlightDiagnosticSpan(const FlightDiagnosticSpan&) = delete;
  FlightDiagnosticSpan& operator=(const FlightDiagnosticSpan&) = delete;
  void SetResult(uint16_t result) noexcept { m_result = result; }
  [[nodiscard]] uint64_t Identity() const noexcept { return m_facts[0]; }
  void SetFact(std::size_t index, uint64_t value) noexcept
  {
    if (index < 9)
      m_facts[index + 2] = value;
  }

private:
  FlightGuiPathReason m_reason;
  std::array<uint64_t, 12> m_facts{};
  uint64_t m_startNs{};
  uint16_t m_result{};
  bool m_active{};
};
} // namespace KODI::UTILS
