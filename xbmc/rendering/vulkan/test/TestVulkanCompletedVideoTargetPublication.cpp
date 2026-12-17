#include "rendering/vulkan/VulkanCompletedVideoTargetPublication.h"
#include "rendering/vulkan/VulkanRuntimeFrameCoordinator.h"
#include "rendering/vulkan/test/VulkanCompletedVideoTargetPublicationTestAccess.h"

#include <algorithm>

#include <gtest/gtest.h>

using namespace KODI::RENDERING;
using namespace KODI::RENDERING::VULKAN;
using namespace KODI::VIDEO;
using namespace KODI::VIDEO::LIBPLACEBO;

namespace
{
const VkPhysicalDevice Physical = reinterpret_cast<VkPhysicalDevice>(0x11);
const VkDevice DeviceHandle = reinterpret_cast<VkDevice>(0x21);
const VkImage Image = reinterpret_cast<VkImage>(0x31);
const VkDeviceMemory Memory = reinterpret_cast<VkDeviceMemory>(0x41);
const VkImageView View = reinterpret_cast<VkImageView>(0x51);
const VkSemaphore Marker = reinterpret_cast<VkSemaphore>(0x71);

GraphicsExecutionContextIdentity Context()
{
  return {GraphicsBackendType::VULKAN, GraphicsPhysicalDeviceIdentity{13}, 7};
}

struct State
{
  VkPhysicalDeviceMemoryProperties memory{};
  VkImageFormatProperties format{{8192, 8192, 1}, 1, 1, VK_SAMPLE_COUNT_1_BIT, 0};
  VkMemoryRequirements requirements{4096, 256, 1};
  pl_fmt_t wrappedFormat{};
  pl_tex_t wrappedTexture{};
  uint64_t counter{};
  uintptr_t imageCount{};
  uintptr_t memoryCount{};
  uintptr_t viewCount{};
};

State* state{};
VKAPI_ATTR VkResult VKAPI_CALL GetFormat(VkPhysicalDevice, VkFormat, VkImageType, VkImageTiling,
                                          VkImageUsageFlags, VkImageCreateFlags,
                                          VkImageFormatProperties* properties)
{
  *properties = state->format;
  return VK_SUCCESS;
}
VKAPI_ATTR void VKAPI_CALL GetMemory(VkPhysicalDevice, VkPhysicalDeviceMemoryProperties* properties)
{
  *properties = state->memory;
}
VKAPI_ATTR VkResult VKAPI_CALL CreateImage(VkDevice, const VkImageCreateInfo*,
                                            const VkAllocationCallbacks*, VkImage* image)
{
  *image = reinterpret_cast<VkImage>(uintptr_t{0x31} + state->imageCount++);
  return VK_SUCCESS;
}
VKAPI_ATTR void VKAPI_CALL DestroyImage(VkDevice, VkImage, const VkAllocationCallbacks*) {}
VKAPI_ATTR void VKAPI_CALL GetRequirements(VkDevice, VkImage, VkMemoryRequirements* requirements)
{
  *requirements = state->requirements;
}
VKAPI_ATTR VkResult VKAPI_CALL Allocate(VkDevice, const VkMemoryAllocateInfo*,
                                         const VkAllocationCallbacks*, VkDeviceMemory* memory)
{
  *memory = reinterpret_cast<VkDeviceMemory>(uintptr_t{0x41} + state->memoryCount++);
  return VK_SUCCESS;
}
VKAPI_ATTR void VKAPI_CALL Free(VkDevice, VkDeviceMemory, const VkAllocationCallbacks*) {}
VKAPI_ATTR VkResult VKAPI_CALL Bind(VkDevice, VkImage, VkDeviceMemory, VkDeviceSize)
{
  return VK_SUCCESS;
}
VKAPI_ATTR VkResult VKAPI_CALL CreateView(VkDevice, const VkImageViewCreateInfo*,
                                           const VkAllocationCallbacks*, VkImageView* view)
{
  *view = reinterpret_cast<VkImageView>(uintptr_t{0x51} + state->viewCount++);
  return VK_SUCCESS;
}
VKAPI_ATTR void VKAPI_CALL DestroyView(VkDevice, VkImageView, const VkAllocationCallbacks*) {}

VulkanOwnedImageNativeApi ImageApi()
{
  return {GetFormat, GetMemory, CreateImage, DestroyImage, GetRequirements, Allocate, Free,
          Bind, CreateView, DestroyView};
}
pl_tex Wrap(pl_gpu, const pl_vulkan_wrap_params* params)
{
  state->wrappedFormat = {};
  state->wrappedFormat.type = PL_FMT_FLOAT;
  state->wrappedFormat.num_components = 4;
  state->wrappedFormat.num_planes = 0;
  state->wrappedFormat.component_depth[0] = 16;
  state->wrappedFormat.component_depth[1] = 16;
  state->wrappedFormat.component_depth[2] = 16;
  state->wrappedFormat.component_depth[3] = 16;
  state->wrappedFormat.sample_order[0] = 0;
  state->wrappedFormat.sample_order[1] = 1;
  state->wrappedFormat.sample_order[2] = 2;
  state->wrappedFormat.sample_order[3] = 3;
  state->wrappedFormat.caps =
      static_cast<pl_fmt_caps>(PL_FMT_CAP_RENDERABLE | PL_FMT_CAP_SAMPLEABLE);

  state->wrappedTexture = {};
  state->wrappedTexture.params.w = params->width;
  state->wrappedTexture.params.h = params->height;
  state->wrappedTexture.params.format = &state->wrappedFormat;
  state->wrappedTexture.params.renderable = true;
  state->wrappedTexture.params.sampleable = true;
  return &state->wrappedTexture;
}
void DestroyTexture(pl_gpu, pl_tex* texture) { *texture = nullptr; }
void Release(pl_gpu, const pl_vulkan_release_params*) {}
bool Hold(pl_gpu, const pl_vulkan_hold_params* params)
{
  *params->out_layout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
  return true;
}

VKAPI_ATTR VkResult VKAPI_CALL CreateSemaphore(VkDevice, const VkSemaphoreCreateInfo*,
                                                 const VkAllocationCallbacks*, VkSemaphore* semaphore)
{
  *semaphore = Marker;
  return VK_SUCCESS;
}
VKAPI_ATTR void VKAPI_CALL DestroySemaphore(VkDevice, VkSemaphore, const VkAllocationCallbacks*) {}
VKAPI_ATTR VkResult VKAPI_CALL SubmitMarker(VkQueue, uint32_t, const VkSubmitInfo*, VkFence)
{
  return VK_SUCCESS;
}
VKAPI_ATTR VkResult VKAPI_CALL GetCounter(VkDevice, VkSemaphore, uint64_t* value)
{
  *value = state->counter;
  return VK_SUCCESS;
}

VulkanCompletionApi CompletionApi()
{
  return {CreateSemaphore, DestroySemaphore, SubmitMarker, GetCounter};
}

std::unique_ptr<VulkanDevice> MakeDevice()
{
  return std::make_unique<VulkanDevice>(nullptr, Physical, DeviceHandle, nullptr, 2, 2,
                                        reinterpret_cast<VkQueue>(0x81),
                                        reinterpret_cast<VkQueue>(0x81), Context());
}

LibplaceboBackendSnapshot Backend()
{
  static pl_log_t log;
  static pl_gpu_t gpu;
  return {&log, &gpu, Context(), {}, true,
          {LibplaceboExecutionDomainKind::EXPLICIT_DEVICE_QUEUE, 7}};
}

struct Fixture
{
  State stateValue;
  std::unique_ptr<VulkanDevice> device{MakeDevice()};
  VulkanLibplaceboRenderTargetApi api{ImageApi(), Wrap, DestroyTexture, Release, Hold};
  CVulkanLibplaceboRenderTargetProvider provider{*device, api};
  CLibplaceboIsolatedTargetPool pool{2};
  RendererSlotHandle slot{0, 1};
  VideoPictureIdentity source{1, 2, 3};
  PresentationResourceLease resource{PresentationResourceLease::Primary({0, 1})};

  Fixture()
  {
    stateValue.memory.memoryTypeCount = 1;
    stateValue.memory.memoryTypes[0].propertyFlags = VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT;
    state = &stateValue;
  }
  ~Fixture() { state = nullptr; }

  std::unique_ptr<LibplaceboRenderTargetResource> MakeTarget(uint32_t width = 16,
                                                             uint32_t height = 16)
  {
    auto result = provider.Create(
        Backend(), {Context(), width, height,
                    KODI::VIDEO::LIBPLACEBO::LibplaceboRenderTargetFormat::FLOAT_RGBA_16});
    return result.status == LibplaceboRenderTargetStatus::SUCCESS ? std::move(result.target)
                                                                    : nullptr;
  }

  std::unique_ptr<VulkanCompletionAuthority> MakeCompletion()
  {
    auto completion = std::make_unique<VulkanCompletionAuthority>(
        DeviceHandle, device->QueueAuthority(), Context(), VulkanQueueCoordinate{2, 0}, UINT64_MAX,
        CompletionApi());
    if (completion->Initialize() != VulkanCompletionCreateStatus::SUCCESS)
      return {};
    return completion;
  }
};

VulkanCompletedVideoTargetCandidate Candidate(Fixture& fixture,
                                               LibplaceboRenderTargetResource& target,
                                               RendererWorkIdentity work,
                                               VideoPictureIdentity source = {1, 2, 3})
{
  const auto content = target.CurrentContent()->identity;
  auto* physical = GetVulkanLibplaceboRenderTargetPhysicalResource(target);
  return {source,
          work,
          content,
          Context(),
          target.Descriptor().identity.targetGeneration,
          physical->ImageGeneration(),
          {Context(), {2, 0}, Marker, 9},
          {GuiColorModel::RGB, GuiColorPrimaries::BT709, GuiColorTransfer::LINEAR,
           GuiColorDomainQualification::QUALIFIED},
          true,
          true,
          LinearSignalEnvelope::Unknown(
              {GuiColorModel::RGB, GuiColorPrimaries::BT709, GuiColorTransfer::LINEAR,
               GuiColorDomainQualification::QUALIFIED},
              target.Descriptor().identity.targetGeneration),
          {},
          std::nullopt};
}

void Complete(Fixture& fixture, LibplaceboRenderTargetResource& target,
              const RendererWorkIdentity& work,
              VideoPictureIdentity source = {1, 2, 3})
{
  const auto content = RenderTargetContentIdentity{target.Descriptor().identity, work, 4};
  ASSERT_EQ(target.ReserveContent(content, source, Context()),
            LibplaceboRenderTargetStatus::SUCCESS);
  ASSERT_EQ(target.CommitContent(content, Context()), LibplaceboRenderTargetStatus::SUCCESS);
  ASSERT_EQ(target.RegisterWork(work, content, source, Context()),
            LibplaceboRenderTargetStatus::SUCCESS);
  ASSERT_EQ(target.MarkContentSubmission(content, true, Context()),
            LibplaceboRenderTargetStatus::SUCCESS);
  ASSERT_EQ(target.ReconcileWork({Context(), work, RendererCompletionState::COMPLETE}),
            LibplaceboRenderTargetStatus::SUCCESS);
  auto* physical = GetVulkanLibplaceboRenderTargetPhysicalResource(target);
  ASSERT_TRUE(physical->ReleaseToLibplacebo(Context(), target.Descriptor().identity.targetGeneration,
                                            physical->ImageGeneration()));
  VkImageLayout layout{};
  ASSERT_TRUE(physical->HoldFromLibplacebo(Context(), target.Descriptor().identity.targetGeneration,
                                           physical->ImageGeneration(), Marker, 1, layout));
  physical->MarkCompletion();
}

VideoPresentationWorkTicket Ticket(Fixture& fixture)
{
  PresentationTargetIdentity target{
      {1}, {1},
      {OutputSurfaceEncoding::SDR, OutputColorPrimaries::BT709,
       OutputColorTransfer::SDR, OutputColorRange::FULL, OutputEncoding::SDR_BT709},
      {PresentationTargetComponentModel::RGB,
       PresentationTargetPrecisionRequirement::UNKNOWN,
       PresentationTargetAlphaRequirement::UNKNOWN}};
  VideoPresentationWorkTicket ticket;
  ticket.identity = {1, 1};
  ticket.source = fixture.source;
  ticket.handle = {static_cast<int>(fixture.slot.index), fixture.slot.generation};
  ticket.timelineGeneration = fixture.source.timelineGeneration;
  ticket.schedulerLifecycleGeneration = 1;
  ticket.rendererLifecycleGeneration = 1;
  ticket.rendererExecutionGeneration = 1;
  ticket.runtimeOwnerIdentity = 1;
  ticket.runtimeGeneration = 1;
  ticket.executionContextGeneration = Context().contextGeneration;
  ticket.presentationTargetGeneration = 1;
  ticket.presentationTargetIdentity = target;
  ticket.outputPolicyAuthorityIdentity = 1;
  ticket.outputPolicyGeneration = 1;
  ticket.rendererPolicyGeneration = 1;
  ticket.displayPolicyGeneration = 1;
  ticket.settingsPolicyGeneration = 1;
  return ticket;
}

VideoPresentationPreparationSnapshot PreparationSnapshot(Fixture& fixture)
{
  VideoPresentationPreparationSnapshot snapshot;
  snapshot.workTicket = Ticket(fixture);
  VideoSourceGeometry source;
  source.frame = fixture.source;
  source.layout.kind = VideoSourceLayoutKind::UNKNOWN;
  source.layout.decodedWidth = 16;
  source.layout.decodedHeight = 16;
  source.layout.visibleWidth = 16;
  source.layout.visibleHeight = 16;
  source.layout.codedWidth = 16;
  source.layout.codedHeight = 16;
  source.orientationOrigin = VideoSourceFactOrigin::FRAME;
  VideoSemanticGeometrySnapshot semantic;
  semantic.source = {0.0, 0.0, 1.0, 1.0};
  semantic.destination = {0.0, 0.0, 16.0, 16.0};
  semantic.view = semantic.destination;
  semantic.identity = {1};
  const auto geometry = MakeVideoPresentationGeometryPublication(source, semantic);
  if (geometry)
    snapshot.geometry = *geometry;
  return snapshot;
}
} // namespace

TEST(VulkanCompletedVideoTargetPublicationTest, PublishesExactPoolTargetAndIsIdempotent)
{
  Fixture fixture;
  const auto reservation = fixture.pool.Reserve(fixture.slot, fixture.source, {},
                                                [&] { return fixture.MakeTarget(); });
  ASSERT_TRUE(reservation.IsAccepted());
  const RendererWorkIdentity work{fixture.slot, fixture.resource, 9, {}};
  ASSERT_TRUE(fixture.pool.Commit(reservation, work));
  Complete(fixture, *reservation.target, work);

  VulkanCompletedVideoTargetPublication publication;
  auto candidate = Candidate(fixture, *reservation.target, work);
  candidate.qualifiedRpuRenderInputAttached = true;
  EXPECT_EQ(publication.Publish(fixture.pool, *reservation.target, candidate,
                                VideoSourceLifetimeIdentity::FromPicture(fixture.source)),
            VulkanCompletedVideoTargetPublicationStatus::SUCCESS);
  ASSERT_TRUE(publication.Current());
  EXPECT_EQ(publication.Current()->image, Image);
  EXPECT_EQ(publication.Current()->consumerImageView, View);
  EXPECT_EQ(publication.Current()->consumerLayout, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
  ASSERT_TRUE(publication.Current()->qualifiedRpuRenderInputAttached.has_value());
  EXPECT_TRUE(*publication.Current()->qualifiedRpuRenderInputAttached);
  EXPECT_EQ(publication.Publish(fixture.pool, *reservation.target, candidate,
                                VideoSourceLifetimeIdentity::FromPicture(fixture.source)),
            VulkanCompletedVideoTargetPublicationStatus::ALREADY_CURRENT);
  EXPECT_EQ(fixture.pool.Reserve({1, 2}, {1, 3, 3}, {}, [&] { return fixture.MakeTarget(); }).status,
            IsolatedTargetReservationStatus::ACCEPTED);
  publication.Invalidate();
  EXPECT_FALSE(publication.Current());
}

TEST(VulkanCompletedVideoTargetPublicationTest,
     CompletedEightKTargetFindsExactSourceAndMapsCanonicallyToFourKDrawable)
{
  Fixture fixture;
  constexpr uint32_t sourceWidth = 7680;
  constexpr uint32_t sourceHeight = 4320;
  constexpr uint32_t drawableWidth = 3840;
  constexpr uint32_t drawableHeight = 2161;
  fixture.stateValue.requirements.size =
      static_cast<VkDeviceSize>(sourceWidth) * sourceHeight * 8;

  const auto reservation = fixture.pool.Reserve(
      fixture.slot, fixture.source, {}, [&] { return fixture.MakeTarget(sourceWidth, sourceHeight); });
  ASSERT_TRUE(reservation.IsAccepted());
  const RendererWorkIdentity work{fixture.slot, fixture.resource, 32, {}};
  ASSERT_TRUE(fixture.pool.Commit(reservation, work));
  Complete(fixture, *reservation.target, work);

  VulkanCompletedVideoTargetPublication publication;
  const auto candidate = Candidate(fixture, *reservation.target, work);
  ASSERT_EQ(publication.Publish(fixture.pool, *reservation.target, candidate,
                                VideoSourceLifetimeIdentity::FromPicture(fixture.source)),
            VulkanCompletedVideoTargetPublicationStatus::SUCCESS);
  const auto* exact = publication.FindExact(fixture.source);
  ASSERT_NE(exact, nullptr);
  ASSERT_TRUE(exact->IsStructurallyValid());
  EXPECT_EQ(exact->source, fixture.source);
  EXPECT_EQ(exact->extent.width, sourceWidth);
  EXPECT_EQ(exact->extent.height, sourceHeight);
  EXPECT_EQ(exact->targetGeneration, reservation.target->Descriptor().identity.targetGeneration);
  EXPECT_EQ(exact->imageGeneration,
            GetVulkanLibplaceboRenderTargetPhysicalResource(*reservation.target)->ImageGeneration());

  VideoSourceGeometry sourceGeometry;
  sourceGeometry.frame = fixture.source;
  sourceGeometry.layout.kind = VideoSourceLayoutKind::PLATFORM_OPAQUE;
  sourceGeometry.layout.decodedWidth = sourceWidth;
  sourceGeometry.layout.decodedHeight = sourceHeight;
  sourceGeometry.layout.visibleWidth = sourceWidth;
  sourceGeometry.layout.visibleHeight = sourceHeight;
  sourceGeometry.layout.codedWidth = sourceWidth;
  sourceGeometry.layout.codedHeight = sourceHeight;
  sourceGeometry.sampleAspectRatio = {1, 1, VideoSourceFactOrigin::CODEC};
  sourceGeometry.orientationOrigin = VideoSourceFactOrigin::DEFAULTED;
  const VideoSemanticGeometrySnapshot semantic{
      {0.0, 0.0, sourceWidth, sourceHeight},
      {0.0, 0.0, drawableWidth, drawableHeight},
      {0.0, 0.0, drawableWidth, drawableHeight},
      VideoQuarterTurn::DEG_0,
      VideoSpatialWarp::LINEAR,
      {9}};
  const auto geometryPublication =
      MakeVideoPresentationGeometryPublication(sourceGeometry, semantic);
  ASSERT_TRUE(geometryPublication);

  auto workTicket = Ticket(fixture);
  auto targetIdentity = workTicket.presentationTargetIdentity;
  targetIdentity.drawable.value = 3;
  workTicket.presentationTargetIdentity = targetIdentity;
  workTicket.presentationTargetGeneration = 6;
  ASSERT_TRUE(workTicket.IsValid());
  const CompositionResourceGeometry resource{
      {exact->targetGeneration, exact->imageGeneration}, {exact->extent.width, exact->extent.height}};

  const auto resolved = ResolveVulkanRuntimeVideoFrame(
      *geometryPublication, workTicket.rendererExecutionGeneration, workTicket.runtimeGeneration,
      targetIdentity, PresentationTargetGeneration{6}, {drawableWidth, drawableHeight}, resource,
      workTicket);
  ASSERT_TRUE(resolved);
  EXPECT_TRUE(resolved->IsValid());
  EXPECT_EQ(resolved->source, fixture.source);
  ASSERT_TRUE(resolved->geometry);
  EXPECT_EQ(resolved->geometry->compositionResourceExtent,
            (PixelExtent{sourceWidth, sourceHeight}));
  EXPECT_EQ(resolved->geometry->targetExtent, (PixelExtent{drawableWidth, drawableHeight}));
  EXPECT_EQ(resolved->geometry->compositionResourceIdentity.targetGeneration,
            exact->targetGeneration);
  EXPECT_EQ(resolved->geometry->compositionResourceIdentity.imageGeneration,
            exact->imageGeneration);
  EXPECT_EQ(resolved->geometry->targetIdentity, targetIdentity);
  EXPECT_EQ(resolved->geometry->targetGeneration, (PresentationTargetGeneration{6}));
  EXPECT_EQ(resolved->placement.source.width, static_cast<float>(sourceWidth));
  EXPECT_EQ(resolved->placement.source.height, static_cast<float>(sourceHeight));
  EXPECT_EQ(resolved->placement.destination.width, static_cast<float>(drawableWidth));
  EXPECT_EQ(resolved->placement.destination.height, static_cast<float>(drawableHeight));

  auto wrongSource = fixture.source;
  ++wrongSource.sequence;
  EXPECT_EQ(publication.FindExact(wrongSource), nullptr);
  auto wrongSourceTicket = workTicket;
  ++wrongSourceTicket.source.sequence;
  EXPECT_FALSE(ResolveVulkanRuntimeVideoFrame(
      *geometryPublication, workTicket.rendererExecutionGeneration, workTicket.runtimeGeneration,
      targetIdentity, PresentationTargetGeneration{6}, {drawableWidth, drawableHeight}, resource,
      wrongSourceTicket));

  auto wrongResourceExtent = resource;
  --wrongResourceExtent.extent.height;
  EXPECT_FALSE(ResolveVulkanRuntimeVideoFrame(
      *geometryPublication, workTicket.rendererExecutionGeneration, workTicket.runtimeGeneration,
      targetIdentity, PresentationTargetGeneration{6}, {drawableWidth, drawableHeight},
      wrongResourceExtent, workTicket));

  auto wrongTargetIdentity = targetIdentity;
  ++wrongTargetIdentity.drawable.value;
  EXPECT_FALSE(ResolveVulkanRuntimeVideoFrame(
      *geometryPublication, workTicket.rendererExecutionGeneration, workTicket.runtimeGeneration,
      wrongTargetIdentity, PresentationTargetGeneration{6}, {drawableWidth, drawableHeight},
      resource, workTicket));
  EXPECT_FALSE(ResolveVulkanRuntimeVideoFrame(
      *geometryPublication, workTicket.rendererExecutionGeneration, workTicket.runtimeGeneration,
      targetIdentity, PresentationTargetGeneration{7}, {drawableWidth, drawableHeight}, resource,
      workTicket));
}

TEST(VulkanCompletedVideoTargetPublicationTest,
     RetiresEachRetainedOutputThroughItsExactOwningPool)
{
  Fixture fixture;
  CLibplaceboIsolatedTargetPool poolA{1};
  CLibplaceboIsolatedTargetPool poolB{1};
  const VideoPictureIdentity sourceA{2, 527, 3};
  const VideoPictureIdentity sourceB{2, 528, 3};
  const RendererSlotHandle slotA{0, 264};
  const RendererSlotHandle slotB{1, 264};
  const auto resourceA = PresentationResourceLease::Primary({0, 1});
  const auto resourceB = PresentationResourceLease::Primary({1, 1});

  const auto reservationA = poolA.Reserve(slotA, sourceA, {}, [&] { return fixture.MakeTarget(); });
  ASSERT_TRUE(reservationA.IsAccepted());
  const RendererWorkIdentity workA{slotA, resourceA, 527, {}};
  ASSERT_TRUE(poolA.Commit(reservationA, workA));
  Complete(fixture, *reservationA.target, workA, sourceA);

  const auto reservationB = poolB.Reserve(slotB, sourceB, {}, [&] { return fixture.MakeTarget(); });
  ASSERT_TRUE(reservationB.IsAccepted());
  const RendererWorkIdentity workB{slotB, resourceB, 528, {}};
  ASSERT_TRUE(poolB.Commit(reservationB, workB));
  Complete(fixture, *reservationB.target, workB, sourceB);

  VulkanCompletedVideoTargetPublication publication;
  ASSERT_EQ(publication.Publish(poolA, *reservationA.target,
                                Candidate(fixture, *reservationA.target, workA, sourceA),
                                VideoSourceLifetimeIdentity::FromPicture(sourceA)),
            VulkanCompletedVideoTargetPublicationStatus::SUCCESS);
  ASSERT_EQ(publication.Publish(poolB, *reservationB.target,
                                Candidate(fixture, *reservationB.target, workB, sourceB),
                                VideoSourceLifetimeIdentity::FromPicture(sourceB)),
            VulkanCompletedVideoTargetPublicationStatus::SUCCESS);

  ASSERT_TRUE(publication.RetireSource(sourceA));
  poolA.Reclaim(Context());
  poolB.Reclaim(Context());

  EXPECT_EQ(poolA.Find(workA), nullptr)
      << "source A's retained publication must release its own pool after retirement";
  EXPECT_EQ(poolB.Find(workB), reservationB.target)
      << "retiring A must not release the newer publication in pool B";
  EXPECT_TRUE(publication.Current());
  ASSERT_EQ(publication.Current()->source, sourceB);
}

TEST(VulkanCompletedVideoTargetPublicationTest,
     RetainsAndResolvesBothBobOutputsForOneExactSource)
{
  Fixture fixture;
  const auto source = fixture.source;
  const auto sourceScan = MakeVideoSourceScanStateFromFrame(true, true);
  const auto qualification = MakeVideoFieldProcessingRequirement(
      sourceScan, MakeVideoExecutionScanStateFromSource(sourceScan),
      MakeVideoSourceTemporalState(25, 1, false, false, 0),
      VideoScanDeinterlaceIntent::RENDER_BOB, source, 2'000'000);
  const auto field0 = MakeVideoFieldOutputOperationIdentity(qualification, source, 17, 23, 0);
  const auto field1 = MakeVideoFieldOutputOperationIdentity(qualification, source, 17, 23, 1);
  ASSERT_TRUE(field0);
  ASSERT_TRUE(field1);
  ASSERT_NE(*field0, *field1);

  const auto realizationFor = [](const VideoFieldOutputOperationIdentity& operation,
                                 RendererFieldPass pass)
  {
    return RendererFieldRealizationIdentity{
        operation.sample.IsTopField() ? RendererFieldSelection::TOP
                                      : RendererFieldSelection::BOTTOM,
        pass, operation};
  };
  const auto realization0 = realizationFor(*field0, RendererFieldPass::FIELD0);
  const auto realization1 = realizationFor(*field1, RendererFieldPass::FIELD1);
  ASSERT_TRUE(realization0.IsQualifiedOutputOperationValid());
  ASSERT_TRUE(realization1.IsQualifiedOutputOperationValid());

  const auto reservation0 = fixture.pool.Reserve(
      fixture.slot, source, realization0, [&] { return fixture.MakeTarget(); });
  ASSERT_TRUE(reservation0.IsAccepted());
  const RendererWorkIdentity work0{fixture.slot, fixture.resource, 41, realization0};
  ASSERT_TRUE(fixture.pool.Commit(reservation0, work0));
  Complete(fixture, *reservation0.target, work0, source);

  const auto reservation1 = fixture.pool.Reserve(
      fixture.slot, source, realization1, [&] { return fixture.MakeTarget(); });
  ASSERT_TRUE(reservation1.IsAccepted());
  const RendererWorkIdentity work1{fixture.slot, fixture.resource, 42, realization1};
  ASSERT_TRUE(fixture.pool.Commit(reservation1, work1));
  Complete(fixture, *reservation1.target, work1, source);

  VulkanCompletedVideoTargetPublication publication;
  auto ticket = Ticket(fixture);
  ticket.rendererExecutionGeneration = 17;
  ticket.runtimeGeneration = 23;
  auto candidate0 = Candidate(fixture, *reservation0.target, work0, source);
  candidate0.workTicket = ticket;
  auto candidate1 = Candidate(fixture, *reservation1.target, work1, source);
  candidate1.workTicket = ticket;
  ASSERT_EQ(publication.Publish(fixture.pool, *reservation0.target,
                                candidate0,
                                VideoSourceLifetimeIdentity::FromPicture(source)),
            VulkanCompletedVideoTargetPublicationStatus::SUCCESS);
  ASSERT_EQ(publication.Publish(fixture.pool, *reservation1.target,
                                candidate1,
                                VideoSourceLifetimeIdentity::FromPicture(source)),
            VulkanCompletedVideoTargetPublicationStatus::SUCCESS);

  const auto* exact0 = publication.FindExact(source, *field0);
  const auto* exact1 = publication.FindExact(source, *field1);
  ASSERT_NE(exact0, nullptr);
  ASSERT_NE(exact1, nullptr);
  EXPECT_NE(exact0, exact1);
  EXPECT_EQ(exact0->fieldOutputOperation, field0);
  EXPECT_EQ(exact1->fieldOutputOperation, field1);
  EXPECT_EQ(exact0->source, source);
  EXPECT_EQ(exact1->source, source);
  EXPECT_NE(exact0->targetGeneration, exact1->targetGeneration);
  EXPECT_NE(exact0->imageGeneration, exact1->imageGeneration);
  EXPECT_NE(exact0->image, exact1->image);
  EXPECT_EQ(publication.FindExact(source), nullptr)
      << "source-only consumers must not choose either of two field outputs implicitly";
  EXPECT_TRUE(exact0->IsCurrentFor(Context(), *field0, exact0->targetGeneration,
                                   exact0->imageGeneration));
  EXPECT_FALSE(exact0->IsCurrentFor(Context(), *field1, exact0->targetGeneration,
                                    exact0->imageGeneration));
  EXPECT_FALSE(exact0->IsCurrentFor(Context(), *field0, exact0->targetGeneration + 1,
                                    exact0->imageGeneration));
  EXPECT_FALSE(exact0->IsCurrentFor(Context(), *field0, exact0->targetGeneration,
                                    exact0->imageGeneration + 1));
  EXPECT_FALSE(exact0->IsCurrentFor(Context(), source, exact0->targetGeneration,
                                    exact0->imageGeneration));
  const auto field0Snapshot = publication.ObserveExact(source, *field0, 23, 17);
  ASSERT_TRUE(field0Snapshot);
  EXPECT_TRUE(field0Snapshot->IsCurrentFor(Context(), *field0,
                                           exact0->targetGeneration, exact0->imageGeneration));
  EXPECT_TRUE(field0Snapshot->IsCurrentFor(Context(), source, field0,
                                           exact0->targetGeneration, exact0->imageGeneration))
      << "the shared runtime-handoff predicate must admit the exact Bob operation";
  EXPECT_FALSE(field0Snapshot->IsCurrentFor(Context(), source,
                                            exact0->targetGeneration, exact0->imageGeneration));
  EXPECT_FALSE(field0Snapshot->IsCurrentFor(Context(), source, std::nullopt,
                                            exact0->targetGeneration, exact0->imageGeneration))
      << "both runtime handoff branches must fail closed without a Bob operation identity";
  EXPECT_FALSE(field0Snapshot->IsCurrentFor(Context(), *field1,
                                           exact0->targetGeneration, exact0->imageGeneration));
  EXPECT_FALSE(field0Snapshot->IsCurrentFor(Context(), source, field1,
                                            exact0->targetGeneration, exact0->imageGeneration));
  EXPECT_FALSE(field0Snapshot->IsCurrentFor(Context(), VideoPictureIdentity{source.epoch,
                                                                            source.sequence + 1,
                                                                            source.timelineGeneration},
                                            field0, exact0->targetGeneration,
                                            exact0->imageGeneration));
  EXPECT_FALSE(field0Snapshot->IsCurrentFor(Context(), source, field0,
                                            exact0->targetGeneration + 1,
                                            exact0->imageGeneration));
  EXPECT_FALSE(field0Snapshot->IsCurrentFor(Context(), source, field0,
                                            exact0->targetGeneration,
                                            exact0->imageGeneration + 1));
  VideoPresentationInfo current;
  current.valid = true;
  current.current = true;
  current.identity = source;
  current.handle = ticket.handle;
  current.workTicket = ticket;
  EXPECT_EQ(publication.FindExactCurrent(current), nullptr)
      << "the source-only current lookup cannot choose a Bob sample implicitly";
  EXPECT_EQ(publication.FindExactCurrent(current, *field0), exact0);
  EXPECT_EQ(publication.FindExactCurrent(current, *field1), exact1);
  EXPECT_FALSE(publication.ObserveExactCurrent(current, 23));
  EXPECT_TRUE(publication.ObserveExactCurrent(current, *field0, 23));
  EXPECT_TRUE(publication.ObserveExactCurrent(current, *field1, 23));
  EXPECT_FALSE(publication.ObserveExactCurrent(current, *field0, 24));
  EXPECT_FALSE(publication.Current())
      << "legacy source-only CURRENT cannot implicitly select a Bob output";

  auto completion = fixture.MakeCompletion();
  ASSERT_TRUE(completion);
  VulkanCompletedVideoTargetReadLease field0Read;
  ASSERT_EQ(publication.AcquireStableReadForOutput(Context(), *field0, *completion, field0Read),
            VulkanCompletedVideoTargetReadStatus::ACQUIRED);
  EXPECT_EQ(field0Read.View().fieldOutputOperation, field0);
  VulkanCompletedVideoTargetReadLease ambiguousRead;
  EXPECT_EQ(publication.AcquireStableRead(Context(), source, *completion, ambiguousRead),
            VulkanCompletedVideoTargetReadStatus::STALE_SOURCE);

  VulkanCompletionToken readCompletion;
  ASSERT_EQ(completion->IssueMarker(readCompletion), VulkanCompletionIssueStatus::SUCCESS);
  ASSERT_EQ(field0Read.MarkReadPending(readCompletion), VulkanCompletedVideoTargetReadStatus::ACQUIRED);
  ASSERT_TRUE(publication.RetireOutput(*field0));
  EXPECT_EQ(publication.FindExact(source, *field0), nullptr);
  EXPECT_NE(publication.FindExact(source, *field1), nullptr);
  EXPECT_FALSE(publication.Current());
  fixture.pool.Reclaim(Context());
  EXPECT_NE(fixture.pool.Find(work0), nullptr)
      << "the exact source target remains owned until its recorded read completes";

  fixture.stateValue.counter = readCompletion.timelineValue;
  EXPECT_EQ(publication.PollReadCompletions(), VulkanCompletedVideoTargetReadStatus::COMPLETE);
  fixture.pool.Reclaim(Context());
  EXPECT_EQ(fixture.pool.Find(work0), nullptr);
  EXPECT_NE(fixture.pool.Find(work1), nullptr);

  ASSERT_TRUE(publication.RetireSource(source));
  EXPECT_EQ(publication.FindExact(source, *field1), nullptr);
  fixture.pool.Reclaim(Context());
  EXPECT_EQ(fixture.pool.Find(work1), nullptr);
}

TEST(VulkanCompletedVideoTargetPublicationTest,
     ExactCurrentLookupRequiresMatchingCompletedSourceAndTicket)
{
  Fixture fixture;
  const auto reservation = fixture.pool.Reserve(fixture.slot, fixture.source, {},
                                                [&] { return fixture.MakeTarget(); });
  ASSERT_TRUE(reservation.IsAccepted());
  const RendererWorkIdentity work{fixture.slot, fixture.resource, 31, {}};
  ASSERT_TRUE(fixture.pool.Commit(reservation, work));
  Complete(fixture, *reservation.target, work);

  VulkanCompletedVideoTargetPublication publication;
  auto candidate = Candidate(fixture, *reservation.target, work);
  candidate.workTicket = Ticket(fixture);
  ASSERT_EQ(publication.Publish(fixture.pool, *reservation.target, candidate,
                                VideoSourceLifetimeIdentity::FromPicture(fixture.source)),
            VulkanCompletedVideoTargetPublicationStatus::SUCCESS);

  VideoPresentationInfo current;
  current.valid = true;
  current.current = true;
  current.identity = fixture.source;
  current.workTicket = candidate.workTicket;
  current.handle = candidate.workTicket->handle;
  ASSERT_TRUE(current.IsCurrent());
  EXPECT_EQ(publication.FindExactCurrent(current), publication.FindExact(fixture.source));
  EXPECT_TRUE(publication.ObserveExactCurrent(current, 1));
  EXPECT_TRUE(publication.ObserveExactCurrentSource(current, 1));

  auto newerProducerTicket = Ticket(fixture);
  ++newerProducerTicket.source.sequence;
  ++newerProducerTicket.identity.value;
  ASSERT_TRUE(newerProducerTicket.IsValid());
  EXPECT_NE(newerProducerTicket.source, current.identity);
  EXPECT_EQ(publication.FindExactCurrent(current), publication.FindExact(fixture.source))
      << "an unrelated newer producer ticket cannot hide the exact completed CURRENT T";

  auto wrongTicket = current;
  ++wrongTicket.workTicket->identity.value;
  ASSERT_TRUE(wrongTicket.IsCurrent());
  EXPECT_EQ(publication.FindExactCurrent(wrongTicket), nullptr)
      << "a structurally valid but different ticket cannot borrow the source's completed T";
  EXPECT_FALSE(publication.ObserveExactCurrent(wrongTicket, 1));

  auto wrongSource = current;
  ++wrongSource.identity.sequence;
  EXPECT_FALSE(wrongSource.IsCurrent());
  EXPECT_EQ(publication.FindExactCurrent(wrongSource), nullptr);

  auto currentWithoutPublishedT = current;
  ++currentWithoutPublishedT.identity.sequence;
  ++currentWithoutPublishedT.workTicket->source.sequence;
  ++currentWithoutPublishedT.workTicket->identity.value;
  ASSERT_TRUE(currentWithoutPublishedT.IsCurrent());
  EXPECT_EQ(publication.FindExactCurrent(currentWithoutPublishedT), nullptr)
      << "a valid different CURRENT source cannot reuse the previous source's T";

  auto nonCurrent = current;
  nonCurrent.current = false;
  EXPECT_EQ(publication.FindExactCurrent(nonCurrent), nullptr);

  auto noTicket = current;
  noTicket.workTicket.reset();
  EXPECT_EQ(publication.FindExactCurrent(noTicket), nullptr);
  EXPECT_FALSE(publication.ObserveExactCurrent(noTicket, 1));
}

TEST(VulkanCompletedVideoTargetPublicationTest,
     ExactCurrentSourceObservationKeepsTicketlessNormalModeSeparate)
{
  Fixture fixture;
  const auto reservation = fixture.pool.Reserve(fixture.slot, fixture.source, {},
                                                [&] { return fixture.MakeTarget(); });
  ASSERT_TRUE(reservation.IsAccepted());
  const RendererWorkIdentity work{fixture.slot, fixture.resource, 37, {}};
  ASSERT_TRUE(fixture.pool.Commit(reservation, work));
  Complete(fixture, *reservation.target, work);

  VulkanCompletedVideoTargetPublication publication;
  const auto candidate = Candidate(fixture, *reservation.target, work);
  ASSERT_FALSE(candidate.workTicket);
  ASSERT_EQ(publication.Publish(fixture.pool, *reservation.target, candidate,
                                VideoSourceLifetimeIdentity::FromPicture(fixture.source)),
            VulkanCompletedVideoTargetPublicationStatus::SUCCESS);

  VideoPresentationInfo current;
  current.valid = true;
  current.current = true;
  current.identity = fixture.source;
  current.handle = {static_cast<int>(fixture.slot.index), fixture.slot.generation};
  RendererFrameRealizationResult execution;
  execution.rendererExecutionGeneration = 1;
  current.rendererExecution = execution;
  ASSERT_TRUE(current.IsCurrent());

  EXPECT_FALSE(publication.ObserveExactCurrent(current, 1))
      << "the exact-current API preserves its required work-ticket contract";
  const auto ticketlessSource = publication.ObserveExactCurrentSource(current, 1);
  ASSERT_TRUE(ticketlessSource)
      << "NORMAL-mode source observation has a separate explicit API";
  EXPECT_FALSE(ticketlessSource->key.workTicket);
  EXPECT_TRUE(ticketlessSource->IsCurrentFor(Context(), fixture.source,
                                              ticketlessSource->key.targetGeneration,
                                              ticketlessSource->key.imageGeneration));
}

TEST(VulkanCompletedVideoTargetPublicationTest,
     QueuedPreparationReadDoesNotPublishCurrentAndRetainsUntilExactGpuCompletion)
{
  Fixture fixture;
  const auto reservation = fixture.pool.Reserve(fixture.slot, fixture.source, {},
                                                [&] { return fixture.MakeTarget(); });
  ASSERT_TRUE(reservation.IsAccepted());
  const RendererWorkIdentity work{fixture.slot, fixture.resource, 19, {}};
  ASSERT_TRUE(fixture.pool.Commit(reservation, work));
  Complete(fixture, *reservation.target, work);
  auto completion = fixture.MakeCompletion();
  ASSERT_TRUE(completion);
  VulkanCompletionToken producerCompletion;
  ASSERT_EQ(completion->IssueMarker(producerCompletion), VulkanCompletionIssueStatus::SUCCESS);
  fixture.stateValue.counter = producerCompletion.timelineValue;

  auto candidate = Candidate(fixture, *reservation.target, work);
  candidate.producerCompletion = producerCompletion;
  auto snapshot = PreparationSnapshot(fixture);
  candidate.workTicket = snapshot.workTicket;
  VulkanCompletedVideoTargetPublication publication;
  VulkanCompletedVideoTargetPreparationReadLease read;

  auto wrongTicket = snapshot;
  ++wrongTicket.workTicket.identity.value;
  EXPECT_EQ(publication.AcquirePreparationRead(fixture.pool, *reservation.target, candidate,
                                               wrongTicket, *completion, read),
            VulkanCompletedVideoTargetReadStatus::INVALID_CURRENT);
  auto wrongTarget = candidate;
  ++wrongTarget.content.target.targetGeneration;
  auto wrongSnapshot = snapshot;
  ++wrongSnapshot.geometry.semantic.identity.value;
  EXPECT_EQ(publication.AcquirePreparationRead(fixture.pool, *reservation.target, wrongTarget,
                                               snapshot, *completion, read),
            VulkanCompletedVideoTargetReadStatus::STALE_TARGET);
  wrongSnapshot.geometry.frame.sequence++;
  EXPECT_EQ(publication.AcquirePreparationRead(fixture.pool, *reservation.target, candidate,
                                               wrongSnapshot, *completion, read),
            VulkanCompletedVideoTargetReadStatus::INVALID_CURRENT);

  ASSERT_EQ(publication.AcquirePreparationRead(fixture.pool, *reservation.target, candidate,
                                               snapshot, *completion, read),
            VulkanCompletedVideoTargetReadStatus::ACQUIRED);
  ASSERT_TRUE(read.IsValid());
  EXPECT_EQ(read.View().source, fixture.source);
  EXPECT_EQ(read.WorkTicket(), *candidate.workTicket);
  EXPECT_EQ(read.PreparationSnapshot().workTicket, snapshot.workTicket);
  EXPECT_EQ(read.PreparationSnapshot().geometry.frame, snapshot.geometry.frame);
  EXPECT_EQ(read.PreparationSnapshot().geometry.semantic.identity,
            snapshot.geometry.semantic.identity);
  EXPECT_FALSE(publication.Current()) << "preparation access is not CURRENT publication";
  EXPECT_EQ(reservation.target->CurrentContent()->lifecycle,
            RenderTargetContentLifecycle::PRESENTABLE);

  const auto preparationUse = read.Identity();
  ASSERT_EQ(read.ReleaseUnconsumed(), VulkanCompletedVideoTargetReadStatus::ACQUIRED);
  EXPECT_EQ(reservation.target->PreparationReadUseCount(), 0U);

  ASSERT_EQ(publication.AcquirePreparationRead(fixture.pool, *reservation.target, candidate,
                                               snapshot, *completion, read),
            VulkanCompletedVideoTargetReadStatus::ACQUIRED);
  const auto submittedUse = read.Identity();
  EXPECT_NE(submittedUse.useGeneration, preparationUse.useGeneration);
  VulkanCompletionToken consumerCompletion;
  ASSERT_EQ(completion->IssueMarker(consumerCompletion), VulkanCompletionIssueStatus::SUCCESS);
  ASSERT_EQ(read.MarkReadPending(consumerCompletion), VulkanCompletedVideoTargetReadStatus::ACQUIRED);
  EXPECT_EQ(reservation.target->PreparationReadUseCount(), 1U);

  fixture.pool.RequestRelease(fixture.slot);
  fixture.pool.Reclaim(Context());
  EXPECT_EQ(fixture.pool.Find(work), reservation.target)
      << "accepted preparation read keeps the exact target alive";
  EXPECT_EQ(publication.PollReadCompletions(), VulkanCompletedVideoTargetReadStatus::PENDING);

  fixture.stateValue.counter = consumerCompletion.timelineValue;
  EXPECT_EQ(publication.PollReadCompletions(), VulkanCompletedVideoTargetReadStatus::COMPLETE);
  EXPECT_EQ(reservation.target->PreparationReadUseCount(), 0U);
  fixture.pool.Reclaim(Context());
  EXPECT_EQ(fixture.pool.Find(work), nullptr);
  EXPECT_FALSE(publication.Current());
}

TEST(VulkanCompletedVideoTargetPublicationTest,
     PreparedCandidateRemainsSeparateUntilExactAdoptionAndRetiresAfterReadCompletion)
{
  Fixture fixture;
  const auto reservation = fixture.pool.Reserve(fixture.slot, fixture.source, {},
                                                [&] { return fixture.MakeTarget(); });
  ASSERT_TRUE(reservation.IsAccepted());
  const RendererWorkIdentity work{fixture.slot, fixture.resource, 29, {}};
  ASSERT_TRUE(fixture.pool.Commit(reservation, work));
  Complete(fixture, *reservation.target, work);
  auto completion = fixture.MakeCompletion();
  ASSERT_TRUE(completion);
  VulkanCompletionToken producerCompletion;
  ASSERT_EQ(completion->IssueMarker(producerCompletion), VulkanCompletionIssueStatus::SUCCESS);

  auto candidate = Candidate(fixture, *reservation.target, work);
  candidate.producerCompletion = producerCompletion;
  auto snapshot = PreparationSnapshot(fixture);
  candidate.workTicket = snapshot.workTicket;
  const VideoSourceLifetimeIdentity lifetime{fixture.source.epoch,
                                               fixture.source.timelineGeneration};
  VulkanCompletedVideoTargetPublication publication;
  EXPECT_EQ(publication.RetainForPreparation(fixture.pool, *reservation.target, candidate,
                                             lifetime),
            VulkanCompletedVideoTargetPublicationStatus::SUCCESS);
  EXPECT_TRUE(publication.HasPrepared(snapshot.workTicket));
  EXPECT_FALSE(publication.Current());
  EXPECT_EQ(publication.FindExact(fixture.source), nullptr)
      << "preparation ownership is not semantic CURRENT publication";
  EXPECT_EQ(publication.RetainForPreparation(fixture.pool, *reservation.target, candidate,
                                             lifetime),
            VulkanCompletedVideoTargetPublicationStatus::ALREADY_CURRENT);

  auto wrongTicket = snapshot.workTicket;
  ++wrongTicket.identity.value;
  EXPECT_EQ(publication.AdoptPrepared(fixture.pool, wrongTicket, lifetime),
            VulkanCompletedVideoTargetPublicationStatus::STALE_SOURCE);

  VulkanCompletedVideoTargetPreparationReadLease read;
  EXPECT_EQ(publication.AcquirePreparationRead(fixture.pool, snapshot, *completion, read),
            VulkanCompletedVideoTargetReadStatus::PENDING)
      << "a complete renderer record cannot substitute for the exact Vulkan completion token";
  EXPECT_FALSE(read.IsValid());
  EXPECT_EQ(reservation.target->PreparationReadUseCount(), 0U);

  fixture.stateValue.counter = producerCompletion.timelineValue;
  ASSERT_EQ(publication.AcquirePreparationRead(fixture.pool, snapshot, *completion, read),
            VulkanCompletedVideoTargetReadStatus::ACQUIRED);
  ASSERT_TRUE(read.IsValid());
  EXPECT_EQ(read.View().source, fixture.source);
  const auto exactUse = read.Identity();
  ASSERT_TRUE(publication.RetireSource(fixture.source));
  EXPECT_FALSE(publication.HasPrepared(snapshot.workTicket));
  EXPECT_FALSE(publication.Current());
  fixture.pool.RequestRelease(fixture.slot);
  fixture.pool.Reclaim(Context());
  EXPECT_EQ(fixture.pool.Find(work), reservation.target)
      << "ticket revocation cannot release the live preparation read";

  ASSERT_EQ(read.ReleaseUnconsumed(), VulkanCompletedVideoTargetReadStatus::ACQUIRED);
  EXPECT_FALSE(read.IsValid());
  EXPECT_TRUE(exactUse.IsValid());
  fixture.pool.Reclaim(Context());
  EXPECT_EQ(fixture.pool.Find(work), nullptr)
      << "the exact unsubmitted read cancellation permits ordinary target reclamation";
  EXPECT_EQ(publication.AdoptPrepared(fixture.pool, snapshot.workTicket, lifetime),
            VulkanCompletedVideoTargetPublicationStatus::STALE_SOURCE)
      << "the retired target generation cannot be adopted after retirement";

  const RendererSlotHandle reusedSlot{fixture.slot.index, fixture.slot.generation + 1};
  const VideoPictureIdentity reusedSource{fixture.source.epoch, fixture.source.sequence + 1,
                                          fixture.source.timelineGeneration};
  const auto reusedResource = PresentationResourceLease::Primary(
      RenderFrameHandle{static_cast<int>(reusedSlot.index), reusedSlot.generation});
  const RendererWorkIdentity reusedWork{reusedSlot, reusedResource, 30, {}};
  const auto reusedReservation = fixture.pool.Reserve(
      reusedSlot, reusedSource, {}, [&] { return fixture.MakeTarget(); });
  ASSERT_TRUE(reusedReservation.IsAccepted());
  ASSERT_TRUE(fixture.pool.Commit(reusedReservation, reusedWork));
  Complete(fixture, *reusedReservation.target, reusedWork, reusedSource);
  auto reusedCandidate = Candidate(fixture, *reusedReservation.target, reusedWork, reusedSource);
  EXPECT_EQ(reusedCandidate.targetGeneration, candidate.targetGeneration)
      << "the same physical target may be recycled only after exact read release; slot/ticket "
         "generation, not target storage identity alone, prevents stale acquisition";
  EXPECT_NE(reusedWork.slot, work.slot);
  EXPECT_EQ(publication.AcquirePreparationRead(fixture.pool, snapshot, *completion, read),
            VulkanCompletedVideoTargetReadStatus::STALE_SOURCE)
      << "the old ticket cannot acquire a target after slot and target generation reuse";
}

TEST(VulkanCompletedVideoTargetPublicationTest,
     PreparedCurrentAdoptionPreservesExactPriorSource)
{
  Fixture fixture;
  const auto prior = fixture.source;
  const VideoPictureIdentity selected{prior.epoch, prior.sequence + 1,
                                      prior.timelineGeneration};
  const auto lifetime = VideoSourceLifetimeIdentity::FromPicture(prior);
  const RendererWorkIdentity priorWork{fixture.slot, fixture.resource, 29, {}};
  const RendererWorkIdentity selectedWork{fixture.slot, fixture.resource, 30, {}};
  const auto first = fixture.pool.Reserve(fixture.slot, prior, {},
                                          [&] { return fixture.MakeTarget(); });
  ASSERT_TRUE(first.IsAccepted());
  ASSERT_TRUE(fixture.pool.Commit(first, priorWork));
  Complete(fixture, *first.target, priorWork, prior);
  VulkanCompletedVideoTargetPublication publication;
  ASSERT_EQ(publication.Publish(fixture.pool, *first.target,
                                Candidate(fixture, *first.target, priorWork, prior), lifetime),
            VulkanCompletedVideoTargetPublicationStatus::SUCCESS);

  const auto next = fixture.pool.Reserve(fixture.slot, selected, {},
                                         [&] { return fixture.MakeTarget(); });
  ASSERT_TRUE(next.IsAccepted());
  ASSERT_TRUE(fixture.pool.Commit(next, selectedWork));
  Complete(fixture, *next.target, selectedWork, selected);
  auto candidate = Candidate(fixture, *next.target, selectedWork, selected);
  auto ticket = Ticket(fixture);
  ticket.source = selected;
  ++ticket.identity.value;
  candidate.workTicket = ticket;
  ASSERT_EQ(publication.RetainForPreparation(fixture.pool, *next.target, candidate, lifetime),
            VulkanCompletedVideoTargetPublicationStatus::SUCCESS);
  EXPECT_EQ(publication.FindExact(selected), nullptr);
  ASSERT_TRUE(publication.Current());
  EXPECT_EQ(publication.Current()->source, prior);

  ASSERT_EQ(publication.AdoptPrepared(fixture.pool, ticket, lifetime),
            VulkanCompletedVideoTargetPublicationStatus::SUCCESS);
  ASSERT_TRUE(publication.Current());
  EXPECT_EQ(publication.Current()->source, selected);
  EXPECT_EQ(publication.Current()->workTicket, std::optional{ticket});
  EXPECT_FALSE(publication.HasPrepared(ticket));
  const auto* exactPrior = publication.FindExact(prior);
  ASSERT_NE(exactPrior, nullptr);
  EXPECT_EQ(exactPrior->work, priorWork);
  EXPECT_EQ(exactPrior->targetGeneration, first.targetIdentity.targetGeneration);
  const auto* exactSelected = publication.FindExact(selected);
  ASSERT_NE(exactSelected, nullptr);
  EXPECT_EQ(exactSelected->work, selectedWork);
  EXPECT_EQ(exactSelected->workTicket, std::optional{ticket});
  auto completion = fixture.MakeCompletion();
  ASSERT_TRUE(completion);
  VulkanCompletedVideoTargetReadLease priorRead;
  ASSERT_EQ(publication.AcquireStableRead(Context(), prior, *completion, priorRead),
            VulkanCompletedVideoTargetReadStatus::ACQUIRED);
  EXPECT_EQ(priorRead.ReleaseUnconsumed(), VulkanCompletedVideoTargetReadStatus::ACQUIRED);
}

TEST(VulkanCompletedVideoTargetPublicationTest, UncertainPreparationReadRemainsContained)
{
  Fixture fixture;
  const auto reservation = fixture.pool.Reserve(fixture.slot, fixture.source, {},
                                                [&] { return fixture.MakeTarget(); });
  ASSERT_TRUE(reservation.IsAccepted());
  const RendererWorkIdentity work{fixture.slot, fixture.resource, 9, {}};
  ASSERT_TRUE(fixture.pool.Commit(reservation, work));
  Complete(fixture, *reservation.target, work);
  auto completion = fixture.MakeCompletion();
  ASSERT_TRUE(completion);
  VulkanCompletionToken producerCompletion;
  ASSERT_EQ(completion->IssueMarker(producerCompletion), VulkanCompletionIssueStatus::SUCCESS);
  fixture.stateValue.counter = producerCompletion.timelineValue;

  auto candidate = Candidate(fixture, *reservation.target, work);
  candidate.producerCompletion = producerCompletion;
  auto snapshot = PreparationSnapshot(fixture);
  candidate.workTicket = snapshot.workTicket;
  VulkanCompletedVideoTargetPublication publication;
  VulkanCompletedVideoTargetPreparationReadLease read;
  ASSERT_EQ(publication.AcquirePreparationRead(fixture.pool, *reservation.target, candidate,
                                               snapshot, *completion, read),
            VulkanCompletedVideoTargetReadStatus::ACQUIRED);
  const auto use = read.Identity();
  ASSERT_EQ(read.ContainAfterIssue(), VulkanCompletedVideoTargetReadStatus::CONTAINED);
  EXPECT_EQ(reservation.target->PreparationReadUseCount(), 1U);

  fixture.pool.RequestRelease(fixture.slot);
  fixture.pool.Reclaim(Context());
  EXPECT_EQ(fixture.pool.Find(work), reservation.target)
      << "uncertain consumer issue cannot release the exact target";
  EXPECT_EQ(publication.PollReadCompletions(), VulkanCompletedVideoTargetReadStatus::CONTAINED);
  EXPECT_EQ(reservation.target->PreparationReadUseCount(), 1U);
  EXPECT_FALSE(publication.Current());
  EXPECT_TRUE(use.IsValid());
}

TEST(VulkanCompletedVideoTargetPublicationTest, StaleSourceCannotPublishAndInvalidationRevokes)
{
  Fixture fixture;
  const auto reservation = fixture.pool.Reserve(fixture.slot, fixture.source, {},
                                                [&] { return fixture.MakeTarget(); });
  ASSERT_TRUE(reservation.IsAccepted());
  const RendererWorkIdentity work{fixture.slot, fixture.resource, 9, {}};
  ASSERT_TRUE(fixture.pool.Commit(reservation, work));
  Complete(fixture, *reservation.target, work);
  auto candidate = Candidate(fixture, *reservation.target, work);
  VulkanCompletedVideoTargetPublication publication;
  EXPECT_EQ(publication.Publish(fixture.pool, *reservation.target, candidate,
                                VideoSourceLifetimeIdentity{2, 3}),
            VulkanCompletedVideoTargetPublicationStatus::STALE_SOURCE);
  EXPECT_FALSE(publication.Current());
}

TEST(VulkanCompletedVideoTargetPublicationTest, StableReadIsRetainedAndReconciled)
{
  Fixture fixture;
  const auto reservation = fixture.pool.Reserve(fixture.slot, fixture.source, {},
                                                [&] { return fixture.MakeTarget(); });
  ASSERT_TRUE(reservation.IsAccepted());
  const RendererWorkIdentity work{fixture.slot, fixture.resource, 9, {}};
  ASSERT_TRUE(fixture.pool.Commit(reservation, work));
  Complete(fixture, *reservation.target, work);
  VulkanCompletedVideoTargetPublication publication;
  ASSERT_EQ(publication.Publish(fixture.pool, *reservation.target,
                                 Candidate(fixture, *reservation.target, work),
                                 VideoSourceLifetimeIdentity::FromPicture(fixture.source)),
            VulkanCompletedVideoTargetPublicationStatus::SUCCESS);
  auto completion = fixture.MakeCompletion();
  ASSERT_TRUE(completion);

  VulkanCompletedVideoTargetReadLease lease;
  ASSERT_EQ(publication.AcquireStableRead(Context(), fixture.source, *completion, lease),
            VulkanCompletedVideoTargetReadStatus::ACQUIRED);
  EXPECT_EQ(lease.View().image, Image);
  // No execution witness was supplied for this independent target; absence
  // must remain unobserved rather than being promoted to base-layer-only.
  EXPECT_FALSE(lease.View().qualifiedRpuRenderInputAttached.has_value());
  VulkanCompletionToken token;
  ASSERT_EQ(completion->IssueMarker(token), VulkanCompletionIssueStatus::SUCCESS);
  ASSERT_EQ(lease.MarkReadPending(token), VulkanCompletedVideoTargetReadStatus::ACQUIRED);
  publication.Invalidate();
  EXPECT_FALSE(publication.Current());
  EXPECT_TRUE(fixture.pool.HasUnresolved());
  EXPECT_EQ(publication.PollReadCompletions(), VulkanCompletedVideoTargetReadStatus::PENDING);
  fixture.stateValue.counter = token.timelineValue;
  EXPECT_EQ(publication.PollReadCompletions(), VulkanCompletedVideoTargetReadStatus::COMPLETE);
  fixture.pool.Reclaim(Context());
  EXPECT_FALSE(fixture.pool.HasUnresolved());
}

// A GUI refresh can borrow the same completed video picture again after the previous
// composition submits. These are independent GPU reads, not repeated ownership of a
// renderer work ticket or a request to advance the video scheduler.
TEST(VulkanCompletedVideoTargetPublicationTest,
     RepeatedSameSourceReadsRetainTargetUntilBothGpuCompletions)
{
  Fixture fixture;
  const auto reservation = fixture.pool.Reserve(fixture.slot, fixture.source, {},
                                                [&] { return fixture.MakeTarget(); });
  ASSERT_TRUE(reservation.IsAccepted());
  const RendererWorkIdentity work{fixture.slot, fixture.resource, 9, {}};
  ASSERT_TRUE(fixture.pool.Commit(reservation, work));
  Complete(fixture, *reservation.target, work);

  VulkanCompletedVideoTargetPublication publication;
  ASSERT_EQ(publication.Publish(fixture.pool, *reservation.target,
                                Candidate(fixture, *reservation.target, work),
                                VideoSourceLifetimeIdentity::FromPicture(fixture.source)),
            VulkanCompletedVideoTargetPublicationStatus::SUCCESS);
  auto completion = fixture.MakeCompletion();
  ASSERT_TRUE(completion);

  VulkanCompletedVideoTargetReadLease first;
  ASSERT_EQ(publication.AcquireStableRead(Context(), fixture.source, *completion, first),
            VulkanCompletedVideoTargetReadStatus::ACQUIRED);
  const auto targetGeneration = first.TargetGeneration();
  const auto imageGeneration = first.ImageGeneration();
  // A provisional read has not yet been submitted to the GPU. It must not
  // admit an overlapping read that could violate the image layout transition.
  VulkanCompletedVideoTargetReadLease premature;
  EXPECT_NE(publication.AcquireStableRead(Context(), fixture.source, *completion, premature),
            VulkanCompletedVideoTargetReadStatus::ACQUIRED);
  VulkanCompletionToken firstToken;
  ASSERT_EQ(completion->IssueMarker(firstToken), VulkanCompletionIssueStatus::SUCCESS);
  ASSERT_EQ(first.MarkReadPending(firstToken), VulkanCompletedVideoTargetReadStatus::ACQUIRED);

  // The first GPU read is still in flight. A second GUI composition may borrow
  // the same completed video picture, with its own independently tracked use.
  VulkanCompletedVideoTargetReadLease second;
  ASSERT_EQ(publication.AcquireStableRead(Context(), fixture.source, *completion, second),
            VulkanCompletedVideoTargetReadStatus::ACQUIRED);
  EXPECT_EQ(second.TargetGeneration(), targetGeneration);
  EXPECT_EQ(second.ImageGeneration(), imageGeneration);
  EXPECT_EQ(second.View().source, fixture.source);
  VulkanCompletionToken secondToken;
  ASSERT_EQ(completion->IssueMarker(secondToken), VulkanCompletionIssueStatus::SUCCESS);
  EXPECT_LT(firstToken.timelineValue, secondToken.timelineValue);
  ASSERT_EQ(second.MarkReadPending(secondToken), VulkanCompletedVideoTargetReadStatus::ACQUIRED);

  // Retiring the source closes admission but must not recycle its target while
  // either previously submitted composition is still using that image.
  ASSERT_TRUE(publication.RetireSource(fixture.source));
  VulkanCompletedVideoTargetReadLease rejected;
  EXPECT_NE(publication.AcquireStableRead(Context(), fixture.source, *completion, rejected),
            VulkanCompletedVideoTargetReadStatus::ACQUIRED);
  fixture.pool.Reclaim(Context());
  EXPECT_NE(fixture.pool.Find(work), nullptr);

  fixture.stateValue.counter = firstToken.timelineValue;
  EXPECT_EQ(publication.PollReadCompletions(), VulkanCompletedVideoTargetReadStatus::PENDING);
  fixture.pool.Reclaim(Context());
  EXPECT_NE(fixture.pool.Find(work), nullptr)
      << "the second GPU reader still owns the retired video target";

  fixture.stateValue.counter = secondToken.timelineValue;
  EXPECT_EQ(publication.PollReadCompletions(), VulkanCompletedVideoTargetReadStatus::COMPLETE);
  fixture.pool.Reclaim(Context());
  EXPECT_EQ(fixture.pool.Find(work), nullptr)
      << "retired target must become reclaimable after both exact read completions";
}

TEST(VulkanCompletedVideoTargetPublicationTest, StaleCurrentAndWrongAuthorityAreRejected)
{
  Fixture fixture;
  const auto reservation = fixture.pool.Reserve(fixture.slot, fixture.source, {},
                                                [&] { return fixture.MakeTarget(); });
  ASSERT_TRUE(reservation.IsAccepted());
  const RendererWorkIdentity work{fixture.slot, fixture.resource, 9, {}};
  ASSERT_TRUE(fixture.pool.Commit(reservation, work));
  Complete(fixture, *reservation.target, work);
  VulkanCompletedVideoTargetPublication publication;
  ASSERT_EQ(publication.Publish(fixture.pool, *reservation.target,
                                 Candidate(fixture, *reservation.target, work),
                                 VideoSourceLifetimeIdentity::FromPicture(fixture.source)),
            VulkanCompletedVideoTargetPublicationStatus::SUCCESS);
  auto completion = fixture.MakeCompletion();
  ASSERT_TRUE(completion);
  VulkanCompletedVideoTargetReadLease lease;
  EXPECT_EQ(publication.AcquireStableRead(Context(), {1, 3, 3}, *completion, lease),
            VulkanCompletedVideoTargetReadStatus::STALE_SOURCE);
  EXPECT_EQ(publication.AcquireStableRead({GraphicsBackendType::VULKAN, {99}, 7}, fixture.source,
                                          *completion, lease),
            VulkanCompletedVideoTargetReadStatus::STALE_CONTEXT);
  ASSERT_EQ(publication.AcquireStableRead(Context(), fixture.source, *completion, lease),
            VulkanCompletedVideoTargetReadStatus::ACQUIRED);
  EXPECT_EQ(lease.ReleaseUnconsumed(), VulkanCompletedVideoTargetReadStatus::ACQUIRED);
  EXPECT_EQ(lease.ReleaseUnconsumed(), VulkanCompletedVideoTargetReadStatus::INVALID_LEASE);
}

TEST(VulkanCompletedVideoTargetPublicationTest,
     ExactPriorSourceRemainsReadableUntilItsRendererLifetimeRetires)
{
  Fixture fixture;
  const VideoPictureIdentity sourceN{1, 2, 3};
  const VideoPictureIdentity sourceNext{1, 3, 3};
  const RendererWorkIdentity workN{fixture.slot, fixture.resource, 9, {}};
  const RendererWorkIdentity workNext{fixture.slot, fixture.resource, 10, {}};
  const auto reservationN = fixture.pool.Reserve(fixture.slot, sourceN, {},
                                                 [&] { return fixture.MakeTarget(); });
  ASSERT_TRUE(reservationN.IsAccepted());
  ASSERT_TRUE(fixture.pool.Commit(reservationN, workN));
  Complete(fixture, *reservationN.target, workN, sourceN);

  VulkanCompletedVideoTargetPublication publication;
  ASSERT_EQ(publication.Publish(fixture.pool, *reservationN.target,
                                Candidate(fixture, *reservationN.target, workN, sourceN),
                                VideoSourceLifetimeIdentity::FromPicture(sourceN)),
            VulkanCompletedVideoTargetPublicationStatus::SUCCESS);
  const auto generationN = reservationN.targetIdentity.targetGeneration;

  const auto reservationNext = fixture.pool.Reserve(fixture.slot, sourceNext, {},
                                                     [&] { return fixture.MakeTarget(); });
  ASSERT_TRUE(reservationNext.IsAccepted());
  ASSERT_TRUE(fixture.pool.Commit(reservationNext, workNext));
  Complete(fixture, *reservationNext.target, workNext, sourceNext);
  ASSERT_EQ(publication.Publish(fixture.pool, *reservationNext.target,
                                Candidate(fixture, *reservationNext.target, workNext, sourceNext),
                                VideoSourceLifetimeIdentity::FromPicture(sourceNext)),
            VulkanCompletedVideoTargetPublicationStatus::SUCCESS);
  EXPECT_EQ(fixture.pool.Reserve({1, 2}, {1, 4, 3}, {}, [&] { return fixture.MakeTarget(); }).status,
            IsolatedTargetReservationStatus::CAPACITY_EXHAUSTED);

  ASSERT_TRUE(publication.Current());
  EXPECT_EQ(publication.Current()->source.sequence, sourceNext.sequence);
  ASSERT_NE(publication.FindExact(sourceN), nullptr);
  EXPECT_EQ(publication.FindExact(sourceN)->targetGeneration, generationN);
  EXPECT_EQ(publication.FindExact({2, sourceN.sequence, sourceN.timelineGeneration}), nullptr);
  EXPECT_EQ(publication.FindExact({sourceN.epoch, sourceN.sequence + 2,
                                   sourceN.timelineGeneration}), nullptr);
  EXPECT_EQ(publication.FindExact({sourceN.epoch, sourceN.sequence,
                                   sourceN.timelineGeneration + 1}), nullptr);

  auto completion = fixture.MakeCompletion();
  ASSERT_TRUE(completion);
  VulkanCompletedVideoTargetReadLease rejectedLease;
  EXPECT_EQ(publication.AcquireStableRead(Context(),
                                          {sourceN.epoch + 1, sourceN.sequence,
                                           sourceN.timelineGeneration},
                                          *completion, rejectedLease),
            VulkanCompletedVideoTargetReadStatus::STALE_SOURCE);
  EXPECT_EQ(publication.AcquireStableRead(Context(),
                                          {sourceN.epoch, sourceN.sequence + 2,
                                           sourceN.timelineGeneration},
                                          *completion, rejectedLease),
            VulkanCompletedVideoTargetReadStatus::STALE_SOURCE);
  EXPECT_EQ(publication.AcquireStableRead(Context(),
                                          {sourceN.epoch, sourceN.sequence,
                                           sourceN.timelineGeneration + 1},
                                          *completion, rejectedLease),
            VulkanCompletedVideoTargetReadStatus::STALE_SOURCE);
  VulkanCompletedVideoTargetReadLease lease;
  ASSERT_EQ(publication.AcquireStableRead(Context(), sourceN, *completion, lease),
            VulkanCompletedVideoTargetReadStatus::ACQUIRED);
  EXPECT_EQ(lease.TargetGeneration(), generationN);

  ASSERT_TRUE(publication.RetireSource(sourceN));
  EXPECT_EQ(publication.FindExact(sourceN), nullptr);
  EXPECT_EQ(publication.AcquireStableRead(Context(), sourceN, *completion, rejectedLease),
            VulkanCompletedVideoTargetReadStatus::STALE_SOURCE);
  EXPECT_NE(publication.FindExact(sourceNext), nullptr);

  VulkanCompletionToken token;
  ASSERT_EQ(completion->IssueMarker(token), VulkanCompletionIssueStatus::SUCCESS);
  ASSERT_EQ(lease.MarkReadPending(token), VulkanCompletedVideoTargetReadStatus::ACQUIRED);
  fixture.pool.Reclaim(Context());
  EXPECT_NE(fixture.pool.Find(workN), nullptr);
  fixture.stateValue.counter = token.timelineValue;
  EXPECT_EQ(publication.PollReadCompletions(), VulkanCompletedVideoTargetReadStatus::COMPLETE);
  fixture.pool.Reclaim(Context());
  EXPECT_EQ(fixture.pool.Find(workN), nullptr);
  EXPECT_NE(fixture.pool.Find(workNext), nullptr);
  EXPECT_FALSE(publication.RetireSource(sourceN));
  const auto recycled = fixture.pool.Reserve({1, 2}, {1, 4, 3}, {},
                                              [&] { return fixture.MakeTarget(); });
  EXPECT_TRUE(recycled.IsAccepted());
  fixture.pool.Cancel(recycled);
}

TEST(VulkanCompletedVideoTargetPublicationTest,
     LastPublicationRetirementPreservesProvisionalReadUntilExactCompletion)
{
  Fixture fixture;
  const auto reservation = fixture.pool.Reserve(fixture.slot, fixture.source, {},
                                                [&] { return fixture.MakeTarget(); });
  ASSERT_TRUE(reservation.IsAccepted());
  const RendererWorkIdentity work{fixture.slot, fixture.resource, 51, {}};
  ASSERT_TRUE(fixture.pool.Commit(reservation, work));
  Complete(fixture, *reservation.target, work);

  VulkanCompletedVideoTargetPublication publication;
  ASSERT_EQ(publication.Publish(fixture.pool, *reservation.target,
                                Candidate(fixture, *reservation.target, work),
                                VideoSourceLifetimeIdentity::FromPicture(fixture.source)),
            VulkanCompletedVideoTargetPublicationStatus::SUCCESS);
  auto completion = fixture.MakeCompletion();
  ASSERT_TRUE(completion);

  VulkanCompletedVideoTargetReadLease lease;
  ASSERT_EQ(publication.AcquireStableRead(Context(), fixture.source, *completion, lease),
            VulkanCompletedVideoTargetReadStatus::ACQUIRED);
  EXPECT_TRUE(lease.IsValid());
  EXPECT_TRUE(publication.HasOutstandingReadOwnership())
      << "a provisional stable read exists before it has a GPU completion token";
  ASSERT_TRUE(reservation.target->CurrentContent());
  EXPECT_EQ(reservation.target->CurrentContent()->lifecycle,
            RenderTargetContentLifecycle::PRESENTATION_RESERVED);

  ASSERT_TRUE(publication.RetireSource(fixture.source));
  EXPECT_EQ(publication.FindExact(fixture.source), nullptr);
  EXPECT_TRUE(publication.HasOutstandingReadOwnership())
      << "retiring CURRENT must preserve the already-issued read lease";
  fixture.pool.Reclaim(Context());
  EXPECT_EQ(fixture.pool.Find(work), reservation.target)
      << "the exact target remains reserved while the provisional read is outstanding";

  VulkanCompletionToken token;
  ASSERT_EQ(completion->IssueMarker(token), VulkanCompletionIssueStatus::SUCCESS);
  const auto markStatus = lease.MarkReadPending(token);
  EXPECT_EQ(markStatus, VulkanCompletedVideoTargetReadStatus::ACQUIRED)
      << "the original lease must register against its retired publication and exact target";
  if (markStatus != VulkanCompletedVideoTargetReadStatus::ACQUIRED)
    return;

  EXPECT_FALSE(lease.IsValid());
  EXPECT_TRUE(publication.HasOutstandingReadOwnership());
  fixture.pool.Reclaim(Context());
  EXPECT_EQ(fixture.pool.Find(work), reservation.target)
      << "marking the read pending is not GPU completion";

  EXPECT_EQ(publication.PollReadCompletions(), VulkanCompletedVideoTargetReadStatus::PENDING)
      << "the issued read remains pending after source publication retirement";
  EXPECT_TRUE(publication.HasOutstandingReadOwnership());
  fixture.pool.Reclaim(Context());
  EXPECT_EQ(fixture.pool.Find(work), reservation.target);

  fixture.stateValue.counter = token.timelineValue;
  EXPECT_EQ(publication.PollReadCompletions(), VulkanCompletedVideoTargetReadStatus::COMPLETE);
  EXPECT_FALSE(publication.HasOutstandingReadOwnership());
  fixture.pool.Reclaim(Context());
  EXPECT_EQ(fixture.pool.Find(work), nullptr)
      << "only exact read completion makes the retired target reclaimable";
}

TEST(VulkanCompletedVideoTargetPublicationTest,
     InvalidatePreservesActiveProvisionalReadUntilCancellation)
{
  Fixture fixture;
  const auto reservation = fixture.pool.Reserve(fixture.slot, fixture.source, {},
                                                [&] { return fixture.MakeTarget(); });
  ASSERT_TRUE(reservation.IsAccepted());
  const RendererWorkIdentity work{fixture.slot, fixture.resource, 52, {}};
  ASSERT_TRUE(fixture.pool.Commit(reservation, work));
  Complete(fixture, *reservation.target, work);

  VulkanCompletedVideoTargetPublication publication;
  ASSERT_EQ(publication.Publish(fixture.pool, *reservation.target,
                                Candidate(fixture, *reservation.target, work),
                                VideoSourceLifetimeIdentity::FromPicture(fixture.source)),
            VulkanCompletedVideoTargetPublicationStatus::SUCCESS);
  auto completion = fixture.MakeCompletion();
  ASSERT_TRUE(completion);
  VulkanCompletedVideoTargetReadLease lease;
  ASSERT_EQ(publication.AcquireStableRead(Context(), fixture.source, *completion, lease),
            VulkanCompletedVideoTargetReadStatus::ACQUIRED);

  EXPECT_TRUE(publication.HasOutstandingReadOwnership());
  publication.Invalidate();
  EXPECT_TRUE(publication.HasOutstandingReadOwnership())
      << "invalidation revokes new acquisition, not the provisional read owner";
  fixture.pool.Reclaim(Context());
  EXPECT_EQ(fixture.pool.Find(work), reservation.target);

  const auto releaseStatus = lease.ReleaseUnconsumed();
  EXPECT_EQ(releaseStatus, VulkanCompletedVideoTargetReadStatus::ACQUIRED);
  if (releaseStatus != VulkanCompletedVideoTargetReadStatus::ACQUIRED)
    return;
  EXPECT_FALSE(lease.IsValid());
  EXPECT_FALSE(publication.HasOutstandingReadOwnership());
  fixture.pool.Reclaim(Context());
  EXPECT_EQ(fixture.pool.Find(work), nullptr)
      << "a canceled, never-submitted provisional use can now be reclaimed";
}

TEST(VulkanCompletedVideoTargetPublicationTest,
     RetireFinalBobOutputPreservesItsExactProvisionalRead)
{
  Fixture fixture;
  const auto source = fixture.source;
  const auto sourceScan = MakeVideoSourceScanStateFromFrame(true, true);
  const auto qualification = MakeVideoFieldProcessingRequirement(
      sourceScan, MakeVideoExecutionScanStateFromSource(sourceScan),
      MakeVideoSourceTemporalState(25, 1, false, false, 0),
      VideoScanDeinterlaceIntent::RENDER_BOB, source, 2'000'000);
  const auto field0 = MakeVideoFieldOutputOperationIdentity(qualification, source, 17, 23, 0);
  ASSERT_TRUE(field0);
  const RendererFieldRealizationIdentity realization{
      field0->sample.IsTopField() ? RendererFieldSelection::TOP : RendererFieldSelection::BOTTOM,
      RendererFieldPass::FIELD0, *field0};
  ASSERT_TRUE(realization.IsQualifiedOutputOperationValid());

  const auto reservation = fixture.pool.Reserve(
      fixture.slot, source, realization, [&] { return fixture.MakeTarget(); });
  ASSERT_TRUE(reservation.IsAccepted());
  const RendererWorkIdentity work{fixture.slot, fixture.resource, 53, realization};
  ASSERT_TRUE(fixture.pool.Commit(reservation, work));
  Complete(fixture, *reservation.target, work, source);

  VulkanCompletedVideoTargetPublication publication;
  auto ticket = Ticket(fixture);
  ticket.rendererExecutionGeneration = 17;
  ticket.runtimeGeneration = 23;
  auto candidate = Candidate(fixture, *reservation.target, work, source);
  candidate.workTicket = ticket;
  ASSERT_EQ(publication.Publish(fixture.pool, *reservation.target, candidate,
                                VideoSourceLifetimeIdentity::FromPicture(source)),
            VulkanCompletedVideoTargetPublicationStatus::SUCCESS);
  auto completion = fixture.MakeCompletion();
  ASSERT_TRUE(completion);

  VulkanCompletedVideoTargetReadLease lease;
  ASSERT_EQ(publication.AcquireStableReadForOutput(Context(), *field0, *completion, lease),
            VulkanCompletedVideoTargetReadStatus::ACQUIRED);
  EXPECT_EQ(lease.View().fieldOutputOperation, field0);
  EXPECT_EQ(lease.TargetGeneration(), reservation.targetIdentity.targetGeneration);
  EXPECT_TRUE(publication.HasOutstandingReadOwnership());

  ASSERT_TRUE(publication.RetireOutput(*field0));
  EXPECT_EQ(publication.FindExact(source, *field0), nullptr);
  EXPECT_TRUE(publication.HasOutstandingReadOwnership())
      << "retiring the final Bob output must retain its already-acquired field lease";
  fixture.pool.Reclaim(Context());
  EXPECT_EQ(fixture.pool.Find(work), reservation.target);

  VulkanCompletionToken token;
  ASSERT_EQ(completion->IssueMarker(token), VulkanCompletionIssueStatus::SUCCESS);
  const auto markStatus = lease.MarkReadPending(token);
  EXPECT_EQ(markStatus, VulkanCompletedVideoTargetReadStatus::ACQUIRED);
  if (markStatus != VulkanCompletedVideoTargetReadStatus::ACQUIRED)
    return;
  fixture.stateValue.counter = token.timelineValue;
  EXPECT_EQ(publication.PollReadCompletions(), VulkanCompletedVideoTargetReadStatus::COMPLETE);
  fixture.pool.Reclaim(Context());
  EXPECT_EQ(fixture.pool.Find(work), nullptr);
}

TEST(VulkanCompletedVideoTargetPublicationTest,
     ProvisionalReadOwnershipTransitionsToPendingCompletionThenCompletes)
{
  Fixture fixture;
  const auto reservation = fixture.pool.Reserve(fixture.slot, fixture.source, {},
                                                [&] { return fixture.MakeTarget(); });
  ASSERT_TRUE(reservation.IsAccepted());
  const RendererWorkIdentity work{fixture.slot, fixture.resource, 54, {}};
  ASSERT_TRUE(fixture.pool.Commit(reservation, work));
  Complete(fixture, *reservation.target, work);

  VulkanCompletedVideoTargetPublication publication;
  ASSERT_EQ(publication.Publish(fixture.pool, *reservation.target,
                                Candidate(fixture, *reservation.target, work),
                                VideoSourceLifetimeIdentity::FromPicture(fixture.source)),
            VulkanCompletedVideoTargetPublicationStatus::SUCCESS);
  auto completion = fixture.MakeCompletion();
  ASSERT_TRUE(completion);

  VulkanCompletedVideoTargetReadLease lease;
  ASSERT_EQ(publication.AcquireStableRead(Context(), fixture.source, *completion, lease),
            VulkanCompletedVideoTargetReadStatus::ACQUIRED);
  EXPECT_TRUE(lease.IsValid());
  EXPECT_TRUE(publication.HasOutstandingReadOwnership())
      << "provisional ownership exists before MarkReadPending";
  EXPECT_EQ(publication.PollReadCompletions(), VulkanCompletedVideoTargetReadStatus::PROVISIONAL)
      << "CPU-side ownership is reported separately from GPU completion";

  VulkanCompletionToken token;
  ASSERT_EQ(completion->IssueMarker(token), VulkanCompletionIssueStatus::SUCCESS);
  ASSERT_EQ(lease.MarkReadPending(token), VulkanCompletedVideoTargetReadStatus::ACQUIRED);
  EXPECT_FALSE(lease.IsValid());
  EXPECT_TRUE(publication.HasOutstandingReadOwnership())
      << "GPU submission transfers, rather than drops, provider ownership";
  EXPECT_EQ(publication.PollReadCompletions(), VulkanCompletedVideoTargetReadStatus::PENDING);
  EXPECT_TRUE(publication.HasOutstandingReadOwnership());

  fixture.stateValue.counter = token.timelineValue;
  EXPECT_EQ(publication.PollReadCompletions(), VulkanCompletedVideoTargetReadStatus::COMPLETE);
  EXPECT_FALSE(publication.HasOutstandingReadOwnership());
}

TEST(VulkanCompletedVideoTargetPublicationTest,
     ProvisionalReadCanBeCancelledBeforeGpuSubmission)
{
  Fixture fixture;
  const auto reservation = fixture.pool.Reserve(fixture.slot, fixture.source, {},
                                                [&] { return fixture.MakeTarget(); });
  ASSERT_TRUE(reservation.IsAccepted());
  const RendererWorkIdentity work{fixture.slot, fixture.resource, 55, {}};
  ASSERT_TRUE(fixture.pool.Commit(reservation, work));
  Complete(fixture, *reservation.target, work);

  VulkanCompletedVideoTargetPublication publication;
  ASSERT_EQ(publication.Publish(fixture.pool, *reservation.target,
                                Candidate(fixture, *reservation.target, work),
                                VideoSourceLifetimeIdentity::FromPicture(fixture.source)),
            VulkanCompletedVideoTargetPublicationStatus::SUCCESS);
  auto completion = fixture.MakeCompletion();
  ASSERT_TRUE(completion);

  VulkanCompletedVideoTargetReadLease lease;
  ASSERT_EQ(publication.AcquireStableRead(Context(), fixture.source, *completion, lease),
            VulkanCompletedVideoTargetReadStatus::ACQUIRED);
  EXPECT_TRUE(publication.HasOutstandingReadOwnership())
      << "cancellation starts from a provider-accounted provisional read";

  const auto releaseStatus = lease.ReleaseUnconsumed();
  EXPECT_EQ(releaseStatus, VulkanCompletedVideoTargetReadStatus::ACQUIRED);
  if (releaseStatus != VulkanCompletedVideoTargetReadStatus::ACQUIRED)
    return;

  EXPECT_FALSE(lease.IsValid());
  EXPECT_FALSE(publication.HasOutstandingReadOwnership());
  ASSERT_TRUE(publication.RetireSource(fixture.source));
  fixture.pool.Reclaim(Context());
  EXPECT_EQ(fixture.pool.Find(work), nullptr)
      << "a canceled provisional read does not remain pinned after publication retirement";
}

TEST(VulkanCompletedVideoTargetPublicationTest,
     DestroyingProvisionalLeaseCancelsItsProviderOwnedUse)
{
  Fixture fixture;
  const auto reservation = fixture.pool.Reserve(fixture.slot, fixture.source, {},
                                                [&] { return fixture.MakeTarget(); });
  ASSERT_TRUE(reservation.IsAccepted());
  const RendererWorkIdentity work{fixture.slot, fixture.resource, 56, {}};
  ASSERT_TRUE(fixture.pool.Commit(reservation, work));
  Complete(fixture, *reservation.target, work);

  VulkanCompletedVideoTargetPublication publication;
  ASSERT_EQ(publication.Publish(fixture.pool, *reservation.target,
                                Candidate(fixture, *reservation.target, work),
                                VideoSourceLifetimeIdentity::FromPicture(fixture.source)),
            VulkanCompletedVideoTargetPublicationStatus::SUCCESS);
  auto completion = fixture.MakeCompletion();
  ASSERT_TRUE(completion);
  {
    VulkanCompletedVideoTargetReadLease lease;
    ASSERT_EQ(publication.AcquireStableRead(Context(), fixture.source, *completion, lease),
              VulkanCompletedVideoTargetReadStatus::ACQUIRED);
    EXPECT_TRUE(publication.HasOutstandingReadOwnership());
  }

  EXPECT_FALSE(publication.HasOutstandingReadOwnership());
  ASSERT_TRUE(reservation.target->CurrentContent());
  EXPECT_EQ(reservation.target->CurrentContent()->lifecycle,
            RenderTargetContentLifecycle::PRESENTABLE);
  EXPECT_EQ(reservation.target->OutstandingUseCount(), 0u);
}

TEST(VulkanCompletedVideoTargetPublicationTest,
     MoveAssigningActiveLeaseCancelsOldUseAndKeepsMovedUseExact)
{
  Fixture fixture;
  const VideoPictureIdentity sourceA = fixture.source;
  const VideoPictureIdentity sourceB{2, 4, 3};
  const RendererSlotHandle slotB{1, 1};
  const auto resourceB = PresentationResourceLease::Primary({1, 1});

  const auto reservationA = fixture.pool.Reserve(
      fixture.slot, sourceA, {}, [&] { return fixture.MakeTarget(); });
  ASSERT_TRUE(reservationA.IsAccepted());
  const RendererWorkIdentity workA{fixture.slot, fixture.resource, 57, {}};
  ASSERT_TRUE(fixture.pool.Commit(reservationA, workA));
  Complete(fixture, *reservationA.target, workA, sourceA);

  const auto reservationB = fixture.pool.Reserve(
      slotB, sourceB, {}, [&] { return fixture.MakeTarget(); });
  ASSERT_TRUE(reservationB.IsAccepted());
  const RendererWorkIdentity workB{slotB, resourceB, 58, {}};
  ASSERT_TRUE(fixture.pool.Commit(reservationB, workB));
  Complete(fixture, *reservationB.target, workB, sourceB);

  VulkanCompletedVideoTargetPublication publication;
  ASSERT_EQ(publication.Publish(fixture.pool, *reservationA.target,
                                Candidate(fixture, *reservationA.target, workA, sourceA),
                                VideoSourceLifetimeIdentity::FromPicture(sourceA)),
            VulkanCompletedVideoTargetPublicationStatus::SUCCESS);
  ASSERT_EQ(publication.Publish(fixture.pool, *reservationB.target,
                                Candidate(fixture, *reservationB.target, workB, sourceB),
                                VideoSourceLifetimeIdentity::FromPicture(sourceB)),
            VulkanCompletedVideoTargetPublicationStatus::SUCCESS);
  auto completion = fixture.MakeCompletion();
  ASSERT_TRUE(completion);

  VulkanCompletedVideoTargetReadLease destination;
  VulkanCompletedVideoTargetReadLease source;
  ASSERT_EQ(publication.AcquireStableRead(Context(), sourceA, *completion, destination),
            VulkanCompletedVideoTargetReadStatus::ACQUIRED);
  ASSERT_EQ(publication.AcquireStableRead(Context(), sourceB, *completion, source),
            VulkanCompletedVideoTargetReadStatus::ACQUIRED);
  destination = std::move(source);

  EXPECT_FALSE(source.IsValid());
  ASSERT_TRUE(destination.IsValid());
  EXPECT_EQ(destination.View().source, sourceB);
  EXPECT_TRUE(publication.HasOutstandingReadOwnership());
  ASSERT_TRUE(reservationA.target->CurrentContent());
  EXPECT_EQ(reservationA.target->CurrentContent()->lifecycle,
            RenderTargetContentLifecycle::PRESENTABLE);
  ASSERT_TRUE(reservationB.target->CurrentContent());
  EXPECT_EQ(reservationB.target->CurrentContent()->lifecycle,
            RenderTargetContentLifecycle::PRESENTATION_RESERVED);

  VulkanCompletionToken token;
  ASSERT_EQ(completion->IssueMarker(token), VulkanCompletionIssueStatus::SUCCESS);
  ASSERT_EQ(destination.MarkReadPending(token), VulkanCompletedVideoTargetReadStatus::ACQUIRED);
  ASSERT_TRUE(publication.RetireSource(sourceA));
  ASSERT_TRUE(publication.RetireSource(sourceB));
  fixture.pool.Reclaim(Context());
  EXPECT_EQ(fixture.pool.Find(workA), nullptr);
  EXPECT_EQ(fixture.pool.Find(workB), reservationB.target);
  EXPECT_TRUE(publication.HasOutstandingReadOwnership());

  fixture.stateValue.counter = token.timelineValue;
  EXPECT_EQ(publication.PollReadCompletions(), VulkanCompletedVideoTargetReadStatus::COMPLETE);
  EXPECT_FALSE(publication.HasOutstandingReadOwnership());
  fixture.pool.Reclaim(Context());
  EXPECT_EQ(fixture.pool.Find(workB), nullptr);
}

TEST(VulkanCompletedVideoTargetPublicationTest,
     RetiringFieldZeroKeepsFieldOnePublicationAndReadIndependent)
{
  Fixture fixture;
  const auto source = fixture.source;
  const auto sourceScan = MakeVideoSourceScanStateFromFrame(true, true);
  const auto qualification = MakeVideoFieldProcessingRequirement(
      sourceScan, MakeVideoExecutionScanStateFromSource(sourceScan),
      MakeVideoSourceTemporalState(25, 1, false, false, 0),
      VideoScanDeinterlaceIntent::RENDER_BOB, source, 2'000'000);
  const auto field0 = MakeVideoFieldOutputOperationIdentity(qualification, source, 17, 23, 0);
  const auto field1 = MakeVideoFieldOutputOperationIdentity(qualification, source, 17, 23, 1);
  ASSERT_TRUE(field0);
  ASSERT_TRUE(field1);
  const RendererFieldRealizationIdentity realization0{
      field0->sample.IsTopField() ? RendererFieldSelection::TOP : RendererFieldSelection::BOTTOM,
      RendererFieldPass::FIELD0, *field0};
  const RendererFieldRealizationIdentity realization1{
      field1->sample.IsTopField() ? RendererFieldSelection::TOP : RendererFieldSelection::BOTTOM,
      RendererFieldPass::FIELD1, *field1};
  ASSERT_TRUE(realization0.IsQualifiedOutputOperationValid());
  ASSERT_TRUE(realization1.IsQualifiedOutputOperationValid());

  const auto reservation0 = fixture.pool.Reserve(
      fixture.slot, source, realization0, [&] { return fixture.MakeTarget(); });
  ASSERT_TRUE(reservation0.IsAccepted());
  const RendererWorkIdentity work0{fixture.slot, fixture.resource, 59, realization0};
  ASSERT_TRUE(fixture.pool.Commit(reservation0, work0));
  Complete(fixture, *reservation0.target, work0, source);

  const auto reservation1 = fixture.pool.Reserve(
      fixture.slot, source, realization1, [&] { return fixture.MakeTarget(); });
  ASSERT_TRUE(reservation1.IsAccepted());
  const RendererWorkIdentity work1{fixture.slot, fixture.resource, 60, realization1};
  ASSERT_TRUE(fixture.pool.Commit(reservation1, work1));
  Complete(fixture, *reservation1.target, work1, source);

  auto ticket = Ticket(fixture);
  ticket.rendererExecutionGeneration = 17;
  ticket.runtimeGeneration = 23;
  auto candidate0 = Candidate(fixture, *reservation0.target, work0, source);
  candidate0.workTicket = ticket;
  auto candidate1 = Candidate(fixture, *reservation1.target, work1, source);
  candidate1.workTicket = ticket;
  VulkanCompletedVideoTargetPublication publication;
  ASSERT_EQ(publication.Publish(fixture.pool, *reservation0.target, candidate0,
                                VideoSourceLifetimeIdentity::FromPicture(source)),
            VulkanCompletedVideoTargetPublicationStatus::SUCCESS);
  ASSERT_EQ(publication.Publish(fixture.pool, *reservation1.target, candidate1,
                                VideoSourceLifetimeIdentity::FromPicture(source)),
            VulkanCompletedVideoTargetPublicationStatus::SUCCESS);

  auto completion = fixture.MakeCompletion();
  ASSERT_TRUE(completion);
  const auto snapshot0 = publication.ObserveExact(source, *field0, 23, 17);
  const auto snapshot1 = publication.ObserveExact(source, *field1, 23, 17);
  ASSERT_TRUE(snapshot0);
  ASSERT_TRUE(snapshot1);
  EXPECT_NE(snapshot0->key.publicationIdentity, snapshot1->key.publicationIdentity);
  VulkanCompletedVideoTargetReadLease read0;
  ASSERT_EQ(publication.AcquireStableRead(*snapshot0, Context(), *completion, read0),
            VulkanCompletedVideoTargetReadStatus::ACQUIRED);
  EXPECT_TRUE(publication.IsExactReadLease(*snapshot0, read0));
  ASSERT_TRUE(publication.RetireOutput(*field0));
  EXPECT_EQ(publication.FindExact(source, *field0), nullptr);
  VulkanCompletedVideoTargetReadLease staleRead0;
  EXPECT_EQ(publication.AcquireStableRead(*snapshot0, Context(), *completion, staleRead0),
            VulkanCompletedVideoTargetReadStatus::STALE_PUBLICATION);
  const auto* retainedField1 = publication.FindExact(source, *field1);
  ASSERT_NE(retainedField1, nullptr);
  EXPECT_EQ(retainedField1->fieldOutputOperation, field1);
  EXPECT_TRUE(publication.HasOutstandingReadOwnership());

  VulkanCompletedVideoTargetReadLease read1;
  ASSERT_EQ(publication.AcquireStableRead(*snapshot1, Context(), *completion, read1),
            VulkanCompletedVideoTargetReadStatus::ACQUIRED);
  EXPECT_TRUE(publication.IsExactReadLease(*snapshot1, read1));
  EXPECT_EQ(read1.View().fieldOutputOperation, field1);
  VulkanCompletionToken token;
  ASSERT_EQ(completion->IssueMarker(token), VulkanCompletionIssueStatus::SUCCESS);
  ASSERT_EQ(read0.MarkReadPending(token), VulkanCompletedVideoTargetReadStatus::ACQUIRED);
  ASSERT_EQ(read1.ReleaseUnconsumed(), VulkanCompletedVideoTargetReadStatus::ACQUIRED);
  fixture.stateValue.counter = token.timelineValue;
  EXPECT_EQ(publication.PollReadCompletions(), VulkanCompletedVideoTargetReadStatus::COMPLETE);
  fixture.pool.Reclaim(Context());
  EXPECT_EQ(fixture.pool.Find(work0), nullptr);
  EXPECT_EQ(fixture.pool.Find(work1), reservation1.target);
}

TEST(VulkanCompletedVideoTargetPublicationTest,
     ReadOwnershipAllocationFailureLeavesTargetUnreserved)
{
  Fixture fixture;
  const auto reservation = fixture.pool.Reserve(fixture.slot, fixture.source, {},
                                                [&] { return fixture.MakeTarget(); });
  ASSERT_TRUE(reservation.IsAccepted());
  const RendererWorkIdentity work{fixture.slot, fixture.resource, 61, {}};
  ASSERT_TRUE(fixture.pool.Commit(reservation, work));
  Complete(fixture, *reservation.target, work);

  VulkanCompletedVideoTargetPublication publication;
  ASSERT_EQ(publication.Publish(fixture.pool, *reservation.target,
                                Candidate(fixture, *reservation.target, work),
                                VideoSourceLifetimeIdentity::FromPicture(fixture.source)),
            VulkanCompletedVideoTargetPublicationStatus::SUCCESS);
  auto completion = fixture.MakeCompletion();
  ASSERT_TRUE(completion);
  ASSERT_TRUE(reservation.target->CurrentContent());
  const auto originalUseCount = reservation.target->OutstandingUseCount();
  EXPECT_EQ(reservation.target->CurrentContent()->lifecycle,
            RenderTargetContentLifecycle::PRESENTABLE);

  KODI::RENDERING::VULKAN::TEST::VulkanCompletedVideoTargetPublicationTestAccess::
      FailNextReadOwnershipRegistration(publication);
  VulkanCompletedVideoTargetReadLease failedLease;
  EXPECT_EQ(publication.AcquireStableRead(Context(), fixture.source, *completion, failedLease),
            VulkanCompletedVideoTargetReadStatus::ALLOCATION_FAILED);
  EXPECT_FALSE(failedLease.IsValid());
  EXPECT_FALSE(publication.HasOutstandingReadOwnership());
  ASSERT_TRUE(reservation.target->CurrentContent());
  EXPECT_EQ(reservation.target->CurrentContent()->lifecycle,
            RenderTargetContentLifecycle::PRESENTABLE);
  EXPECT_EQ(reservation.target->OutstandingUseCount(), originalUseCount)
      << "failed provider bookkeeping must be rejected before target-use registration";

  KODI::RENDERING::VULKAN::TEST::VulkanCompletedVideoTargetPublicationTestAccess::
      FailNextPresenterUseRegistration(*reservation.target);
  VulkanCompletedVideoTargetReadLease failedTargetUseLease;
  EXPECT_EQ(publication.AcquireStableRead(Context(), fixture.source, *completion,
                                          failedTargetUseLease),
            VulkanCompletedVideoTargetReadStatus::ALLOCATION_FAILED);
  EXPECT_FALSE(failedTargetUseLease.IsValid());
  EXPECT_FALSE(publication.HasOutstandingReadOwnership())
      << "failed target-use insertion must roll back its staged provider record";
  ASSERT_TRUE(reservation.target->CurrentContent());
  EXPECT_EQ(reservation.target->CurrentContent()->lifecycle,
            RenderTargetContentLifecycle::PRESENTABLE);
  EXPECT_EQ(reservation.target->OutstandingUseCount(), originalUseCount);

  VulkanCompletedVideoTargetReadLease succeedingLease;
  ASSERT_EQ(publication.AcquireStableRead(Context(), fixture.source, *completion,
                                          succeedingLease),
            VulkanCompletedVideoTargetReadStatus::ACQUIRED);
  EXPECT_TRUE(publication.HasOutstandingReadOwnership());
  ASSERT_EQ(succeedingLease.ReleaseUnconsumed(),
            VulkanCompletedVideoTargetReadStatus::ACQUIRED);
  EXPECT_FALSE(publication.HasOutstandingReadOwnership());
}

namespace
{
//! Records how lease operations use the owner's operation order.
class RecordingOperationOrder final : public IVulkanCompletedVideoTargetOperationOrder
{
public:
  bool EnterLeaseOperation() noexcept override
  {
    ++enters;
    if (alreadyHeldByCaller)
      return false;
    ++depth;
    maxDepth = std::max(maxDepth, depth);
    return true;
  }
  void LeaveLeaseOperation() noexcept override
  {
    ++leaves;
    --depth;
  }

  int enters{};
  int leaves{};
  int depth{};
  int maxDepth{};
  bool alreadyHeldByCaller{};
};
} // namespace

TEST(VulkanCompletedVideoTargetPublicationTest,
     EveryReadLeaseOperationHoldsTheOwnersOperationOrder)
{
  Fixture fixture;
  const auto reservation = fixture.pool.Reserve(fixture.slot, fixture.source, {},
                                                [&] { return fixture.MakeTarget(); });
  ASSERT_TRUE(reservation.IsAccepted());
  const RendererWorkIdentity work{fixture.slot, fixture.resource, 9, {}};
  ASSERT_TRUE(fixture.pool.Commit(reservation, work));
  Complete(fixture, *reservation.target, work);

  VulkanCompletedVideoTargetPublication publication;
  RecordingOperationOrder order;
  publication.BindOperationOrder(&order);
  ASSERT_EQ(publication.Publish(fixture.pool, *reservation.target,
                                Candidate(fixture, *reservation.target, work),
                                VideoSourceLifetimeIdentity::FromPicture(fixture.source)),
            VulkanCompletedVideoTargetPublicationStatus::SUCCESS);
  auto completion = fixture.MakeCompletion();
  ASSERT_TRUE(completion);
  // Publication and acquisition belong to the owner's own transactions; they are not lease
  // operations and are ordered by the owner.
  EXPECT_EQ(order.enters, 0);

  {
    VulkanCompletedVideoTargetReadLease released;
    ASSERT_EQ(publication.AcquireStableRead(Context(), fixture.source, *completion, released),
              VulkanCompletedVideoTargetReadStatus::ACQUIRED);
    ASSERT_EQ(released.ReleaseUnconsumed(), VulkanCompletedVideoTargetReadStatus::ACQUIRED);
    EXPECT_EQ(order.enters, 1);
    EXPECT_EQ(order.leaves, 1);
  }
  // The released lease's destructor has nothing left to order.
  EXPECT_EQ(order.enters, 1);

  {
    VulkanCompletedVideoTargetReadLease abandoned;
    ASSERT_EQ(publication.AcquireStableRead(Context(), fixture.source, *completion, abandoned),
              VulkanCompletedVideoTargetReadStatus::ACQUIRED);
  }
  // Destroying an active lease abandons it inside the order.
  EXPECT_EQ(order.enters, 2);
  EXPECT_EQ(order.leaves, 2);

  VulkanCompletedVideoTargetReadLease pending;
  ASSERT_EQ(publication.AcquireStableRead(Context(), fixture.source, *completion, pending),
            VulkanCompletedVideoTargetReadStatus::ACQUIRED);
  VulkanCompletionToken token;
  ASSERT_EQ(completion->IssueMarker(token), VulkanCompletionIssueStatus::SUCCESS);
  ASSERT_EQ(pending.MarkReadPending(token), VulkanCompletedVideoTargetReadStatus::ACQUIRED);
  EXPECT_EQ(order.enters, 3);
  EXPECT_EQ(order.leaves, 3);
  EXPECT_EQ(order.depth, 0);
  EXPECT_EQ(order.maxDepth, 1);

  // A lease operation issued while its caller already holds the order (inside the owner's own
  // transaction) re-enters without acquiring and so must not release on the way out.
  fixture.stateValue.counter = token.timelineValue;
  EXPECT_EQ(publication.PollReadCompletions(), VulkanCompletedVideoTargetReadStatus::COMPLETE);
  VulkanCompletedVideoTargetReadLease nested;
  ASSERT_EQ(publication.AcquireStableRead(Context(), fixture.source, *completion, nested),
            VulkanCompletedVideoTargetReadStatus::ACQUIRED);
  order.alreadyHeldByCaller = true;
  ASSERT_EQ(nested.ReleaseUnconsumed(), VulkanCompletedVideoTargetReadStatus::ACQUIRED);
  EXPECT_EQ(order.enters, 4);
  EXPECT_EQ(order.leaves, 3);
  order.alreadyHeldByCaller = false;

  publication.BindOperationOrder(nullptr);
}

TEST(VulkanCompletedVideoTargetPublicationTest,
     SuccessorTicketPublicationCoexistsUntilThePredecessorIsRetired)
{
  Fixture fixture;
  const auto source = fixture.source;

  const auto reservation0 =
      fixture.pool.Reserve(fixture.slot, source, {}, [&] { return fixture.MakeTarget(); });
  ASSERT_TRUE(reservation0.IsAccepted());
  const RendererWorkIdentity work0{fixture.slot, fixture.resource, 51, {}};
  ASSERT_TRUE(fixture.pool.Commit(reservation0, work0));
  Complete(fixture, *reservation0.target, work0, source);

  const auto reservation1 =
      fixture.pool.Reserve(fixture.slot, source, {}, [&] { return fixture.MakeTarget(); });
  ASSERT_TRUE(reservation1.IsAccepted());
  const RendererWorkIdentity work1{fixture.slot, fixture.resource, 52, {}};
  ASSERT_TRUE(fixture.pool.Commit(reservation1, work1));
  Complete(fixture, *reservation1.target, work1, source);

  const auto predecessor = Ticket(fixture);
  auto successor = predecessor;
  successor.identity.value = predecessor.identity.value + 1;
  ASSERT_TRUE(successor.IsValid());

  VulkanCompletedVideoTargetPublication publication;
  auto candidate0 = Candidate(fixture, *reservation0.target, work0, source);
  candidate0.workTicket = predecessor;
  ASSERT_EQ(publication.Publish(fixture.pool, *reservation0.target, candidate0,
                                VideoSourceLifetimeIdentity::FromPicture(source)),
            VulkanCompletedVideoTargetPublicationStatus::SUCCESS);

  VideoPresentationInfo current;
  current.valid = true;
  current.current = true;
  current.identity = source;
  current.handle = predecessor.handle;
  current.workTicket = predecessor;
  const auto* const before = publication.FindExactCurrent(current);
  ASSERT_NE(before, nullptr);

  // The successor's re-execution completes while RenderManager still presents the predecessor.
  auto candidate1 = Candidate(fixture, *reservation1.target, work1, source);
  candidate1.workTicket = successor;
  candidate1.producerCompletion.timelineValue = 10;
  ASSERT_EQ(publication.Publish(fixture.pool, *reservation1.target, candidate1,
                                VideoSourceLifetimeIdentity::FromPicture(source)),
            VulkanCompletedVideoTargetPublicationStatus::SUCCESS);

  const auto* const stillPredecessor = publication.FindExactCurrent(current);
  ASSERT_NE(stillPredecessor, nullptr) << "a completed successor must not hide the presented one";
  EXPECT_EQ(stillPredecessor->workTicket, std::optional{predecessor});
  EXPECT_EQ(stillPredecessor->work, work0);
  const auto predecessorSnapshot = publication.ObserveExactCurrent(current, 1);
  ASSERT_TRUE(predecessorSnapshot);
  EXPECT_EQ(predecessorSnapshot->key.work, work0);

  // Promotion: RenderManager's current ticket becomes the successor.
  current.workTicket = successor;
  const auto* const promoted = publication.FindExactCurrent(current);
  ASSERT_NE(promoted, nullptr);
  EXPECT_EQ(promoted->work, work1);
  EXPECT_NE(promoted->image, stillPredecessor->image);
  ASSERT_TRUE(publication.Current());
  EXPECT_EQ(publication.Current()->work, work1);
  ASSERT_NE(publication.FindExact(source), nullptr);
  EXPECT_EQ(publication.FindExact(source)->work, work1)
      << "the source-only accessor names the newest publication, like CURRENT";

  EXPECT_FALSE(publication.RetireSupersededSourceWork(source, predecessor))
      << "retiring everything except the predecessor would retire the newer successor";
  ASSERT_TRUE(publication.FindExactForTicket(source, successor));
  EXPECT_TRUE(publication.RetireSupersededSourceWork(source, successor));
  EXPECT_EQ(publication.FindExactForTicket(source, predecessor), nullptr);
  ASSERT_NE(publication.FindExactCurrent(current), nullptr);
  EXPECT_EQ(publication.FindExactCurrent(current)->work, work1);
  EXPECT_FALSE(publication.RetireSupersededSourceWork(source, successor))
      << "the predecessor retires exactly once";

  auto unknown = successor;
  unknown.identity.value += 7;
  EXPECT_FALSE(publication.RetireSupersededSourceWork(source, unknown))
      << "an unpublished ticket cannot retire the publication that is presented";
  EXPECT_NE(publication.FindExactCurrent(current), nullptr);
}

TEST(VulkanCompletedVideoTargetPublicationTest, IndependentSelectedPublicationRequiresExactResolvedResource)
{
  Fixture fixture;
  const auto reservation = fixture.pool.Reserve(fixture.slot, fixture.source, {},
                                                [&] { return fixture.MakeTarget(); });
  ASSERT_TRUE(reservation.IsAccepted());
  const RendererWorkIdentity work{fixture.slot, fixture.resource, 31, {}};
  ASSERT_TRUE(fixture.pool.Commit(reservation, work));
  Complete(fixture, *reservation.target, work);
  VulkanCompletedVideoTargetPublication publication;
  auto candidate = Candidate(fixture, *reservation.target, work);
  const auto ticket = Ticket(fixture);
  candidate.workTicket = ticket;
  ASSERT_EQ(publication.Publish(fixture.pool, *reservation.target, candidate,
                                VideoSourceLifetimeIdentity::FromPicture(fixture.source)),
            VulkanCompletedVideoTargetPublicationStatus::SUCCESS);
  VideoPresentationInfo current;
  current.valid = true;
  current.current = true;
  current.identity = fixture.source;
  current.workTicket = ticket;
  current.handle = ticket.handle;
  ASSERT_TRUE(current.IsCurrent());
  const auto exact = publication.ObserveExactCurrentSource(current, ticket.runtimeGeneration);
  ASSERT_TRUE(exact);
  VideoSourceGeometry source;
  source.frame = fixture.source;
  source.layout.kind = VideoSourceLayoutKind::PLATFORM_OPAQUE;
  source.layout.decodedWidth = source.layout.codedWidth = source.layout.visibleWidth = 16;
  source.layout.decodedHeight = source.layout.codedHeight = source.layout.visibleHeight = 16;
  source.sampleAspectRatio = {1, 1, VideoSourceFactOrigin::CODEC};
  source.orientationOrigin = VideoSourceFactOrigin::DEFAULTED;
  current.geometryPublication = MakeVideoPresentationGeometryPublication(
      source, {{0, 0, 16, 16}, {0, 0, 16, 16}, {0, 0, 16, 16},
               VideoQuarterTurn::DEG_0, VideoSpatialWarp::LINEAR, {1}});
  ASSERT_TRUE(current.geometryPublication);
  const auto frame = ResolveVulkanRuntimeVideoFrame(
      *current.geometryPublication, ticket.rendererExecutionGeneration, ticket.runtimeGeneration,
      ticket.presentationTargetIdentity, {ticket.presentationTargetGeneration}, {16, 16},
      {{exact->key.targetGeneration, exact->key.imageGeneration}, {16, 16}}, ticket);
  ASSERT_TRUE(frame);
  EXPECT_TRUE(frame->MatchesIndependentSelectedPublication(current, ticket, *exact));
  auto stale = current;
  stale.current = false;
  EXPECT_FALSE(frame->MatchesIndependentSelectedPublication(stale, ticket, *exact));
  EXPECT_FALSE(frame->MatchesIndependentSelectedPublication(stale, ticket, *exact, true));
  stale.presentationEligibility = VideoPresentationEligibilityState::ELIGIBLE;
  stale.presentationEligibilityReason = VideoPresentationEligibilityReason::SCHEDULER_RETAINED_NEAR_DUE;
  EXPECT_TRUE(frame->MatchesIndependentSelectedPublication(stale, ticket, *exact, true));
  stale.presentationEligibilityReason =
      VideoPresentationEligibilityReason::SCHEDULER_RETAINED_OUTPUT_PENDING;
  EXPECT_TRUE(frame->MatchesIndependentSelectedPublication(stale, ticket, *exact, true));
  stale.presentationEligibilityReason = VideoPresentationEligibilityReason::WORK_TERMINAL;
  EXPECT_FALSE(frame->MatchesIndependentSelectedPublication(stale, ticket, *exact, true));
  EXPECT_FALSE(frame->MatchesIndependentSelectedPublication(stale, ticket, *exact));
  EXPECT_FALSE(frame->MatchesIndependentSelectedPublication(current, ticket, *exact, true));
  auto retained = stale;
  ++retained.geometryPublication->semantic.identity.value;
  EXPECT_FALSE(frame->MatchesIndependentSelectedPublication(retained, ticket, *exact, true));
  retained = stale;
  ++retained.workTicket->identity.value;
  EXPECT_FALSE(frame->MatchesIndependentSelectedPublication(retained, ticket, *exact, true));
  retained = stale;
  retained.fieldRequirement.deinterlace = VideoScanDeinterlaceIntent::RENDER_BOB;
  EXPECT_FALSE(frame->MatchesIndependentSelectedPublication(retained, ticket, *exact, true));
  auto staleResource = *exact;
  ++staleResource.key.imageGeneration;
  EXPECT_FALSE(frame->MatchesIndependentSelectedPublication(stale, ticket, staleResource, true));
  stale = current;
  ++stale.workTicket->identity.value;
  EXPECT_FALSE(frame->MatchesIndependentSelectedPublication(stale, ticket, *exact));
  stale = current;
  ++stale.geometryPublication->semantic.identity.value;
  EXPECT_FALSE(frame->MatchesIndependentSelectedPublication(stale, ticket, *exact));
  stale = current;
  stale.fieldRequirement.deinterlace = VideoScanDeinterlaceIntent::RENDER_BOB;
  EXPECT_FALSE(frame->MatchesIndependentSelectedPublication(stale, ticket, *exact));
  auto changed = *exact;
  ++changed.key.imageGeneration;
  EXPECT_FALSE(frame->MatchesIndependentSelectedPublication(current, ticket, changed));
  changed = *exact;
  ++changed.key.targetGeneration;
  EXPECT_FALSE(frame->MatchesIndependentSelectedPublication(current, ticket, changed));
  changed = *exact;
  ++changed.key.workTicket->identity.value;
  EXPECT_FALSE(frame->MatchesIndependentSelectedPublication(current, ticket, changed));
  changed = *exact;
  ++changed.extent.width;
  EXPECT_FALSE(frame->MatchesIndependentSelectedPublication(current, ticket, changed));
}
