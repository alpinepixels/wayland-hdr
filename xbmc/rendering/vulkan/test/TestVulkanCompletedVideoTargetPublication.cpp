#include "rendering/vulkan/VulkanCompletedVideoTargetPublication.h"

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
const pl_tex Texture = reinterpret_cast<pl_tex>(0x61);
const VkSemaphore Marker = reinterpret_cast<VkSemaphore>(0x71);

GraphicsExecutionContextIdentity Context()
{
  return {GraphicsBackendType::VULKAN, GraphicsPhysicalDeviceIdentity{13}, 7};
}

struct State
{
  VkPhysicalDeviceMemoryProperties memory{};
  VkImageFormatProperties format{{4096, 4096, 1}, 1, 1, VK_SAMPLE_COUNT_1_BIT, 0};
  VkMemoryRequirements requirements{4096, 256, 1};
  uint64_t counter{};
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
  *image = Image;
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
  *memory = Memory;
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
  *view = View;
  return VK_SUCCESS;
}
VKAPI_ATTR void VKAPI_CALL DestroyView(VkDevice, VkImageView, const VkAllocationCallbacks*) {}

VulkanOwnedImageNativeApi ImageApi()
{
  return {GetFormat, GetMemory, CreateImage, DestroyImage, GetRequirements, Allocate, Free,
          Bind, CreateView, DestroyView};
}
pl_tex Wrap(pl_gpu, const pl_vulkan_wrap_params*) { return Texture; }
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

  std::unique_ptr<LibplaceboRenderTargetResource> MakeTarget()
  {
    auto result = provider.Create(Backend(), {Context(), 16, 16});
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
  const auto candidate = Candidate(fixture, *reservation.target, work);
  EXPECT_EQ(publication.Publish(fixture.pool, *reservation.target, candidate,
                                VideoSourceLifetimeIdentity::FromPicture(fixture.source)),
            VulkanCompletedVideoTargetPublicationStatus::SUCCESS);
  ASSERT_TRUE(publication.Current());
  EXPECT_EQ(publication.Current()->image, Image);
  EXPECT_EQ(publication.Current()->consumerImageView, View);
  EXPECT_EQ(publication.Current()->consumerLayout, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
  EXPECT_EQ(publication.Publish(fixture.pool, *reservation.target, candidate,
                                VideoSourceLifetimeIdentity::FromPicture(fixture.source)),
            VulkanCompletedVideoTargetPublicationStatus::ALREADY_CURRENT);
  EXPECT_EQ(fixture.pool.Reserve({1, 2}, {1, 3, 3}, {}, [&] { return fixture.MakeTarget(); }).status,
            IsolatedTargetReservationStatus::ACCEPTED);
  publication.Invalidate();
  EXPECT_FALSE(publication.Current());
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
