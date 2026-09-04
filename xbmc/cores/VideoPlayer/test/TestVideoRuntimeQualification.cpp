#include "cores/VideoPlayer/VideoRuntimeQualification.h"

#include <gtest/gtest.h>

using namespace KODI::VIDEO;

namespace
{
VideoPresentationInfo MakePresentation()
{
  VideoPresentationInfo info;
  info.valid = true;
  info.current = true;
  info.identity = {1, 2, 3};
  info.handle = {4, 5};
  info.rendererCapabilities.rendererExecutionGeneration = 6;
  info.source.identity = info.identity;
  info.source.color.layout.kind = VideoSourceLayoutKind::PLATFORM_OPAQUE;
  info.source.color.layout.decodedWidth = 1920;
  info.source.color.layout.decodedHeight = 1080;
  info.source.color.classification = VideoSourceClassification::UNKNOWN;
  info.source.color.layout.visibleWidth = 1920;
  info.source.color.layout.visibleHeight = 1080;
  info.source.color.layout.codedWidth = 1920;
  info.source.color.layout.codedHeight = 1080;
  info.source.scan = MakeVideoSourceScanStateFromFrame(false, false);
  info.source.temporal = MakeVideoSourceTemporalState(24, 1, false, false, 0);
  info.source.displayGeometry = MakeVideoSourceDisplayGeometryState(1, 1, 0, 0, 16.0 / 9.0, false, 0);

  VideoImportedRepresentation imported;
  imported.kind = VideoImportedRepresentationKind::SOFTWARE;
  imported.sourceLayoutKind = VideoSourceLayoutKind::SOFTWARE_PLANES;
  imported.decodedWidth = 1920;
  imported.decodedHeight = 1080;
  imported.sampleDepth = 8;
  imported.storageDepth = 8;
  imported.planes.push_back({0, 1920, 1080, 1,
                             {VideoImportedComponentMapping::COMPONENT_0,
                              VideoImportedComponentMapping::NONE,
                              VideoImportedComponentMapping::NONE,
                              VideoImportedComponentMapping::NONE}});
  info.importedRepresentation = VideoImportedRepresentationObservation{
      info.identity, info.handle, 6, imported};
  return info;
}
} // namespace

TEST(TestVideoRuntimeQualification, ExactIdentityAndImportedFactsAreSerialized)
{
  VideoRuntimeQualificationProbe probe;
  VideoRuntimeQualificationEvidence evidence;
  evidence.sessionId = "session-1";
  evidence.sampleId = "software-8";
  evidence.decoderCapable = true;
  evidence.outcome = VideoRuntimeQualificationOutcome::PARTIAL;
  evidence.processingTarget = "RGBA16_FLOAT_OR_BETTER";
  evidence.processingTargetAvailability = VideoRuntimeEvidenceAvailability::AVAILABLE;

  const auto record = probe.Observe(MakePresentation(), evidence);
  ASSERT_TRUE(record);
  const auto line = record->Serialize();
  EXPECT_NE(line.find("identity=1:2:3"), std::string::npos);
  EXPECT_NE(line.find("handle=4:5"), std::string::npos);
  EXPECT_NE(line.find("imported_kind=SOFTWARE"), std::string::npos);
  EXPECT_NE(line.find("decoded_layout=PLATFORM_OPAQUE"), std::string::npos);
  EXPECT_NE(line.find("physical_depth=UNKNOWN_NOT_OBSERVABLE"), std::string::npos);
}

TEST(TestVideoRuntimeQualification, RepeatedObservationIsNotNoisy)
{
  VideoRuntimeQualificationProbe probe;
  const VideoRuntimeQualificationEvidence evidence;
  ASSERT_TRUE(probe.Observe(MakePresentation(), evidence));
  EXPECT_FALSE(probe.Observe(MakePresentation(), evidence));
}

TEST(TestVideoRuntimeQualification, MissingProcessingTargetRemainsUnknown)
{
  VideoRuntimeQualificationProbe probe;
  const auto record = probe.Observe(MakePresentation(), {});
  ASSERT_TRUE(record);
  EXPECT_EQ(record->evidence.processingTarget, "UNKNOWN");
  EXPECT_NE(record->Serialize().find("processing=NOT_OBSERVED"), std::string::npos);
}

TEST(TestVideoRuntimeQualification, EvidenceAbsenceReasonsSerializeIndependently)
{
  VideoRuntimeQualificationProbe probe;
  auto evidence = VideoRuntimeQualificationEvidence{};
  evidence.processingTargetAvailability = VideoRuntimeEvidenceAvailability::NOT_OBSERVED;
  evidence.eglAvailability = VideoRuntimeEvidenceAvailability::AUTHORITY_UNAVAILABLE;
  evidence.waylandAvailability = VideoRuntimeEvidenceAvailability::NOT_APPLICABLE;

  const auto record = probe.Observe(MakePresentation(), evidence);
  ASSERT_TRUE(record);
  const auto line = record->Serialize();
  EXPECT_NE(line.find("processing=NOT_OBSERVED"), std::string::npos);
  EXPECT_NE(line.find("egl_depth=AUTHORITY_UNAVAILABLE"), std::string::npos);
  EXPECT_NE(line.find("wayland=NOT_APPLICABLE"), std::string::npos);
  EXPECT_NE(line.find("physical_depth=UNKNOWN_NOT_OBSERVABLE"), std::string::npos);
}

TEST(TestVideoRuntimeQualification, AllExplicitAbsenceReasonsRemainDistinct)
{
  const auto presentation = MakePresentation();
  const VideoRuntimeEvidenceAvailability states[] = {
      VideoRuntimeEvidenceAvailability::NOT_OBSERVED,
      VideoRuntimeEvidenceAvailability::NOT_APPLICABLE,
      VideoRuntimeEvidenceAvailability::NOT_OBSERVABLE,
      VideoRuntimeEvidenceAvailability::AUTHORITY_UNAVAILABLE,
      VideoRuntimeEvidenceAvailability::AUTHORITY_STALE,
  };

  for (const auto state : states)
  {
    VideoRuntimeQualificationProbe probe;
    auto evidence = VideoRuntimeQualificationEvidence{};
    evidence.processingTarget = "stale-value-must-not-escape";
    evidence.processingTargetAvailability = state;
    const auto record = probe.Observe(presentation, evidence);
    ASSERT_TRUE(record);
    EXPECT_NE(record->Serialize().find(ToString(state)), std::string::npos);
    EXPECT_EQ(record->Serialize().find("stale-value-must-not-escape"), std::string::npos);
  }
}

TEST(TestVideoRuntimeQualification, DolbyAbsenceIsNotApplicableWhenSourceHasNoDolbyFacts)
{
  VideoRuntimeQualificationEvidence evidence;
  EXPECT_EQ(evidence.dolbyDescriptionAvailability,
            VideoRuntimeEvidenceAvailability::NOT_APPLICABLE);
  EXPECT_EQ(evidence.dolbyEnhancementContributorAvailability,
            VideoRuntimeEvidenceAvailability::NOT_APPLICABLE);
}

TEST(TestVideoRuntimeQualification, HigherStagesRequireEarlierEvidence)
{
  VideoRuntimeQualificationProbe probe;
  auto evidence = VideoRuntimeQualificationEvidence{};
  evidence.decoderCapable = true;
  evidence.renderQualified = true;
  evidence.runtimeQualified = true;
  evidence.lifecycleQualified = true;
  evidence.outputCharacterized = true;
  const auto record = probe.Observe(MakePresentation(), evidence);
  ASSERT_TRUE(record);
  EXPECT_EQ(record->stage, VideoRuntimeQualificationStage::OUTPUT_CHARACTERIZED);

  auto noImport = MakePresentation();
  noImport.importedRepresentation.reset();
  VideoRuntimeQualificationProbe conservative;
  const auto limited = conservative.Observe(noImport, evidence);
  ASSERT_TRUE(limited);
  EXPECT_EQ(limited->stage, VideoRuntimeQualificationStage::DECODED);
}

TEST(TestVideoRuntimeQualification, FailedImportCannotPublishImportedTruth)
{
  auto info = MakePresentation();
  info.importedRepresentation.reset();
  VideoRuntimeQualificationEvidence evidence;
  evidence.failure = "import_failed";
  evidence.outcome = VideoRuntimeQualificationOutcome::FAIL;
  const auto record = VideoRuntimeQualificationProbe{}.Observe(info, evidence);
  ASSERT_TRUE(record);
  EXPECT_EQ(record->stage, VideoRuntimeQualificationStage::DECODED);
  EXPECT_EQ(record->outcome, VideoRuntimeQualificationOutcome::FAIL);
  EXPECT_EQ(record->presentation.importedRepresentation.has_value(), false);
}

TEST(TestVideoRuntimeQualification, GenerationChangeCreatesFreshObservation)
{
  VideoRuntimeQualificationProbe probe;
  VideoRuntimeQualificationEvidence evidence;
  ASSERT_TRUE(probe.Observe(MakePresentation(), evidence));
  auto next = MakePresentation();
  next.handle.generation = 7;
  next.importedRepresentation->handle.generation = 7;
  ASSERT_TRUE(probe.Observe(next, evidence));
  EXPECT_EQ(probe.Records().size(), 2U);
}

TEST(TestVideoRuntimeQualification, QualifiedWaylandCommitPreservesStageAndUnknownPhysicalLink)
{
  VideoRuntimeQualificationProbe probe;
  VideoRuntimeQualificationEvidence evidence;
  evidence.renderQualified = true;
  evidence.outcome = VideoRuntimeQualificationOutcome::PASS;
  evidence.processingTarget = "RGBA16_FLOAT_OR_BETTER";
  evidence.eglChannelDepth = "10";
  evidence.eglSurfaceGeneration = "17";
  evidence.waylandCommitted = "COMMITTED";
  evidence.waylandGeneration = "3";
  evidence.processingTargetAvailability = VideoRuntimeEvidenceAvailability::AVAILABLE;
  evidence.eglAvailability = VideoRuntimeEvidenceAvailability::AVAILABLE;
  evidence.waylandAvailability = VideoRuntimeEvidenceAvailability::AVAILABLE;

  const auto record = probe.Observe(MakePresentation(), evidence);
  ASSERT_TRUE(record);
  EXPECT_EQ(record->stage, VideoRuntimeQualificationStage::RENDER_QUALIFIED);
  EXPECT_EQ(record->evidence.waylandCommitted, "COMMITTED");
  EXPECT_EQ(record->evidence.waylandGeneration, "3");
  EXPECT_NE(record->Serialize().find("wayland=COMMITTED"), std::string::npos);
  EXPECT_NE(record->Serialize().find("wayland_generation=3"), std::string::npos);
  EXPECT_NE(record->Serialize().find("physical_depth=UNKNOWN_NOT_OBSERVABLE"), std::string::npos);
}
