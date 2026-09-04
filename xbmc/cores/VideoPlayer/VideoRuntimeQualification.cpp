#include "VideoRuntimeQualification.h"

#include "utils/log.h"

#include <sstream>

namespace KODI::VIDEO
{
namespace
{
constexpr unsigned int Rank(VideoRuntimeQualificationStage stage)
{
  return static_cast<unsigned int>(stage);
}

std::string Safe(std::string value)
{
  for (char& c : value)
    if (c == ' ' || c == '\t' || c == '\n' || c == '=' || c == ';')
      c = '_';
  return value.empty() ? "UNKNOWN" : value;
}

std::string EvidenceValue(const std::string& value,
                          VideoRuntimeEvidenceAvailability availability)
{
  if (availability == VideoRuntimeEvidenceAvailability::AVAILABLE)
    return Safe(value);
  switch (availability)
  {
    case VideoRuntimeEvidenceAvailability::NOT_OBSERVED: return "NOT_OBSERVED";
    case VideoRuntimeEvidenceAvailability::NOT_APPLICABLE: return "NOT_APPLICABLE";
    case VideoRuntimeEvidenceAvailability::NOT_OBSERVABLE: return "NOT_OBSERVABLE";
    case VideoRuntimeEvidenceAvailability::AUTHORITY_UNAVAILABLE:
      return "AUTHORITY_UNAVAILABLE";
    case VideoRuntimeEvidenceAvailability::AUTHORITY_STALE: return "AUTHORITY_STALE";
    case VideoRuntimeEvidenceAvailability::AVAILABLE: break;
  }
  return "NOT_OBSERVED";
}

bool SamePresentation(const VideoRuntimeQualificationRecord& left,
                      const VideoRuntimeQualificationRecord& right)
{
  return left.presentation.identity.epoch == right.presentation.identity.epoch &&
         left.presentation.identity.sequence == right.presentation.identity.sequence &&
         left.presentation.identity.timelineGeneration ==
             right.presentation.identity.timelineGeneration &&
         left.presentation.handle == right.presentation.handle &&
         left.presentation.rendererCapabilities.rendererExecutionGeneration ==
             right.presentation.rendererCapabilities.rendererExecutionGeneration &&
         left.evidence.sessionId == right.evidence.sessionId;
}

const char* ImportedKindName(VideoImportedRepresentationKind kind)
{
  switch (kind)
  {
    case VideoImportedRepresentationKind::SOFTWARE:
      return "SOFTWARE";
    case VideoImportedRepresentationKind::VAAPI:
      return "VAAPI";
    case VideoImportedRepresentationKind::EXTERNAL_IMAGE:
      return "EXTERNAL_IMAGE";
    default:
      return "UNKNOWN";
  }
}

const char* LayoutName(VideoSourceLayoutKind kind)
{
  switch (kind)
  {
    case VideoSourceLayoutKind::SOFTWARE_PLANES:
      return "SOFTWARE_PLANES";
    case VideoSourceLayoutKind::HARDWARE_PLANES:
      return "HARDWARE_PLANES";
    case VideoSourceLayoutKind::PLATFORM_OPAQUE:
      return "PLATFORM_OPAQUE";
    default:
      return "UNKNOWN";
  }
}

VideoRuntimeQualificationStage StageFor(const VideoPresentationInfo& info,
                                        const VideoRuntimeQualificationEvidence& evidence)
{
  if (!info.IsCurrent())
    return VideoRuntimeQualificationStage::UNOBSERVED;

  auto stage = evidence.decoderCapable ? VideoRuntimeQualificationStage::DECODER_CAPABLE
                                       : VideoRuntimeQualificationStage::UNOBSERVED;
  if (info.source.IsQualifiedForTransport())
    stage = VideoRuntimeQualificationStage::DECODED;

  if (info.importedRepresentation && info.importedRepresentation->IsStructurallyValid() &&
      info.importedRepresentation->identity.epoch == info.identity.epoch &&
      info.importedRepresentation->identity.sequence == info.identity.sequence &&
      info.importedRepresentation->identity.timelineGeneration == info.identity.timelineGeneration &&
      info.importedRepresentation->handle == info.handle &&
      info.importedRepresentation->rendererExecutionGeneration ==
          info.rendererCapabilities.rendererExecutionGeneration)
    stage = VideoRuntimeQualificationStage::IMPORTABLE;

  if (Rank(stage) >= Rank(VideoRuntimeQualificationStage::IMPORTABLE) && evidence.renderQualified)
    stage = VideoRuntimeQualificationStage::RENDER_QUALIFIED;
  if (Rank(stage) >= Rank(VideoRuntimeQualificationStage::RENDER_QUALIFIED) &&
      evidence.runtimeQualified && evidence.lifecycleQualified)
    stage = VideoRuntimeQualificationStage::RUNTIME_QUALIFIED;
  if (Rank(stage) >= Rank(VideoRuntimeQualificationStage::RUNTIME_QUALIFIED) &&
      evidence.outputCharacterized)
    stage = VideoRuntimeQualificationStage::OUTPUT_CHARACTERIZED;
  return stage;
}
} // namespace

const char* ToString(VideoRuntimeQualificationStage stage) noexcept
{
  constexpr const char* names[] = {"UNOBSERVED", "DECODER_CAPABLE", "DECODED", "IMPORTABLE",
                                   "RENDER_QUALIFIED", "RUNTIME_QUALIFIED", "OUTPUT_CHARACTERIZED"};
  return names[static_cast<unsigned int>(stage)];
}

const char* ToString(VideoRuntimeQualificationOutcome outcome) noexcept
{
  constexpr const char* names[] = {"PASS", "FAIL", "PARTIAL", "NOT_APPLICABLE", "UNOBSERVED"};
  return names[static_cast<unsigned int>(outcome)];
}

const char* ToString(VideoRuntimeEvidenceAvailability availability) noexcept
{
  switch (availability)
  {
    case VideoRuntimeEvidenceAvailability::AVAILABLE: return "AVAILABLE";
    case VideoRuntimeEvidenceAvailability::NOT_OBSERVED: return "NOT_OBSERVED";
    case VideoRuntimeEvidenceAvailability::NOT_APPLICABLE: return "NOT_APPLICABLE";
    case VideoRuntimeEvidenceAvailability::NOT_OBSERVABLE: return "NOT_OBSERVABLE";
    case VideoRuntimeEvidenceAvailability::AUTHORITY_UNAVAILABLE:
      return "AUTHORITY_UNAVAILABLE";
    case VideoRuntimeEvidenceAvailability::AUTHORITY_STALE: return "AUTHORITY_STALE";
  }
  return "NOT_OBSERVED";
}

std::string VideoRuntimeQualificationRecord::Serialize() const
{
  const auto& id = presentation.identity;
  const auto& handle = presentation.handle;
  std::ostringstream out;
  out << "FS8Q version=1 event=" << Safe(evidence.event) << " session=" << Safe(evidence.sessionId)
      << " sample=" << Safe(evidence.sampleId) << " codec=" << Safe(evidence.codec)
      << " decoder=" << Safe(evidence.decoderRoute) << " stage=" << ToString(stage)
      << " outcome=" << ToString(outcome) << " identity=" << id.epoch << ':' << id.sequence << ':'
      << id.timelineGeneration << " handle=" << handle.index << ':' << handle.generation
      << " renderer_generation=" << presentation.rendererCapabilities.rendererExecutionGeneration
      << " decoded_layout=" << LayoutName(presentation.source.color.layout.kind)
      << " decoded_size=" << presentation.source.color.layout.decodedWidth << 'x'
      << presentation.source.color.layout.decodedHeight
      << " decoded_depth=" << static_cast<unsigned int>(presentation.source.color.layout.sampleDepth)
      << ':' << static_cast<unsigned int>(presentation.source.color.layout.storageDepth)
      << ':' << static_cast<unsigned int>(presentation.source.color.layout.packing.bitShift)
      << " decoded_planes=" << static_cast<unsigned int>(presentation.source.color.layout.planeCount);
  if (presentation.importedRepresentation)
  {
    const auto& imported = presentation.importedRepresentation->representation;
    out << " imported_kind=" << ImportedKindName(imported.kind)
        << " imported_layout=" << LayoutName(imported.sourceLayoutKind)
        << " imported_size=" << imported.decodedWidth << 'x' << imported.decodedHeight
        << " imported_depth=" << static_cast<unsigned int>(imported.sampleDepth) << ':'
        << static_cast<unsigned int>(imported.storageDepth) << ':'
        << static_cast<unsigned int>(imported.bitShift) << " imported_planes=" << imported.planes.size();
    for (const auto& plane : imported.planes)
      out << " plane" << plane.planeIndex << '=' << plane.width << 'x' << plane.height << ':'
          << static_cast<unsigned int>(plane.componentCount);
  }
  out << " processing="
      << EvidenceValue(evidence.processingTarget, evidence.processingTargetAvailability)
      << " egl_depth=" << EvidenceValue(evidence.eglChannelDepth, evidence.eglAvailability)
      << " egl_generation="
      << EvidenceValue(evidence.eglSurfaceGeneration, evidence.eglAvailability)
      << " wayland=" << EvidenceValue(evidence.waylandCommitted, evidence.waylandAvailability)
      << " wayland_generation="
      << EvidenceValue(evidence.waylandGeneration, evidence.waylandAvailability)
      << " physical_depth=UNKNOWN_NOT_OBSERVABLE physical_chroma=UNKNOWN_NOT_OBSERVABLE"
      << " physical_rgb_ycbcr=UNKNOWN_NOT_OBSERVABLE"
      << " dovi_description="
      << EvidenceValue(evidence.dolbyDescription, evidence.dolbyDescriptionAvailability)
      << " bl_resource="
      << EvidenceValue(evidence.dolbyBaseResource, evidence.dolbyBaseResourceAvailability)
      << " el_resource="
      << EvidenceValue(evidence.dolbyEnhancementResource,
                      evidence.dolbyEnhancementResourceAvailability)
      << " dovi_nlq=" << EvidenceValue(evidence.dolbyNlq, evidence.dolbyNlqAvailability)
      << " el_contributor="
      << EvidenceValue(evidence.dolbyEnhancementContributor,
                       evidence.dolbyEnhancementContributorAvailability)
      << " el_imported="
      << EvidenceValue(evidence.dolbyEnhancementImported,
                       evidence.dolbyEnhancementImportedAvailability);
  if (!evidence.failure.empty())
    out << " failure=" << Safe(evidence.failure);
  return out.str();
}

std::optional<VideoRuntimeQualificationRecord> VideoRuntimeQualificationProbe::Observe(
    const VideoPresentationInfo& presentation,
    const VideoRuntimeQualificationEvidence& evidence)
{
  VideoRuntimeQualificationRecord record;
  record.presentation = presentation;
  record.evidence = evidence;
  record.stage = StageFor(presentation, evidence);

  if (record.stage == VideoRuntimeQualificationStage::UNOBSERVED &&
      evidence.outcome == VideoRuntimeQualificationOutcome::UNOBSERVED)
    record.outcome = VideoRuntimeQualificationOutcome::UNOBSERVED;
  else
    record.outcome = evidence.outcome;

  if (!m_records.empty())
  {
    const auto& previous = m_records.back();
    if (SamePresentation(previous, record) && previous.Serialize() == record.Serialize())
      return std::nullopt;
  }
  m_records.push_back(record);
  CLog::LogF(LOGDEBUG, "{}", record.Serialize());
  return record;
}
} // namespace KODI::VIDEO
