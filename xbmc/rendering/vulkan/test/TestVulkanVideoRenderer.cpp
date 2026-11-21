#include "../VulkanVideoRenderer.h"
#include "VulkanNativeGraphTestFixture.h"
#include "VulkanNativeRuntimeTestUtilities.h"
#include "VulkanNativeRuntimeTestSupport.h"
#include "cores/VideoPlayer/DVDCodecs/Video/DVDVideoCodec.h"
#include "VulkanGuiTextureTestRenderSystem.h"
#include "windowing/GraphicContext.h"

#include <atomic>
#include <barrier>
#include <future>
#include <memory>
#include <thread>

#include <gtest/gtest.h>

using namespace KODI::RENDERING::VULKAN;

class CVulkanVideoRendererRecordTestAccess
{
public:
  using Renderer = VulkanVideoRenderer;
  using Record = Renderer::FrameExecutionRecord;
  using RecordPtr = Renderer::FrameExecutionRecordPtr;
  using Lease = VulkanRuntimeExecutionAuthority::Lease;

  static RecordPtr MakeRecord(const RenderFrameHandle& handle,
                              const VideoPictureIdentity& source,
                              uint64_t rendererGeneration,
                              std::optional<KODI::VIDEO::VideoPresentationWorkTicket> ticket = {},
                              Lease lease = {},
                              VulkanRuntimeVideoGraph* fallbackGraph = nullptr,
                              uint64_t runtimeGeneration = 1)
  {
    return std::make_shared<Record>(handle, source, rendererGeneration, runtimeGeneration,
                                    std::move(ticket), std::move(lease), fallbackGraph);
  }

  static bool Insert(Renderer& renderer, const RecordPtr& record)
  {
    return renderer.InsertFrameRecord(record);
  }
  static RecordPtr Find(const Renderer& renderer,
                        const RenderFrameHandle& handle,
                        uint64_t rendererGeneration = 0)
  {
    return renderer.FindFrameRecord(handle, rendererGeneration);
  }
  static RecordPtr Remove(Renderer& renderer,
                          const RenderFrameHandle& handle,
                          const RecordPtr& expected)
  {
    return renderer.RemoveFrameRecordIfCurrent(handle, expected);
  }
  static RecordPtr RemoveAfterRelease(Renderer& renderer,
                                      const RenderFrameHandle& handle,
                                      const RecordPtr& expected,
                                      RendererReleaseStatus status)
  {
    return renderer.RemoveFrameRecordAfterRelease(handle, expected, status);
  }
  static bool SetPreparation(const RecordPtr& record)
  {
    return record->SetOutputPreparation(
        {record->source, KODI::VIDEO::OutputEncoding::SDR_BT709,
         KODI::VIDEO::OutputColorRange::FULL, record->GraphForExecution(),
         record->rendererExecutionGeneration, record->runtimeGeneration});
  }
  static auto Preparation(const RecordPtr& record) { return record->OutputPreparation(); }
  static void ClearPreparation(const RecordPtr& record) { record->ClearOutputPreparation(); }
  static bool HasLease(const RecordPtr& record) { return static_cast<bool>(record->executionLease); }
  static VulkanRuntimeBundle* Runtime(const RecordPtr& record)
  {
    return record->executionLease.Runtime();
  }
  static uint64_t TicketValue(const RecordPtr& record)
  {
    return record->workTicket ? record->workTicket->identity.value : 0;
  }

  static KODI::VIDEO::RendererQualifiedExecutionAdmission AttachAdmissionContextForTest(
      Renderer& renderer,
      const KODI::VIDEO::QualifiedVideoExecution& execution,
      KODI::VIDEO::RendererQualifiedExecutionAdmission admission,
      Lease lease,
      const KODI::VIDEO::VideoOutputColorState& output)
  {
    if (!renderer.m_executionAuthority || !lease)
      return KODI::VIDEO::RejectQualifiedVideoExecution(
          execution,
          KODI::VIDEO::RendererQualifiedExecutionRejection::EXECUTION_TARGET_UNAVAILABLE);
    auto graphPin =
        KODI::RENDERING::VULKAN::TEST::VulkanRuntimeExecutionAuthorityTestAccess::PinGraph(
            *renderer.m_executionAuthority, lease);
    auto* const graph = graphPin.Graph();
    auto* const runtime = lease.Runtime();
    if (!graph || !runtime)
      return KODI::VIDEO::RejectQualifiedVideoExecution(
          execution,
          KODI::VIDEO::RendererQualifiedExecutionRejection::EXECUTION_TARGET_UNAVAILABLE);
    VulkanRuntimeVideoGraph::OperationClaim operationClaim;
    if (graph->TryAcquireOperationClaim(operationClaim) !=
        VulkanRuntimeVideoGraph::OperationClaimStatus::ACQUIRED)
      return KODI::VIDEO::RejectQualifiedVideoExecution(
          execution, KODI::VIDEO::RendererQualifiedExecutionRejection::EXECUTION_TARGET_UNAVAILABLE);
    renderer.m_outputSignalAcknowledgement = Renderer::OutputSignalAcknowledgement{
        output, std::nullopt, nullptr, graph->RuntimeValidityToken(), graph->OutputPolicy(),
        graph->RuntimeGeneration(), renderer.GetRendererExecutionGeneration(), std::move(lease),
        std::move(graphPin)};
    return renderer.AttachAdmissionContext(execution, std::move(admission),
                                           *renderer.m_outputSignalAcknowledgement,
                                           std::move(operationClaim));
  }

  static void ClearAcknowledgement(Renderer& renderer)
  {
    renderer.m_outputSignalAcknowledgement.reset();
  }

  static bool AdmissionContextMatches(
      const KODI::VIDEO::RendererQualifiedExecutionAdmission& admission,
      const VulkanRuntimeExecutionAuthority::RecordHandle& record,
      const VulkanRuntimeVideoGraph* graph,
      const KODI::VIDEO::VideoOutputColorState& output)
  {
    if (!admission.backendContext ||
        admission.backendContext->BackendTypeTag() != Renderer::AdmissionContext::TypeTag())
      return false;
    const auto& context =
        static_cast<const Renderer::AdmissionContext&>(*admission.backendContext);
    return context.executionLease.Identity() == record &&
           context.graphLifetimePin.Graph() == graph &&
           KODI::VIDEO::HasSameQualifiedPhysicalOutput(context.output, output) &&
           context.output.renderTarget.mode == output.renderTarget.mode &&
           context.owner == record->OwnerIdentity() &&
           context.runtimeGeneration == record->RuntimeGeneration() &&
           context.authorityGeneration == record->AuthorityGeneration() &&
           context.executionContext == record->ExecutionContext();
  }

  static void ChangeAdmissionRouteForTest(
      KODI::VIDEO::RendererQualifiedExecutionAdmission& admission,
      VulkanRuntimeExecutionAuthority::Route route)
  {
    auto& context = static_cast<Renderer::AdmissionContext&>(*admission.backendContext);
    context.route = route;
  }

  static void ChangeAdmissionRuntimeGenerationForTest(
      KODI::VIDEO::RendererQualifiedExecutionAdmission& admission,
      uint64_t generation)
  {
    auto& context = static_cast<Renderer::AdmissionContext&>(*admission.backendContext);
    context.runtimeGeneration = generation;
  }

  using OutputIdentity = Renderer::OutputPreparationPublicationIdentity;
  static OutputIdentity PublishPreparation(Renderer& renderer,
                                           VulkanRuntimeVideoGraph* graph,
                                           uint64_t executionContextGeneration,
                                           uint64_t targetGeneration,
                                           uint64_t imageGeneration,
                                           uint64_t publicationIdentity,
                                           const VideoPictureIdentity& source,
                                           uint64_t rendererGeneration,
                                           uint64_t runtimeGeneration,
                                           uint32_t width)
  {
    std::scoped_lock lock(renderer.m_outputPreparationMutex);
    const auto begin = renderer.m_outputPreparationTargetProducer.BeginPhysicalLifetime(
        executionContextGeneration, KODI::VIDEO::OutputEncoding::SDR_BT709);
    if (begin.status != KODI::VIDEO::OutputPreparationProducerPublicationStatus::PUBLISHED &&
        begin.status != KODI::VIDEO::OutputPreparationProducerPublicationStatus::UNCHANGED)
      return {};
    const auto available = renderer.m_outputPreparationTargetProducer.PublishAvailable(
        executionContextGeneration, KODI::VIDEO::OutputEncoding::SDR_BT709,
        KODI::VIDEO::OutputColorRange::FULL, width, 720);
    if (available.status != KODI::VIDEO::OutputPreparationProducerPublicationStatus::PUBLISHED &&
        available.status != KODI::VIDEO::OutputPreparationProducerPublicationStatus::UNCHANGED)
      return {};
    OutputIdentity identity{graph,
                            {},
                            targetGeneration,
                            imageGeneration,
                            publicationIdentity,
                            source,
                            rendererGeneration,
                            runtimeGeneration,
                            available.publicationGeneration,
                            {},
                            0,
                            0,
                            0,
                            0,
                            0};
    renderer.m_outputPreparationPublicationIdentity = identity;
    return identity;
  }

  static void RetirePreparationIfCurrent(Renderer& renderer, const OutputIdentity& expected)
  {
    renderer.RetireOutputPreparationTargetIfCurrent(expected, 0, "TEST", 1);
  }
};

namespace
{
RenderFrameHandle TestHandle(int index, uint64_t generation)
{
  return {index, generation};
}

VideoPictureIdentity TestIdentity(uint64_t sequence)
{
  return {2, sequence, 5};
}

void MakeConfiguredPicture(VideoPicture& picture)
{
  picture.iWidth = 16;
  picture.iHeight = 8;
  picture.iDisplayWidth = 16;
  picture.iDisplayHeight = 8;
  auto& layout = picture.sourceColorState.layout;
  layout.kind = KODI::VIDEO::VideoSourceLayoutKind::SOFTWARE_PLANES;
  layout.decodedWidth = 16;
  layout.decodedHeight = 8;
  layout.visibleWidth = 16;
  layout.visibleHeight = 8;
  layout.codedWidth = 16;
  layout.codedHeight = 8;
  layout.pixelFormat = AV_PIX_FMT_GRAY8;
  layout.planeCount = 1;
  layout.sampleDepth = 8;
  layout.storageDepth = 8;
  layout.packing = {8, 8, 0, KODI::VIDEO::VideoSamplePacking::LSB_ALIGNED};
  picture.executionScanState =
      KODI::VIDEO::MakeProducerProgressiveVideoExecutionScanState();
}
} // unnamed namespace

TEST(VulkanVideoRendererTest, RequiresAnExplicitRuntimeContext)
{
  EXPECT_EQ(VulkanVideoRenderer::Create(nullptr, {}), nullptr);
}

TEST(VulkanVideoRendererTest, UsesTheNonGuiSinglePlaneRenderRoute)
{
  auto token = std::make_shared<std::atomic_bool>(true);
  auto* graph = reinterpret_cast<VulkanRuntimeVideoGraph*>(static_cast<uintptr_t>(1));
  VulkanVideoRenderer renderer(*graph, token);

  EXPECT_FALSE(renderer.IsGuiLayer());
  EXPECT_FALSE(renderer.VideoBypassesFramebuffer());
}

TEST(VulkanVideoRendererTest, ReportsSeparatelyComposedVideoSoTheGuiCanSkipCleanFrames)
{
  auto token = std::make_shared<std::atomic_bool>(true);
  auto* graph = reinterpret_cast<VulkanRuntimeVideoGraph*>(static_cast<uintptr_t>(1));
  VulkanVideoRenderer renderer(*graph, token);

  // Video is composed with the retained GUI target, so the GUI need not redraw per video
  // frame; capture still reads the framebuffer.
  EXPECT_TRUE(renderer.HasVideoPlane());
  EXPECT_FALSE(renderer.VideoBypassesFramebuffer());
}

TEST(VulkanVideoRendererTest, MapsProducerCapacityToRenderManagerCapacity)
{
  // RenderManager reserves index zero; the producer capacity supplies the
  // usable presentation slots and is not enlarged by this mapping.
  EXPECT_EQ(VulkanVideoRenderer::RenderManagerBufferCountForProducerCapacity(2), 3U);
  EXPECT_EQ(VulkanVideoRenderer::RenderManagerBufferCountForProducerCapacity(1), 2U);
  EXPECT_EQ(VulkanVideoRenderer::RenderManagerBufferCountForProducerCapacity(0), 0U);
}

TEST(VulkanVideoRendererTest, RejectsAnInvalidatedBorrowedRuntime)
{
  auto token = std::make_shared<std::atomic_bool>(false);
  VIDEOPLAYER::RendererCreationContext context{
      reinterpret_cast<VulkanRuntimeVideoGraph*>(static_cast<uintptr_t>(1)), token};

  EXPECT_EQ(VulkanVideoRenderer::Create(nullptr, context), nullptr);
}

TEST(VulkanVideoRendererTest, ConfigurationKeyIgnoresFrameIdentityAndTiming)
{
  auto token = std::make_shared<std::atomic_bool>(true);
  auto* graph = reinterpret_cast<VulkanRuntimeVideoGraph*>(static_cast<uintptr_t>(1));
  VulkanVideoRenderer renderer(*graph, token);
  VideoPicture configured;
  MakeConfiguredPicture(configured);
  ASSERT_TRUE(renderer.Configure(configured, 24.0F, 0));

  VideoPicture next;
  next.SetParams(configured);
  next.identity = {7, 99, 11};
  next.pts = 12.0;
  next.dts = 11.0;
  next.iFrameType = FRAME_TYPE_P;
  EXPECT_FALSE(renderer.ConfigChanged(next));
}

TEST(VulkanVideoRendererTest, ConfigurePopulatesSharedPresentationGeometry)
{
  TEST::ScopedVulkanGuiTextureTestServices services;
  CServiceBroker::GetWinSystem()->GetGfxContext().SetViewWindow(0.0F, 0.0F, 3840.0F, 2160.0F);

  auto token = std::make_shared<std::atomic_bool>(true);
  auto* graph = reinterpret_cast<VulkanRuntimeVideoGraph*>(static_cast<uintptr_t>(1));
  VulkanVideoRenderer renderer(*graph, token);
  VideoPicture configured;
  MakeConfiguredPicture(configured);

  ASSERT_TRUE(renderer.Configure(configured, 24.0F, 0));

  CRect source;
  CRect destination;
  CRect view;
  renderer.GetVideoRect(source, destination, view);
  EXPECT_EQ(source.Width(), static_cast<float>(configured.iWidth));
  EXPECT_EQ(source.Height(), static_cast<float>(configured.iHeight));
  EXPECT_GT(destination.Width(), 0.0F);
  EXPECT_GT(destination.Height(), 0.0F);
  EXPECT_GT(view.Width(), 0.0F);
  EXPECT_GT(view.Height(), 0.0F);
}

TEST(VulkanVideoRendererTest, ConfigurationKeyRejectsSourceLayoutChanges)
{
  auto token = std::make_shared<std::atomic_bool>(true);
  auto* graph = reinterpret_cast<VulkanRuntimeVideoGraph*>(static_cast<uintptr_t>(1));
  VulkanVideoRenderer renderer(*graph, token);
  VideoPicture configured;
  MakeConfiguredPicture(configured);
  ASSERT_TRUE(renderer.Configure(configured, 24.0F, 0));

  VideoPicture changed;
  changed.SetParams(configured);
  changed.sourceColorState.layout.pixelFormat = AV_PIX_FMT_YUV420P;
  EXPECT_TRUE(renderer.ConfigChanged(changed));
}

TEST(VulkanVideoRendererTest, ConfigurationKeyRejectsExecutionScanChanges)
{
  auto token = std::make_shared<std::atomic_bool>(true);
  auto* graph = reinterpret_cast<VulkanRuntimeVideoGraph*>(static_cast<uintptr_t>(1));
  VulkanVideoRenderer renderer(*graph, token);
  VideoPicture configured;
  MakeConfiguredPicture(configured);
  ASSERT_TRUE(renderer.Configure(configured, 24.0F, 0));

  VideoPicture changed;
  changed.SetParams(configured);
  changed.executionScanState.scan = KODI::VIDEO::VideoSourceScanType::INTERLACED;
  changed.executionScanState.fieldOrder = KODI::VIDEO::VideoSourceFieldOrder::TOP_FIRST;
  changed.executionScanState.scanOrigin = KODI::VIDEO::VideoSourceFactOrigin::FRAME;
  changed.executionScanState.fieldOrderOrigin = KODI::VIDEO::VideoSourceFactOrigin::FRAME;
  EXPECT_TRUE(renderer.ConfigChanged(changed));
}

TEST(VulkanVideoRendererTest, FailedConfigureDoesNotPublishComparisonState)
{
  auto token = std::make_shared<std::atomic_bool>(true);
  auto* graph = reinterpret_cast<VulkanRuntimeVideoGraph*>(static_cast<uintptr_t>(1));
  VulkanVideoRenderer renderer(*graph, token);
  VideoPicture invalid;
  MakeConfiguredPicture(invalid);
  invalid.sourceColorState.layout.codedWidth = 0;
  EXPECT_FALSE(renderer.Configure(invalid, 24.0F, 0));
  VideoPicture valid;
  MakeConfiguredPicture(valid);
  EXPECT_TRUE(renderer.ConfigChanged(valid));
}

TEST(VulkanVideoRendererTest, RejectsUnboundRendererExecutionBeforeBorrowedGraphUse)
{
  auto token = std::make_shared<std::atomic_bool>(true);
  auto* graph = reinterpret_cast<VulkanRuntimeVideoGraph*>(static_cast<uintptr_t>(1));
  VulkanVideoRenderer renderer(*graph, token);
  VideoPicture picture;
  MakeConfiguredPicture(picture);
  picture.identity = {1, 2, 3};
  ASSERT_TRUE(renderer.Configure(picture, 24.0F, 0));

  KODI::VIDEO::DirectVideoExecutionAuthorization direct;
  direct.identity = picture.identity;
  direct.handle = {0, 4};
  direct.source = picture.sourceColorState;
  direct.desiredOutput.encoding = KODI::VIDEO::OutputEncoding::SDR_BT709;
  direct.desiredOutput.mode = KODI::VIDEO::VideoOutputMode::SDR;
  direct.disposition = KODI::VIDEO::PolicyDisposition::SUPPORTED;
  direct.execution = KODI::VIDEO::ColorExecutionDisposition::DIRECT;
  direct.reason = KODI::VIDEO::PolicyReason::NONE;
  direct.rendererGeneration = 1;
  direct.rendererExecutionGeneration = 1;
  direct.displayGeneration = 1;
  direct.settingsGeneration = 1;

  const auto result = renderer.SubmitVideoPicture(
      picture, direct.handle,
      KODI::VIDEO::QualifiedVideoExecution::Direct(std::move(direct)));
  EXPECT_EQ(result.status, RendererSubmissionStatus::STALE_HANDLE);
  EXPECT_EQ(result.disposition, RendererSubmissionDisposition::CALLER_RETAINED);
}

TEST(VulkanVideoRendererRecordTest, WorkerInsertionAndRenderLookupShareOneRegistryBoundary)
{
  auto token = std::make_shared<std::atomic_bool>(true);
  auto* graph = reinterpret_cast<VulkanRuntimeVideoGraph*>(static_cast<uintptr_t>(1));
  VulkanVideoRenderer renderer(*graph, token);
  const auto handle = TestHandle(1, 10);
  const auto record = CVulkanVideoRendererRecordTestAccess::MakeRecord(
      handle, TestIdentity(1), 7, {}, {}, graph);
  std::barrier start{2};
  std::atomic_bool inserted{false};
  std::thread worker([&]
  {
    start.arrive_and_wait();
    inserted.store(CVulkanVideoRendererRecordTestAccess::Insert(renderer, record),
                   std::memory_order_release);
  });
  start.arrive_and_wait();
  const auto concurrentLookup = CVulkanVideoRendererRecordTestAccess::Find(renderer, handle);
  worker.join();

  ASSERT_TRUE(inserted.load(std::memory_order_acquire));
  const auto finalLookup = CVulkanVideoRendererRecordTestAccess::Find(renderer, handle, 7);
  ASSERT_NE(finalLookup, nullptr);
  EXPECT_EQ(finalLookup->source, TestIdentity(1));
  EXPECT_TRUE(!concurrentLookup || concurrentLookup == record);
}

TEST(VulkanVideoRendererRecordTest, ReaderRetainsRecordAcrossConcurrentRegistryErasure)
{
  auto token = std::make_shared<std::atomic_bool>(true);
  auto* graph = reinterpret_cast<VulkanRuntimeVideoGraph*>(static_cast<uintptr_t>(1));
  VulkanVideoRenderer renderer(*graph, token);
  const auto handle = TestHandle(2, 11);
  const auto record = CVulkanVideoRendererRecordTestAccess::MakeRecord(
      handle, TestIdentity(2), 8, {}, {}, graph);
  ASSERT_TRUE(CVulkanVideoRendererRecordTestAccess::Insert(renderer, record));

  std::promise<CVulkanVideoRendererRecordTestAccess::RecordPtr> retainedPromise;
  std::promise<void> continuePromise;
  auto continueFuture = continuePromise.get_future();
  std::thread reader([&]
  {
    retainedPromise.set_value(CVulkanVideoRendererRecordTestAccess::Find(renderer, handle));
    continueFuture.wait();
  });
  auto retained = retainedPromise.get_future().get();
  EXPECT_EQ(retained, record);
  const auto removed = CVulkanVideoRendererRecordTestAccess::Remove(renderer, handle, record);
  ASSERT_EQ(removed, record);
  EXPECT_EQ(CVulkanVideoRendererRecordTestAccess::Find(renderer, handle), nullptr);
  EXPECT_EQ(retained->source, TestIdentity(2));
  continuePromise.set_value();
  reader.join();
}

TEST(VulkanVideoRendererRecordTest, StaleRemovalCannotEraseAReplacementAtTheSameHandle)
{
  auto token = std::make_shared<std::atomic_bool>(true);
  auto* graph = reinterpret_cast<VulkanRuntimeVideoGraph*>(static_cast<uintptr_t>(1));
  VulkanVideoRenderer renderer(*graph, token);
  const auto handle = TestHandle(3, 12);
  const auto oldRecord = CVulkanVideoRendererRecordTestAccess::MakeRecord(
      handle, TestIdentity(3), 9, {}, {}, graph);
  const auto replacement = CVulkanVideoRendererRecordTestAccess::MakeRecord(
      handle, TestIdentity(4), 9, {}, {}, graph);
  ASSERT_TRUE(CVulkanVideoRendererRecordTestAccess::Insert(renderer, oldRecord));
  ASSERT_EQ(CVulkanVideoRendererRecordTestAccess::Remove(renderer, handle, oldRecord), oldRecord);
  ASSERT_TRUE(CVulkanVideoRendererRecordTestAccess::Insert(renderer, replacement));
  EXPECT_EQ(CVulkanVideoRendererRecordTestAccess::Remove(renderer, handle, oldRecord), nullptr);
  EXPECT_EQ(CVulkanVideoRendererRecordTestAccess::Find(renderer, handle), replacement);
}

TEST(VulkanVideoRendererRecordTest, RetainedLeaseStaysOnItsRuntimeAfterAuthorityReplacement)
{
  KODI::RENDERING::VULKAN::TEST::NativeGraphState firstState;
  auto firstBuild = KODI::RENDERING::VULKAN::TEST::BuildGuiOnlyRuntime(firstState);
  ASSERT_TRUE(firstBuild.Succeeded());
  auto firstRuntime = std::shared_ptr<VulkanRuntimeBundle>{std::move(firstBuild.bundle)};
  ASSERT_NE(firstRuntime, nullptr);

  auto authority = std::make_shared<VulkanRuntimeExecutionAuthority>();
  firstRuntime->SetExecutionAuthority(authority);
  auto firstAuthorityRecord = authority->CreateRecord(firstRuntime);
  ASSERT_NE(firstAuthorityRecord, nullptr);
  authority->PublishActive(firstAuthorityRecord);

  KODI::VIDEO::VideoOutputColorState output;
  output.encoding = KODI::VIDEO::OutputEncoding::SDR_BT709;
  output.mode = KODI::VIDEO::VideoOutputMode::SDR;
  output.renderTarget.mode =
      KODI::VIDEO::VideoRenderTargetColorState::TargetMode::LINEAR_COMPOSITION_OUTPUT;
  ASSERT_TRUE(KODI::VIDEO::IsVideoColorOutputStateValid(output));
  auto lease = authority->AcquireForOutput(output);
  ASSERT_TRUE(lease);
  ASSERT_EQ(lease.Runtime(), firstRuntime.get());

  auto token = std::make_shared<std::atomic_bool>(true);
  auto* fallback = reinterpret_cast<VulkanRuntimeVideoGraph*>(static_cast<uintptr_t>(2));
  VulkanVideoRenderer renderer(*fallback, token, authority);
  const auto handle = TestHandle(4, 13);
  const auto frameRecord = CVulkanVideoRendererRecordTestAccess::MakeRecord(
      handle, TestIdentity(5), 10, {}, std::move(lease), fallback,
      firstRuntime->Generation());
  ASSERT_TRUE(CVulkanVideoRendererRecordTestAccess::Insert(renderer, frameRecord));

  KODI::RENDERING::VULKAN::TEST::NativeGraphState replacementState;
  auto replacementBuild = KODI::RENDERING::VULKAN::TEST::BuildGuiOnlyRuntime(replacementState, 2);
  ASSERT_TRUE(replacementBuild.Succeeded());
  auto replacementRuntime =
      std::shared_ptr<VulkanRuntimeBundle>{std::move(replacementBuild.bundle)};
  ASSERT_NE(replacementRuntime, nullptr);
  replacementRuntime->SetExecutionAuthority(authority);
  auto replacementAuthorityRecord = authority->CreateRecord(replacementRuntime);
  ASSERT_NE(replacementAuthorityRecord, nullptr);
  authority->PublishActive(replacementAuthorityRecord);

  EXPECT_NE(replacementRuntime.get(), firstRuntime.get());
  EXPECT_TRUE(CVulkanVideoRendererRecordTestAccess::HasLease(frameRecord));
  EXPECT_EQ(CVulkanVideoRendererRecordTestAccess::Runtime(frameRecord), firstRuntime.get());
  EXPECT_EQ(CVulkanVideoRendererRecordTestAccess::Find(renderer, handle)->executionLease.Runtime(),
            firstRuntime.get());
}

TEST(VulkanVideoRendererAdmissionTokenTest, MoveAndEarlyDestructionReleaseOnlyScopedGraphPin)
{
  ScopedVideoGraphAttachState attachState;
  KODI::RENDERING::VULKAN::TEST::NativeGraphState state;
  auto built = KODI::RENDERING::VULKAN::TEST::BuildGuiOnlyRuntime(
      state, 1, std::nullopt, {64, 36}, nullptr, 2);
  ASSERT_TRUE(built.Succeeded());
  auto runtime = std::shared_ptr<VulkanRuntimeBundle>{std::move(built.bundle)};
  ASSERT_TRUE(runtime->CommitPresentation(nullptr).Succeeded());
  ASSERT_TRUE(runtime->Activate());
  ASSERT_TRUE(runtime->AttachVideoGraph(
                  VideoGraphAttachRequest())
                  .IsAccepted());

  auto authority = std::make_shared<VulkanRuntimeExecutionAuthority>();
  runtime->SetExecutionAuthority(authority);
  auto record = authority->CreateRecord(runtime);
  ASSERT_NE(record, nullptr);
  authority->PublishActive(record);

  KODI::VIDEO::VideoOutputColorState output;
  output.encoding = KODI::VIDEO::OutputEncoding::SDR_BT709;
  output.mode = KODI::VIDEO::VideoOutputMode::SDR;
  output.renderTarget.mode =
      KODI::VIDEO::VideoRenderTargetColorState::TargetMode::LINEAR_COMPOSITION_OUTPUT;
  ASSERT_TRUE(KODI::VIDEO::IsVideoColorOutputStateValid(output));

  auto runtimeToken = std::make_shared<std::atomic_bool>(true);
  VulkanVideoRenderer renderer(*runtime->VideoGraph(), runtimeToken, authority);
  KODI::VIDEO::DirectVideoExecutionAuthorization direct;
  direct.identity = TestIdentity(31);
  direct.handle = TestHandle(7, 31);
  direct.desiredOutput = output;
  direct.rendererGeneration = 1;
  direct.rendererExecutionGeneration = 1;
  auto execution = KODI::VIDEO::QualifiedVideoExecution::Direct(direct);
  KODI::VIDEO::RendererQualifiedExecutionAdmission admission;
  admission.disposition = KODI::VIDEO::RendererQualifiedExecutionDisposition::EXACT_EXECUTION;
  admission.rejection = KODI::VIDEO::RendererQualifiedExecutionRejection::NONE;
  admission.identity = direct.identity;
  admission.handle = direct.handle;
  admission.rendererGeneration = direct.rendererGeneration;
  admission.rendererExecutionGeneration = direct.rendererExecutionGeneration;
  admission = CVulkanVideoRendererRecordTestAccess::AttachAdmissionContextForTest(
      renderer, execution, std::move(admission), authority->AcquireForOutput(output), output);
  ASSERT_TRUE(admission.IsAccepted());
  ASSERT_TRUE(admission.backendContext);
  EXPECT_TRUE(CVulkanVideoRendererRecordTestAccess::AdmissionContextMatches(
      admission, record, runtime->VideoGraph(), output));

  // The output acknowledgement is independent. Once cleared, this move-only token alone keeps
  // graph storage alive. Its ordinary destruction performs no work-ticket or producer mutation.
  CVulkanVideoRendererRecordTestAccess::ClearAcknowledgement(renderer);
  EXPECT_FALSE(runtime->DetachVideoGraph());
  auto transferred = std::move(admission);
  EXPECT_FALSE(admission.backendContext);
  EXPECT_TRUE(CVulkanVideoRendererRecordTestAccess::AdmissionContextMatches(
      transferred, record, runtime->VideoGraph(), output));
  transferred = KODI::VIDEO::RendererQualifiedExecutionAdmission{};
  EXPECT_TRUE(runtime->DetachVideoGraph());
  EXPECT_EQ(runtime->VideoGraph(), nullptr);
  authority->ClearAll("TEST_COMPLETE");
}

TEST(VulkanVideoRendererAdmissionTokenTest,
     ConsumesAdmissionAndReleasesPinWhenMintedTicketDoesNotMatchSource)
{
  ScopedVideoGraphAttachState attachState;
  KODI::RENDERING::VULKAN::TEST::NativeGraphState state;
  auto built = KODI::RENDERING::VULKAN::TEST::BuildGuiOnlyRuntime(
      state, 1, std::nullopt, {64, 36}, nullptr, 2);
  ASSERT_TRUE(built.Succeeded());
  auto runtime = std::shared_ptr<VulkanRuntimeBundle>{std::move(built.bundle)};
  ASSERT_TRUE(runtime->CommitPresentation(nullptr).Succeeded());
  ASSERT_TRUE(runtime->Activate());
  ASSERT_TRUE(runtime->AttachVideoGraph(VideoGraphAttachRequest()).IsAccepted());
  auto* const graph = runtime->VideoGraph();
  ASSERT_NE(graph, nullptr);
  ASSERT_TRUE(runtime->OutputPolicy());
  ASSERT_TRUE(runtime->OutputEnvironment());

  auto authority = std::make_shared<VulkanRuntimeExecutionAuthority>();
  runtime->SetExecutionAuthority(authority);
  auto record = authority->CreateRecord(runtime);
  ASSERT_NE(record, nullptr);
  authority->PublishActive(record);

  KODI::VIDEO::VideoOutputColorState output;
  output.encoding = KODI::VIDEO::OutputEncoding::SDR_BT709;
  output.mode = KODI::VIDEO::VideoOutputMode::SDR;
  output.renderTarget.mode =
      KODI::VIDEO::VideoRenderTargetColorState::TargetMode::LINEAR_COMPOSITION_OUTPUT;
  ASSERT_TRUE(KODI::VIDEO::IsVideoColorOutputStateValid(output));
  auto runtimeToken = std::make_shared<std::atomic_bool>(true);
  VulkanVideoRenderer renderer(*graph, runtimeToken, authority);

  KODI::VIDEO::DirectVideoExecutionAuthorization direct;
  direct.identity = TestIdentity(32);
  direct.handle = TestHandle(8, 32);
  direct.desiredOutput = output;
  direct.rendererGeneration = 1;
  direct.rendererExecutionGeneration = 1;
  KODI::VIDEO::QualifiedVideoExecutionContributors contributors;
  KODI::VIDEO::VideoPresentationWorkTicket mintedTicket;
  mintedTicket.identity = {5, 1};
  mintedTicket.source = direct.identity;
  ++mintedTicket.source.sequence;
  mintedTicket.handle = direct.handle;
  mintedTicket.timelineGeneration = direct.identity.timelineGeneration;
  mintedTicket.schedulerLifecycleGeneration = 1;
  mintedTicket.rendererLifecycleGeneration = 1;
  mintedTicket.rendererExecutionGeneration = direct.rendererExecutionGeneration;
  mintedTicket.runtimeOwnerIdentity = record->OwnerIdentity().value;
  mintedTicket.runtimeGeneration = record->RuntimeGeneration();
  mintedTicket.executionContextGeneration = record->ExecutionContext().contextGeneration;
  mintedTicket.presentationTargetGeneration = runtime->OutputPresentationTargetGeneration();
  mintedTicket.presentationTargetIdentity = runtime->OutputPresentationTargetIdentity();
  mintedTicket.outputPolicyAuthorityIdentity = runtime->OutputPolicy()->authorityIdentity;
  mintedTicket.outputPolicyGeneration = runtime->OutputPolicy()->generation;
  mintedTicket.rendererPolicyGeneration = 1;
  mintedTicket.displayPolicyGeneration = 1;
  mintedTicket.settingsPolicyGeneration = 1;
  ASSERT_TRUE(mintedTicket.IsValid());
  contributors.presentationWorkTicket = mintedTicket;
  auto execution = KODI::VIDEO::QualifiedVideoExecution::Direct(direct, contributors);

  KODI::VIDEO::RendererOutputExecutionBinding binding;
  binding.owner = record->OwnerIdentity();
  binding.runtimeGeneration = record->RuntimeGeneration();
  binding.outputPolicy = {runtime->OutputPolicy()->authorityIdentity,
                          runtime->OutputPolicy()->generation};
  binding.outputEnvironment = runtime->OutputEnvironment()->Identity();
  binding.executionContextGeneration = record->ExecutionContext().contextGeneration;
  binding.presentationGeneration = {runtime->OutputPresentationTargetGeneration()};
  binding.presentationIdentity = runtime->OutputPresentationTargetIdentity();
  ASSERT_TRUE(binding.IsValid());

  KODI::VIDEO::RendererQualifiedExecutionAdmission admission;
  admission.disposition = KODI::VIDEO::RendererQualifiedExecutionDisposition::EXACT_EXECUTION;
  admission.rejection = KODI::VIDEO::RendererQualifiedExecutionRejection::NONE;
  admission.identity = direct.identity;
  admission.handle = direct.handle;
  admission.rendererGeneration = direct.rendererGeneration;
  admission.rendererExecutionGeneration = direct.rendererExecutionGeneration;
  admission.outputBinding = binding;
  admission = CVulkanVideoRendererRecordTestAccess::AttachAdmissionContextForTest(
      renderer, execution, std::move(admission), authority->AcquireForOutput(output), output);
  ASSERT_TRUE(admission.IsAccepted());

  VideoPicture picture;
  picture.identity = direct.identity;
  const auto result = renderer.SubmitVideoPicture(picture, direct.handle, execution,
                                                  std::move(admission));
  EXPECT_EQ(result.status, RendererSubmissionStatus::STALE_HANDLE);
  EXPECT_FALSE(admission.backendContext)
      << "the by-value backend boundary consumes the scoped token exactly once";

  CVulkanVideoRendererRecordTestAccess::ClearAcknowledgement(renderer);
  EXPECT_TRUE(runtime->DetachVideoGraph())
      << "the rejected post-ticket path releases its graph pin before returning";
  authority->ClearAll("TEST_COMPLETE");
}

TEST(VulkanVideoRendererAdmissionTokenTest,
     WrongRouteGenerationAndSupersededRuntimeRejectBeforeBackendUse)
{
  ScopedVideoGraphAttachState attachState;
  KODI::RENDERING::VULKAN::TEST::NativeGraphState state;
  auto built = KODI::RENDERING::VULKAN::TEST::BuildGuiOnlyRuntime(
      state, 1, std::nullopt, {64, 36}, nullptr, 2);
  ASSERT_TRUE(built.Succeeded());
  auto runtime = std::shared_ptr<VulkanRuntimeBundle>{std::move(built.bundle)};
  ASSERT_TRUE(runtime->CommitPresentation(nullptr).Succeeded());
  ASSERT_TRUE(runtime->Activate());
  ASSERT_TRUE(runtime->AttachVideoGraph(VideoGraphAttachRequest()).IsAccepted());
  auto* const graph = runtime->VideoGraph();
  ASSERT_NE(graph, nullptr);

  auto authority = std::make_shared<VulkanRuntimeExecutionAuthority>();
  runtime->SetExecutionAuthority(authority);
  auto record = authority->CreateRecord(runtime);
  ASSERT_NE(record, nullptr);
  authority->PublishActive(record);

  KODI::VIDEO::VideoOutputColorState output;
  output.encoding = KODI::VIDEO::OutputEncoding::SDR_BT709;
  output.mode = KODI::VIDEO::VideoOutputMode::SDR;
  output.renderTarget.mode =
      KODI::VIDEO::VideoRenderTargetColorState::TargetMode::LINEAR_COMPOSITION_OUTPUT;
  ASSERT_TRUE(KODI::VIDEO::IsVideoColorOutputStateValid(output));
  auto runtimeToken = std::make_shared<std::atomic_bool>(true);
  VulkanVideoRenderer renderer(*graph, runtimeToken, authority);
  KODI::VIDEO::DirectVideoExecutionAuthorization direct;
  direct.identity = TestIdentity(33);
  direct.handle = TestHandle(9, 33);
  direct.desiredOutput = output;
  direct.rendererGeneration = 1;
  direct.rendererExecutionGeneration = 1;
  const auto execution = KODI::VIDEO::QualifiedVideoExecution::Direct(direct);

  const auto makeAdmission = [&]() {
    KODI::VIDEO::RendererQualifiedExecutionAdmission admission;
    admission.disposition = KODI::VIDEO::RendererQualifiedExecutionDisposition::EXACT_EXECUTION;
    admission.rejection = KODI::VIDEO::RendererQualifiedExecutionRejection::NONE;
    admission.identity = direct.identity;
    admission.handle = direct.handle;
    admission.rendererGeneration = direct.rendererGeneration;
    admission.rendererExecutionGeneration = direct.rendererExecutionGeneration;
    return CVulkanVideoRendererRecordTestAccess::AttachAdmissionContextForTest(
        renderer, execution, std::move(admission), authority->AcquireForOutput(output), output);
  };

  VideoPicture picture;
  picture.identity = direct.identity;
  auto wrongRoute = makeAdmission();
  ASSERT_TRUE(wrongRoute.IsAccepted());
  CVulkanVideoRendererRecordTestAccess::ChangeAdmissionRouteForTest(
      wrongRoute, VulkanRuntimeExecutionAuthority::Route::STAGED_CANDIDATE);
  EXPECT_EQ(renderer.SubmitVideoPicture(picture, direct.handle, execution, std::move(wrongRoute))
                .status,
            RendererSubmissionStatus::STALE_HANDLE);
  EXPECT_FALSE(wrongRoute.backendContext);

  auto wrongGeneration = makeAdmission();
  ASSERT_TRUE(wrongGeneration.IsAccepted());
  CVulkanVideoRendererRecordTestAccess::ChangeAdmissionRuntimeGenerationForTest(
      wrongGeneration, record->RuntimeGeneration() + 1);
  EXPECT_EQ(renderer.SubmitVideoPicture(picture, direct.handle, execution,
                                        std::move(wrongGeneration))
                .status,
            RendererSubmissionStatus::STALE_HANDLE);
  EXPECT_FALSE(wrongGeneration.backendContext);

  auto supersededRuntime = makeAdmission();
  ASSERT_TRUE(supersededRuntime.IsAccepted());
  auto replacementRuntime = std::make_shared<VulkanRuntimeBundle>();
  auto replacementRecord = authority->CreateRecord(replacementRuntime);
  ASSERT_NE(replacementRecord, nullptr);
  authority->PublishActive(replacementRecord);
  EXPECT_EQ(renderer.SubmitVideoPicture(picture, direct.handle, execution,
                                        std::move(supersededRuntime))
                .status,
            RendererSubmissionStatus::STALE_HANDLE);
  EXPECT_FALSE(supersededRuntime.backendContext);

  CVulkanVideoRendererRecordTestAccess::ClearAcknowledgement(renderer);
  EXPECT_TRUE(runtime->DetachVideoGraph());
  authority->ClearAll("TEST_COMPLETE");
}

TEST(VulkanVideoRendererAdmissionTokenTest,
     RuntimeInvalidationAfterAdmissionRejectsAndReleasesTheToken)
{
  ScopedVideoGraphAttachState attachState;
  KODI::RENDERING::VULKAN::TEST::NativeGraphState state;
  auto built = KODI::RENDERING::VULKAN::TEST::BuildGuiOnlyRuntime(
      state, 1, std::nullopt, {64, 36}, nullptr, 2);
  ASSERT_TRUE(built.Succeeded());
  auto runtime = std::shared_ptr<VulkanRuntimeBundle>{std::move(built.bundle)};
  ASSERT_TRUE(runtime->CommitPresentation(nullptr).Succeeded());
  ASSERT_TRUE(runtime->Activate());
  ASSERT_TRUE(runtime->AttachVideoGraph(VideoGraphAttachRequest()).IsAccepted());
  auto* const graph = runtime->VideoGraph();
  ASSERT_NE(graph, nullptr);
  auto authority = std::make_shared<VulkanRuntimeExecutionAuthority>();
  runtime->SetExecutionAuthority(authority);
  auto record = authority->CreateRecord(runtime);
  ASSERT_NE(record, nullptr);
  authority->PublishActive(record);

  KODI::VIDEO::VideoOutputColorState output;
  output.encoding = KODI::VIDEO::OutputEncoding::SDR_BT709;
  output.mode = KODI::VIDEO::VideoOutputMode::SDR;
  output.renderTarget.mode =
      KODI::VIDEO::VideoRenderTargetColorState::TargetMode::LINEAR_COMPOSITION_OUTPUT;
  auto runtimeToken = std::make_shared<std::atomic_bool>(true);
  VulkanVideoRenderer renderer(*graph, runtimeToken, authority);
  KODI::VIDEO::DirectVideoExecutionAuthorization direct;
  direct.identity = TestIdentity(34);
  direct.handle = TestHandle(10, 34);
  direct.desiredOutput = output;
  direct.rendererGeneration = 1;
  direct.rendererExecutionGeneration = 1;
  const auto execution = KODI::VIDEO::QualifiedVideoExecution::Direct(direct);
  KODI::VIDEO::RendererQualifiedExecutionAdmission admission;
  admission.disposition = KODI::VIDEO::RendererQualifiedExecutionDisposition::EXACT_EXECUTION;
  admission.rejection = KODI::VIDEO::RendererQualifiedExecutionRejection::NONE;
  admission.identity = direct.identity;
  admission.handle = direct.handle;
  admission.rendererGeneration = direct.rendererGeneration;
  admission.rendererExecutionGeneration = direct.rendererExecutionGeneration;
  admission = CVulkanVideoRendererRecordTestAccess::AttachAdmissionContextForTest(
      renderer, execution, std::move(admission), authority->AcquireForOutput(output), output);
  ASSERT_TRUE(admission.IsAccepted());

  graph->Invalidate();
  VideoPicture picture;
  picture.identity = direct.identity;
  EXPECT_EQ(renderer.SubmitVideoPicture(picture, direct.handle, execution,
                                        std::move(admission))
                .status,
            RendererSubmissionStatus::STALE_HANDLE);
  EXPECT_FALSE(admission.backendContext);
  CVulkanVideoRendererRecordTestAccess::ClearAcknowledgement(renderer);
  EXPECT_TRUE(runtime->DetachVideoGraph());
  authority->ClearAll("TEST_COMPLETE");
}

TEST(VulkanVideoRendererAdmissionTokenTest,
     RuntimeInvalidationBeforeAdmissionBlocksExecutableSelection)
{
  ScopedVideoGraphAttachState attachState;
  KODI::RENDERING::VULKAN::TEST::NativeGraphState state;
  auto built = KODI::RENDERING::VULKAN::TEST::BuildGuiOnlyRuntime(
      state, 1, std::nullopt, {64, 36}, nullptr, 2);
  ASSERT_TRUE(built.Succeeded());
  auto runtime = std::shared_ptr<VulkanRuntimeBundle>{std::move(built.bundle)};
  ASSERT_TRUE(runtime->CommitPresentation(nullptr).Succeeded());
  ASSERT_TRUE(runtime->Activate());
  ASSERT_TRUE(runtime->AttachVideoGraph(VideoGraphAttachRequest()).IsAccepted());
  auto authority = std::make_shared<VulkanRuntimeExecutionAuthority>();
  runtime->SetExecutionAuthority(authority);
  auto record = authority->CreateRecord(runtime);
  ASSERT_NE(record, nullptr);
  authority->PublishActive(record);

  KODI::VIDEO::VideoOutputColorState output;
  output.encoding = KODI::VIDEO::OutputEncoding::SDR_BT709;
  output.mode = KODI::VIDEO::VideoOutputMode::SDR;
  output.renderTarget.mode =
      KODI::VIDEO::VideoRenderTargetColorState::TargetMode::LINEAR_COMPOSITION_OUTPUT;
  ASSERT_TRUE(authority->AcquireExecutableForOutput(output));

  runtime->VideoGraph()->Invalidate();
  EXPECT_FALSE(authority->AcquireExecutableForOutput(output));
  EXPECT_TRUE(runtime->DetachVideoGraph());
  authority->ClearAll("TEST_COMPLETE");
}

TEST(VulkanVideoRendererRecordTest, RejectsLookupFromAnObsoleteRendererGeneration)
{
  auto token = std::make_shared<std::atomic_bool>(true);
  auto* graph = reinterpret_cast<VulkanRuntimeVideoGraph*>(static_cast<uintptr_t>(1));
  VulkanVideoRenderer renderer(*graph, token);
  const auto handle = TestHandle(5, 14);
  const auto record = CVulkanVideoRendererRecordTestAccess::MakeRecord(
      handle, TestIdentity(6), 11, {}, {}, graph);
  ASSERT_TRUE(CVulkanVideoRendererRecordTestAccess::Insert(renderer, record));
  EXPECT_EQ(CVulkanVideoRendererRecordTestAccess::Find(renderer, handle, 12), nullptr);
  EXPECT_EQ(CVulkanVideoRendererRecordTestAccess::Find(renderer, handle, 11), record);
}

TEST(VulkanVideoRendererRecordTest, PreparationSnapshotSurvivesConcurrentPublicationAndLookup)
{
  auto token = std::make_shared<std::atomic_bool>(true);
  auto* graph = reinterpret_cast<VulkanRuntimeVideoGraph*>(static_cast<uintptr_t>(1));
  VulkanVideoRenderer renderer(*graph, token);
  const auto handle = TestHandle(6, 15);
  const auto record = CVulkanVideoRendererRecordTestAccess::MakeRecord(
      handle, TestIdentity(7), 12, {}, {}, graph);
  ASSERT_TRUE(CVulkanVideoRendererRecordTestAccess::Insert(renderer, record));
  std::barrier start{2};
  std::atomic_bool published{false};
  std::thread writer([&]
  {
    start.arrive_and_wait();
    published.store(CVulkanVideoRendererRecordTestAccess::SetPreparation(record),
                    std::memory_order_release);
  });
  start.arrive_and_wait();
  const auto concurrentPreparation = CVulkanVideoRendererRecordTestAccess::Preparation(record);
  writer.join();
  ASSERT_TRUE(published.load(std::memory_order_acquire));
  const auto finalPreparation = CVulkanVideoRendererRecordTestAccess::Preparation(record);
  ASSERT_TRUE(finalPreparation.has_value());
  EXPECT_EQ(finalPreparation->source, TestIdentity(7));
  EXPECT_EQ(finalPreparation->rendererExecutionGeneration, 12U);
  EXPECT_TRUE(!concurrentPreparation || concurrentPreparation->source == TestIdentity(7));
}

TEST(VulkanVideoRendererRecordTest, OldPreparationRetirementCannotRetireNewerPublication)
{
  KODI::VIDEO::VideoRenderTargetPreparationProducerOwner producer;
  ASSERT_EQ(producer.BeginPhysicalLifetime(4, KODI::VIDEO::OutputEncoding::SDR_BT709).status,
            KODI::VIDEO::OutputPreparationProducerPublicationStatus::PUBLISHED);
  ASSERT_EQ(producer.PublishAvailable(4, KODI::VIDEO::OutputEncoding::SDR_BT709,
                                      KODI::VIDEO::OutputColorRange::FULL, 640, 360).status,
            KODI::VIDEO::OutputPreparationProducerPublicationStatus::PUBLISHED);
  const auto oldSnapshot = producer.GetSnapshot();

  ASSERT_EQ(producer.BeginPhysicalLifetime(5, KODI::VIDEO::OutputEncoding::SDR_BT709).status,
            KODI::VIDEO::OutputPreparationProducerPublicationStatus::PUBLISHED);
  ASSERT_EQ(producer.PublishAvailable(5, KODI::VIDEO::OutputEncoding::SDR_BT709,
                                      KODI::VIDEO::OutputColorRange::FULL, 1280, 720).status,
            KODI::VIDEO::OutputPreparationProducerPublicationStatus::PUBLISHED);
  const auto current = producer.GetSnapshot();

  const auto stale = producer.RetirePhysicalLifetimeIfCurrent(oldSnapshot);
  EXPECT_EQ(stale.status,
            KODI::VIDEO::OutputPreparationProducerPublicationStatus::STALE_SNAPSHOT);
  const auto after = producer.GetSnapshot();
  EXPECT_EQ(after.publicationGeneration, current.publicationGeneration);
  EXPECT_EQ(after.facts, current.facts);
  EXPECT_EQ(after.facts.availability, KODI::VIDEO::OutputPreparationAvailability::AVAILABLE);
}

TEST(VulkanVideoRendererRecordTest,
     WorkerAllocationFailureRetirementAfterNewPublicationIsIgnored)
{
  KODI::VIDEO::VideoRenderTargetPreparationProducerOwner producer;
  ASSERT_EQ(producer.BeginPhysicalLifetime(8, KODI::VIDEO::OutputEncoding::SDR_BT709).status,
            KODI::VIDEO::OutputPreparationProducerPublicationStatus::PUBLISHED);
  ASSERT_EQ(producer.PublishAvailable(8, KODI::VIDEO::OutputEncoding::SDR_BT709,
                                      KODI::VIDEO::OutputColorRange::FULL, 640, 360).status,
            KODI::VIDEO::OutputPreparationProducerPublicationStatus::PUBLISHED);
  const auto workerObserved = producer.GetSnapshot();

  std::promise<KODI::VIDEO::OutputPreparationProducerPublicationResult> retirementPromise;
  auto retirement = retirementPromise.get_future();
  std::promise<void> allowRetirementPromise;
  auto allowRetirement = allowRetirementPromise.get_future();
  std::thread failingWorker([&]
  {
    allowRetirement.wait();
    retirementPromise.set_value(producer.RetirePhysicalLifetimeIfCurrent(workerObserved));
  });

  EXPECT_EQ(producer.BeginPhysicalLifetime(9, KODI::VIDEO::OutputEncoding::SDR_BT709).status,
            KODI::VIDEO::OutputPreparationProducerPublicationStatus::PUBLISHED);
  EXPECT_EQ(producer.PublishAvailable(9, KODI::VIDEO::OutputEncoding::SDR_BT709,
                                      KODI::VIDEO::OutputColorRange::FULL, 1920, 1080).status,
            KODI::VIDEO::OutputPreparationProducerPublicationStatus::PUBLISHED);
  const auto current = producer.GetSnapshot();
  allowRetirementPromise.set_value();
  const auto stale = retirement.get();
  failingWorker.join();

  EXPECT_EQ(stale.status,
            KODI::VIDEO::OutputPreparationProducerPublicationStatus::STALE_SNAPSHOT);
  const auto after = producer.GetSnapshot();
  EXPECT_EQ(after.publicationGeneration, current.publicationGeneration);
  EXPECT_EQ(after.facts, current.facts);
}

TEST(VulkanVideoRendererRecordTest,
     LateWorkerFailureCannotRetireNewRendererPreparationPublication)
{
  auto token = std::make_shared<std::atomic_bool>(true);
  auto* graph = reinterpret_cast<VulkanRuntimeVideoGraph*>(static_cast<uintptr_t>(1));
  VulkanVideoRenderer renderer(*graph, token);
  const auto oldIdentity = CVulkanVideoRendererRecordTestAccess::PublishPreparation(
      renderer, graph, 18, 1, 1, 1, TestIdentity(10), 15, 18, 640);
  ASSERT_NE(oldIdentity.producerPublicationGeneration, 0U);

  std::promise<void> allowWorkerRetirementPromise;
  auto allowWorkerRetirement = allowWorkerRetirementPromise.get_future();
  std::promise<void> workerFinishedPromise;
  auto workerFinished = workerFinishedPromise.get_future();
  std::thread failingWorker([&]
  {
    allowWorkerRetirement.wait();
    CVulkanVideoRendererRecordTestAccess::RetirePreparationIfCurrent(renderer, oldIdentity);
    workerFinishedPromise.set_value();
  });

  const auto newIdentity = CVulkanVideoRendererRecordTestAccess::PublishPreparation(
      renderer, graph, 19, 2, 2, 2, TestIdentity(11), 15, 19, 1920);
  EXPECT_NE(newIdentity.producerPublicationGeneration, 0U);
  allowWorkerRetirementPromise.set_value();
  workerFinished.wait();
  failingWorker.join();

  const auto snapshot = renderer.GetOutputPreparationRenderTargetSnapshot();
  EXPECT_EQ(snapshot.publicationGeneration, newIdentity.producerPublicationGeneration);
  EXPECT_EQ(snapshot.facts.executionContextGeneration, 19U);
  EXPECT_EQ(snapshot.facts.allocationWidth, 1920U);
  EXPECT_EQ(snapshot.facts.availability,
            KODI::VIDEO::OutputPreparationAvailability::AVAILABLE);
}

TEST(VulkanVideoRendererRecordTest, PendingOrFailedReleaseCannotDropExecutionRecord)
{
  auto token = std::make_shared<std::atomic_bool>(true);
  auto* graph = reinterpret_cast<VulkanRuntimeVideoGraph*>(static_cast<uintptr_t>(1));
  VulkanVideoRenderer renderer(*graph, token);
  const auto handle = TestHandle(7, 16);
  const auto record = CVulkanVideoRendererRecordTestAccess::MakeRecord(
      handle, TestIdentity(8), 13, {}, {}, graph);
  ASSERT_TRUE(CVulkanVideoRendererRecordTestAccess::Insert(renderer, record));

  EXPECT_EQ(CVulkanVideoRendererRecordTestAccess::RemoveAfterRelease(
                renderer, handle, record, RendererReleaseStatus::PENDING), nullptr);
  EXPECT_EQ(CVulkanVideoRendererRecordTestAccess::RemoveAfterRelease(
                renderer, handle, record, RendererReleaseStatus::SYNC_ERROR), nullptr);
  EXPECT_EQ(CVulkanVideoRendererRecordTestAccess::Find(renderer, handle), record);
  EXPECT_EQ(CVulkanVideoRendererRecordTestAccess::RemoveAfterRelease(
                renderer, handle, record, RendererReleaseStatus::RELEASED), record);
  EXPECT_EQ(CVulkanVideoRendererRecordTestAccess::Find(renderer, handle), nullptr);
}

TEST(VulkanVideoRendererRecordTest, DuplicateSubmissionAndTeardownKeepExactRecordLifetime)
{
  auto token = std::make_shared<std::atomic_bool>(true);
  auto* graph = reinterpret_cast<VulkanRuntimeVideoGraph*>(static_cast<uintptr_t>(1));
  VulkanVideoRenderer renderer(*graph, token);
  const auto handle = TestHandle(8, 17);
  KODI::VIDEO::VideoPresentationWorkTicket ticket;
  ticket.identity = {3, 44};
  ticket.source = TestIdentity(9);
  ticket.handle = handle;
  ticket.rendererExecutionGeneration = 14;
  ticket.runtimeGeneration = 17;
  const auto record = CVulkanVideoRendererRecordTestAccess::MakeRecord(
      handle, TestIdentity(9), 14, ticket, {}, graph, 17);
  ASSERT_TRUE(CVulkanVideoRendererRecordTestAccess::Insert(renderer, record));
  EXPECT_FALSE(CVulkanVideoRendererRecordTestAccess::Insert(renderer, record));
  EXPECT_EQ(CVulkanVideoRendererRecordTestAccess::TicketValue(record), 44U);
  ASSERT_TRUE(CVulkanVideoRendererRecordTestAccess::SetPreparation(record));

  renderer.UnInit();
  EXPECT_EQ(CVulkanVideoRendererRecordTestAccess::Find(renderer, handle), record);
  EXPECT_FALSE(CVulkanVideoRendererRecordTestAccess::Preparation(record).has_value());
  EXPECT_EQ(CVulkanVideoRendererRecordTestAccess::RemoveAfterRelease(
                renderer, handle, record, RendererReleaseStatus::RELEASED), record);
}
