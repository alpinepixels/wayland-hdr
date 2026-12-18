#include "rendering/vulkan/wayland/VulkanWaylandOutputRealization.h"
#include "rendering/vulkan/wayland/VulkanGamescopePqActivation.h"
#include "rendering/vulkan/VulkanWaylandSwapchain.h"
#include "windowing/wayland/GamescopeHdrPolicyBridge.h"

#include <gtest/gtest.h>

#include <algorithm>

#include <limits>

using namespace KODI::RENDERING;
using namespace KODI::RENDERING::VULKAN;
using namespace KODI::VIDEO;

namespace
{
GraphicsExecutionContextIdentity Context()
{
  return {GraphicsBackendType::VULKAN, GraphicsPhysicalDeviceIdentity{11}, 23};
}

VulkanOutputTransformContract Contract(OutputEncoding encoding = OutputEncoding::SDR_BT709,
                                       uint8_t depth = 8,
                                       OutputColorRange range = OutputColorRange::FULL)
{
  VulkanOutputTransformContract value;
  value.inputTarget = {1, 2, 3, 4, 5, Context()};
  value.inputExecutionContext = Context();
  value.inputExtent = {1920, 1080};
  value.inputFormat = VK_FORMAT_R16G16B16A16_SFLOAT;
  value.inputLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
  value.inputMode = encoding == OutputEncoding::SDR_BT709
                        ? VulkanCompositionWorkingMode::SDR_LINEAR_BT709
                        : VulkanCompositionWorkingMode::HDR_LINEAR_BT2020;
  value.inputReferenceWhiteIsSdr = true;
  value.inputPremultipliedAlpha = true;
  value.surfaceEncoding = encoding == OutputEncoding::SDR_BT709 ? OutputSurfaceEncoding::SDR
                                                                : OutputSurfaceEncoding::PQ;
  value.primaries = encoding == OutputEncoding::SDR_BT709 ? OutputColorPrimaries::BT709
                                                          : OutputColorPrimaries::BT2020;
  value.transfer = encoding == OutputEncoding::SDR_BT709 ? OutputColorTransfer::SDR
                                                          : OutputColorTransfer::PQ;
  value.range = range;
  value.channelDepth = depth;
  value.encoding = encoding;
  value.outputWidth = 1920;
  value.outputHeight = 1080;
  value.targetFormat = VideoRenderTargetFormat::RGBA16_FLOAT_OR_BETTER;
  value.sdrReferenceWhiteNits = 203.0F;
  value.videoProvenance = KODI::VIDEO::VideoOutputContractGenerations{1, 2, 3, 4, 5, 6, 7,
                                                                    23, 8, 9};
  return value;
}

VulkanOutputTransformContract GuiOnlySdrContract()
{
  auto value = Contract();
  value.videoProvenance.reset();
  value.runtimeOutputRequest = KODI::WINDOWING::RuntimeOutputRequest{
      17, KODI::WINDOWING::RuntimeOutputDomain::SDR,
      KODI::WINDOWING::RuntimeOutputParticipants::GUI_ONLY};
  return value;
}

VulkanOutputTransformContract NativeSdrVideoContract()
{
  auto value = Contract();
  value.videoProvenance.reset();
  value.runtimeOutputRequest = KODI::WINDOWING::RuntimeOutputRequest{
      18, KODI::WINDOWING::RuntimeOutputDomain::SDR,
      KODI::WINDOWING::RuntimeOutputParticipants::VIDEO_GUI};
  KODI::VIDEO::PresentationTargetIdentity target;
  target.surface = {4};
  target.drawable = {5};
  target.output = {OutputSurfaceEncoding::SDR, OutputColorPrimaries::BT709,
                   OutputColorTransfer::SDR, OutputColorRange::FULL,
                   OutputEncoding::SDR_BT709};
  target.formatAlpha = {KODI::VIDEO::PresentationTargetComponentModel::RGB,
                        KODI::VIDEO::PresentationTargetPrecisionRequirement::UNKNOWN,
                        KODI::VIDEO::PresentationTargetAlphaRequirement::UNKNOWN};
  value.nativeSdrVideoPreparation = VulkanNativeSdrVideoPreparationIdentity{
      {2, 3, 4}, 9, {10, 11}, {12}, target};
  return value;
}

VulkanWaylandSurfaceSnapshot Surface(std::initializer_list<VkSurfaceFormatKHR> formats)
{
  VulkanWaylandSurfaceSnapshot value;
  value.generation = 4;
  value.capabilities.supportedUsageFlags = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT |
                                           VK_IMAGE_USAGE_TRANSFER_DST_BIT;
  value.capabilities.supportedCompositeAlpha = VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR;
  value.formats = formats;
  return value;
}

VkSurfaceFormatKHR Format(VkFormat format,
                          VkColorSpaceKHR colorSpace = VK_COLOR_SPACE_PASS_THROUGH_EXT)
{
  return {format, colorSpace};
}

VulkanWaylandSurfaceSnapshot CapabilitySurface(VulkanSwapchainColorSpaceExtension extension,
                                               std::initializer_list<VkSurfaceFormatKHR> formats)
{
  auto value = Surface(formats);
  value.colorSpaceExtension = extension;
  value.capabilities.currentExtent = {1920, 1080};
  value.capabilities.minImageCount = 1;
  return value;
}

// RADV/ANV on a colour-managed compositor: pass-through offered beside named colour spaces.
VulkanWaylandSurfaceSnapshot MesaNativeSurface()
{
  return CapabilitySurface(
      VulkanSwapchainColorSpaceExtension::ENABLED,
      {Format(VK_FORMAT_B8G8R8A8_UNORM, VK_COLOR_SPACE_SRGB_NONLINEAR_KHR),
       Format(VK_FORMAT_B8G8R8A8_UNORM), Format(VK_FORMAT_A2B10G10R10_UNORM_PACK32),
       Format(VK_FORMAT_A2B10G10R10_UNORM_PACK32, VK_COLOR_SPACE_HDR10_ST2084_EXT)});
}

// A driver without VK_EXT_swapchain_colorspace on Linux: SRGB_NONLINEAR is the only colour space.
VulkanWaylandSurfaceSnapshot MissingExtensionSurface()
{
  return CapabilitySurface(
      VulkanSwapchainColorSpaceExtension::ABSENT,
      {Format(VK_FORMAT_B8G8R8A8_UNORM, VK_COLOR_SPACE_SRGB_NONLINEAR_KHR),
       Format(VK_FORMAT_B8G8R8A8_SRGB, VK_COLOR_SPACE_SRGB_NONLINEAR_KHR),
       Format(VK_FORMAT_A2B10G10R10_UNORM_PACK32, VK_COLOR_SPACE_SRGB_NONLINEAR_KHR)});
}

// A WSI layer that signals HDR itself (Gamescope-style): named HDR colour spaces, no pass-through.
VulkanWaylandSurfaceSnapshot WsiManagedSurface()
{
  return CapabilitySurface(
      VulkanSwapchainColorSpaceExtension::ENABLED,
      {Format(VK_FORMAT_B8G8R8A8_UNORM, VK_COLOR_SPACE_SRGB_NONLINEAR_KHR),
       Format(VK_FORMAT_A2B10G10R10_UNORM_PACK32, VK_COLOR_SPACE_SRGB_NONLINEAR_KHR),
       Format(VK_FORMAT_A2B10G10R10_UNORM_PACK32, VK_COLOR_SPACE_HDR10_ST2084_EXT)});
}

VulkanWaylandPresentationRepresentation PqRepresentationFor(
    const VulkanWaylandOutputRealization& realization)
{
  return {MakeVulkanWaylandPresentationFormatContract(realization),
          realization.format,
          realization.colorSpace,
          {1920, 1080},
          VK_IMAGE_USAGE_TRANSFER_DST_BIT,
          2,
          VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR};
}
} // namespace

TEST(VulkanWaylandOutputRealizationTest, NativeLinearHdrFormatRequiresExactPassThroughPair)
{
  auto surface = MesaNativeSurface();
  surface.formats.push_back(Format(VK_FORMAT_R16G16B16A16_SFLOAT));
  const auto result = ResolveVulkanWaylandLinearHdrOutputRealization(
      OutputColorRange::FULL, Context(), surface);
  ASSERT_TRUE(result.IsValid());
  ASSERT_TRUE(result.realization->IsLinearHdrStorage());
  EXPECT_FALSE(result.realization->IsLinearSdrStorage());
  EXPECT_EQ(result.realization->transfer, OutputColorTransfer::PQ); // logical HDR
  const auto representation = PqRepresentationFor(*result.realization);
  ASSERT_TRUE(representation.IsValid());
  EXPECT_EQ(representation.signal.signal, VulkanWaylandPresentationSignal::HDR_LINEAR);
  EXPECT_FALSE(representation.signal.IsValidFor(VK_FORMAT_A2B10G10R10_UNORM_PACK32,
                                                 VK_COLOR_SPACE_PASS_THROUGH_EXT));
  EXPECT_FALSE(representation.signal.IsValidFor(VK_FORMAT_R16G16B16A16_SFLOAT,
                                                 VK_COLOR_SPACE_HDR10_ST2084_EXT));
  // The PQ representation owner revalidates both physical storages of the logical PQ output.
  EXPECT_EQ(result.realization->hdrPixelTransfer, VulkanHdrPixelTransfer::LINEAR);
  EXPECT_EQ(result.realization->channelDepth, 16);
  EXPECT_EQ(ValidateVulkanWaylandPqRepresentationCurrentness(representation, surface),
            VulkanWaylandPqRepresentationCurrentness::CURRENT);
  auto renderable = representation;
  renderable.imageUsage = VULKAN_WAYLAND_RENDERABLE_IMAGE_USAGE;
  renderable.signal.requiredImageUsage = renderable.imageUsage;
  auto renderableSurface = surface;
  renderableSurface.capabilities.supportedUsageFlags = renderable.imageUsage;
  EXPECT_EQ(ValidateVulkanWaylandPqRepresentationCurrentness(renderable, renderableSurface),
            VulkanWaylandPqRepresentationCurrentness::CURRENT);
  renderableSurface.capabilities.supportedUsageFlags &= ~VK_IMAGE_USAGE_SAMPLED_BIT;
  EXPECT_EQ(ValidateVulkanWaylandPqRepresentationCurrentness(renderable, renderableSurface),
            VulkanWaylandPqRepresentationCurrentness::TRANSFER_DESTINATION_UNSUPPORTED);
  auto withdrawn = MesaNativeSurface();
  EXPECT_EQ(ValidateVulkanWaylandPqRepresentationCurrentness(representation, withdrawn),
            VulkanWaylandPqRepresentationCurrentness::FORMAT_PAIR_DISAPPEARED);
  // A packed representation is never current against only the FP16 pair, and vice versa.
  auto fp16Only = surface;
  fp16Only.formats.erase(
      std::remove_if(fp16Only.formats.begin(), fp16Only.formats.end(), [](const auto& pair)
                     { return pair.format == VK_FORMAT_A2B10G10R10_UNORM_PACK32; }),
      fp16Only.formats.end());
  EXPECT_EQ(ValidateVulkanWaylandPqRepresentationCurrentness(representation, fp16Only),
            VulkanWaylandPqRepresentationCurrentness::CURRENT);
  const auto pq = ResolveVulkanWaylandPqOutputRealization(OutputColorRange::FULL, 10,
                                                           Context(), surface);
  ASSERT_TRUE(pq.IsValid());
  EXPECT_FALSE(pq.realization->IsLinearHdrStorage());
  EXPECT_EQ(pq.realization->hdrPixelTransfer, VulkanHdrPixelTransfer::PQ);
  const auto packed = PqRepresentationFor(*pq.realization);
  ASSERT_TRUE(packed.IsValid());
  EXPECT_EQ(packed.signal.signal, VulkanWaylandPresentationSignal::PQ);
  EXPECT_EQ(ValidateVulkanWaylandPqRepresentationCurrentness(packed, fp16Only),
            VulkanWaylandPqRepresentationCurrentness::FORMAT_PAIR_DISAPPEARED);
  EXPECT_FALSE(ResolveVulkanWaylandLinearHdrOutputRealization(OutputColorRange::LIMITED,
                                                              Context(), surface).IsValid());
  auto invalid = surface;
  invalid.capabilities.supportedUsageFlags = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT;
  EXPECT_FALSE(ResolveVulkanWaylandLinearHdrOutputRealization(OutputColorRange::FULL,
                                                              Context(), invalid).IsValid());
  invalid = surface;
  invalid.capabilities.supportedCompositeAlpha = VK_COMPOSITE_ALPHA_PRE_MULTIPLIED_BIT_KHR;
  EXPECT_FALSE(ResolveVulkanWaylandLinearHdrOutputRealization(OutputColorRange::FULL,
                                                              Context(), invalid).IsValid());
  invalid = WsiManagedSurface();
  invalid.formats.push_back(Format(VK_FORMAT_R16G16B16A16_SFLOAT,
                                   VK_COLOR_SPACE_EXTENDED_SRGB_LINEAR_EXT));
  EXPECT_FALSE(ResolveVulkanWaylandLinearHdrOutputRealization(OutputColorRange::FULL,
                                                              Context(), invalid).IsValid());
  EXPECT_FALSE(ResolveVulkanWaylandLinearHdrOutputRealization(OutputColorRange::FULL,
                                                              Context(), MesaNativeSurface()).IsValid());
}

TEST(VulkanWaylandOutputRealizationTest, SdrEightBitSelectsUnorm)
{
  const auto result = ResolveVulkanWaylandOutputRealization(
      Contract(), Surface({Format(VK_FORMAT_R8G8B8A8_UNORM)}));
  ASSERT_TRUE(result.IsValid());
  EXPECT_EQ(result.realization->format, VK_FORMAT_R8G8B8A8_UNORM);
  EXPECT_EQ(result.realization->colorSpace, VK_COLOR_SPACE_PASS_THROUGH_EXT);
}

TEST(VulkanWaylandOutputRealizationTest, SdrRequiresVideoOutputProvenance)
{
  auto contract = Contract();
  contract.videoProvenance.reset();
  const auto result = ResolveVulkanWaylandOutputRealization(
      contract, Surface({Format(VK_FORMAT_B8G8R8A8_UNORM)}));
  EXPECT_EQ(result.status, VulkanWaylandOutputRealizationStatus::INVALID_CONTRACT);
}

TEST(VulkanWaylandOutputRealizationTest, GuiOnlySdrUsesExactRequestWithoutVideoGenerations)
{
  const auto result = ResolveVulkanWaylandOutputRealization(
      GuiOnlySdrContract(), Surface({Format(VK_FORMAT_R8G8B8A8_UNORM)}));
  ASSERT_TRUE(result.IsValid());
  EXPECT_EQ(result.realization->channelDepth, 8);
  EXPECT_EQ(result.realization->surfaceEncoding, OutputSurfaceEncoding::SDR);
  EXPECT_EQ(result.realization->generations.policyRendererGeneration, 0U);

  auto wrong = GuiOnlySdrContract();
  wrong.runtimeOutputRequest->participants = KODI::WINDOWING::RuntimeOutputParticipants::VIDEO_GUI;
  EXPECT_EQ(ResolveVulkanWaylandOutputRealization(
                wrong, Surface({Format(VK_FORMAT_R8G8B8A8_UNORM)})).status,
            VulkanWaylandOutputRealizationStatus::INVALID_CONTRACT);

  wrong = GuiOnlySdrContract();
  wrong.runtimeOutputRequest->domain = KODI::WINDOWING::RuntimeOutputDomain::HDR;
  EXPECT_EQ(ResolveVulkanWaylandOutputRealization(
                wrong, Surface({Format(VK_FORMAT_R8G8B8A8_UNORM)})).status,
            VulkanWaylandOutputRealizationStatus::INVALID_CONTRACT);
}

TEST(VulkanWaylandOutputRealizationTest,
     NativeSdrVideoGuiUsesExactCandidatePreparationWithoutVideoProvenance)
{
  const auto surface = Surface({Format(VK_FORMAT_B8G8R8A8_UNORM)});
  auto contract = NativeSdrVideoContract();
  const auto result = ResolveVulkanWaylandOutputRealization(contract, surface);
  ASSERT_TRUE(result.IsValid()) << static_cast<int>(result.status);
  EXPECT_EQ(result.realization->surfaceEncoding, OutputSurfaceEncoding::SDR);
  EXPECT_EQ(result.realization->primaries, OutputColorPrimaries::BT709);
  EXPECT_EQ(result.realization->transfer, OutputColorTransfer::SDR);
  EXPECT_EQ(result.realization->generations.policyRendererGeneration, 0U);

  contract.runtimeOutputRequest->domain = KODI::WINDOWING::RuntimeOutputDomain::HDR;
  EXPECT_EQ(ResolveVulkanWaylandOutputRealization(contract, surface).status,
            VulkanWaylandOutputRealizationStatus::INVALID_CONTRACT);
  contract = NativeSdrVideoContract();
  contract.runtimeOutputRequest->participants =
      KODI::WINDOWING::RuntimeOutputParticipants::GUI_ONLY;
  EXPECT_EQ(ResolveVulkanWaylandOutputRealization(contract, surface).status,
            VulkanWaylandOutputRealizationStatus::INVALID_CONTRACT);
  contract = NativeSdrVideoContract();
  contract.nativeSdrVideoPreparation->presentationIdentity.output.targetEncoding =
      OutputEncoding::PQ_BT2020;
  EXPECT_EQ(ResolveVulkanWaylandOutputRealization(contract, surface).status,
            VulkanWaylandOutputRealizationStatus::INVALID_CONTRACT);
}

TEST(VulkanWaylandOutputRealizationTest, SdrEightBitUsesExactPreferredBgraFormat)
{
  const auto result = ResolveVulkanWaylandOutputRealization(
      Contract(), Surface({Format(VK_FORMAT_R8G8B8A8_UNORM),
                           Format(VK_FORMAT_B8G8R8A8_UNORM)}));
  ASSERT_TRUE(result.IsValid());
  EXPECT_EQ(result.realization->format, VK_FORMAT_B8G8R8A8_UNORM);
}

TEST(VulkanWaylandOutputRealizationTest, NativeSurfaceAndSemanticAdapterGenerationsAreIndependent)
{
  auto contract = Contract();
  contract.videoProvenance->surfaceAdapterGeneration = 7;
  auto surface = Surface({Format(VK_FORMAT_B8G8R8A8_UNORM)});
  surface.generation = 41;

  const auto result = ResolveVulkanWaylandOutputRealization(contract, surface);
  ASSERT_TRUE(result.IsValid());
  EXPECT_EQ(result.realization->format, VK_FORMAT_B8G8R8A8_UNORM);
  EXPECT_EQ(result.realization->colorSpace, VK_COLOR_SPACE_PASS_THROUGH_EXT);
}

TEST(VulkanWaylandOutputRealizationTest, SdrTenBitSelectsPackedUnorm)
{
  auto contract = Contract(OutputEncoding::SDR_BT709, 10);
  const auto result = ResolveVulkanWaylandOutputRealization(
      contract, Surface({Format(VK_FORMAT_A2B10G10R10_UNORM_PACK32)}));
  ASSERT_TRUE(result.IsValid());
  EXPECT_EQ(result.realization->storagePrecision, VulkanWaylandStoragePrecision::PACKED_UNORM10);
}

TEST(VulkanWaylandOutputRealizationTest, PqTenBitSelectsPackedUnorm)
{
  const auto result = ResolveVulkanWaylandOutputRealization(
      Contract(OutputEncoding::PQ_BT2020, 10),
      Surface({Format(VK_FORMAT_A2B10G10R10_UNORM_PACK32)}));
  ASSERT_TRUE(result.IsValid());
  EXPECT_EQ(result.realization->surfaceEncoding, OutputSurfaceEncoding::PQ);
}

TEST(VulkanWaylandOutputRealizationTest, PreferredPackedFormatWins)
{
  const auto result = ResolveVulkanWaylandOutputRealization(
      Contract(OutputEncoding::PQ_BT2020, 10),
      Surface({Format(VK_FORMAT_A2R10G10B10_UNORM_PACK32),
               Format(VK_FORMAT_A2B10G10R10_UNORM_PACK32)}));
  ASSERT_TRUE(result.IsValid());
  EXPECT_EQ(result.realization->format, VK_FORMAT_A2B10G10R10_UNORM_PACK32);
}

TEST(VulkanWaylandOutputRealizationTest, PqAlternatePackedFormatIsDetectedButRejected)
{
  const auto result = ResolveVulkanWaylandOutputRealization(
      Contract(OutputEncoding::PQ_BT2020, 10),
      Surface({Format(VK_FORMAT_A2R10G10B10_UNORM_PACK32)}));
  EXPECT_EQ(result.status,
            VulkanWaylandOutputRealizationStatus::PQ_ALTERNATE_FORMAT_UNQUALIFIED);
}

TEST(VulkanWaylandOutputRealizationTest, EnumerationOrderDoesNotChangeSelection)
{
  const auto first = ResolveVulkanWaylandOutputRealization(
      Contract(OutputEncoding::PQ_BT2020, 10),
      Surface({Format(VK_FORMAT_A2R10G10B10_UNORM_PACK32),
               Format(VK_FORMAT_A2B10G10R10_UNORM_PACK32)}));
  const auto second = ResolveVulkanWaylandOutputRealization(
      Contract(OutputEncoding::PQ_BT2020, 10),
      Surface({Format(VK_FORMAT_A2B10G10R10_UNORM_PACK32),
               Format(VK_FORMAT_A2R10G10B10_UNORM_PACK32)}));
  ASSERT_TRUE(first.IsValid());
  ASSERT_TRUE(second.IsValid());
  EXPECT_EQ(first.realization->format, second.realization->format);
}

TEST(VulkanWaylandOutputRealizationTest, SrgbFormatsAreNeverSelected)
{
  const auto result = ResolveVulkanWaylandOutputRealization(
      Contract(), Surface({Format(VK_FORMAT_R8G8B8A8_SRGB),
                           Format(VK_FORMAT_B8G8R8A8_SRGB)}));
  EXPECT_EQ(result.status, VulkanWaylandOutputRealizationStatus::NO_COMPATIBLE_FORMAT);
}

TEST(VulkanWaylandOutputRealizationTest, PqRequiresExactA2b10PassThroughPair)
{
  const auto result = ResolveVulkanWaylandOutputRealization(
      Contract(OutputEncoding::PQ_BT2020, 10),
      Surface({Format(VK_FORMAT_A2B10G10R10_UNORM_PACK32, VK_COLOR_SPACE_HDR10_ST2084_EXT)}));
  EXPECT_EQ(result.status, VulkanWaylandOutputRealizationStatus::PASS_THROUGH_UNAVAILABLE);
}

TEST(VulkanWaylandOutputRealizationTest, PqRequiresTransferDestinationSurfaceUsage)
{
  auto surface = Surface({Format(VK_FORMAT_A2B10G10R10_UNORM_PACK32)});
  surface.capabilities.supportedUsageFlags = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT;
  const auto result = ResolveVulkanWaylandOutputRealization(
      Contract(OutputEncoding::PQ_BT2020, 10), surface);
  EXPECT_EQ(result.status,
            VulkanWaylandOutputRealizationStatus::TRANSFER_DESTINATION_UNSUPPORTED);
}

TEST(VulkanWaylandOutputRealizationTest, PreparedPqRepresentationMustRemainCurrent)
{
  auto current = Surface({Format(VK_FORMAT_A2B10G10R10_UNORM_PACK32)});
  current.capabilities.currentExtent = {1920, 1080};
  current.capabilities.minImageCount = 1;
  const auto selected = ResolveVulkanWaylandPqOutputRealization(
      OutputColorRange::FULL, 10, Context(), current);
  ASSERT_TRUE(selected.IsValid());
  VulkanWaylandPresentationRepresentation representation{
      MakeVulkanWaylandPresentationFormatContract(*selected.realization),
      selected.realization->format,
      selected.realization->colorSpace,
      {1920, 1080},
      VK_IMAGE_USAGE_TRANSFER_DST_BIT,
      2,
      VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR};
  ASSERT_TRUE(representation.IsValid());
  EXPECT_EQ(ValidateVulkanWaylandPqRepresentationCurrentness(representation, current),
            VulkanWaylandPqRepresentationCurrentness::CURRENT);

  auto changedFormat = current;
  changedFormat.formats = {Format(VK_FORMAT_A2R10G10B10_UNORM_PACK32)};
  EXPECT_EQ(ValidateVulkanWaylandPqRepresentationCurrentness(representation, changedFormat),
            VulkanWaylandPqRepresentationCurrentness::FORMAT_PAIR_DISAPPEARED);

  auto changedUsage = current;
  changedUsage.capabilities.supportedUsageFlags = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT;
  EXPECT_EQ(ValidateVulkanWaylandPqRepresentationCurrentness(representation, changedUsage),
            VulkanWaylandPqRepresentationCurrentness::TRANSFER_DESTINATION_UNSUPPORTED);

  auto changedAlpha = current;
  changedAlpha.capabilities.supportedCompositeAlpha = VK_COMPOSITE_ALPHA_PRE_MULTIPLIED_BIT_KHR;
  EXPECT_EQ(ValidateVulkanWaylandPqRepresentationCurrentness(representation, changedAlpha),
            VulkanWaylandPqRepresentationCurrentness::OPAQUE_COMPOSITE_UNSUPPORTED);

  auto changedExtent = current;
  changedExtent.capabilities.currentExtent = {1280, 720};
  EXPECT_EQ(ValidateVulkanWaylandPqRepresentationCurrentness(representation, changedExtent),
            VulkanWaylandPqRepresentationCurrentness::EXTENT_CHANGED);

  auto changedImageCount = current;
  changedImageCount.capabilities.minImageCount = 2;
  EXPECT_EQ(ValidateVulkanWaylandPqRepresentationCurrentness(representation,
                                                              changedImageCount),
            VulkanWaylandPqRepresentationCurrentness::IMAGE_COUNT_CHANGED);
}

TEST(VulkanWaylandOutputRealizationTest, Hdr10ColorspaceIsNotSelected)
{
  const auto result = ResolveVulkanWaylandOutputRealization(
      Contract(OutputEncoding::PQ_BT2020, 10),
      Surface({Format(VK_FORMAT_A2B10G10R10_UNORM_PACK32, VK_COLOR_SPACE_HDR10_ST2084_EXT),
               Format(VK_FORMAT_A2B10G10R10_UNORM_PACK32)}));
  ASSERT_TRUE(result.IsValid());
  EXPECT_EQ(result.realization->colorSpace, VK_COLOR_SPACE_PASS_THROUGH_EXT);
}

TEST(VulkanWaylandOutputRealizationTest, Bt709NonlinearIsNotSelected)
{
  const auto result = ResolveVulkanWaylandOutputRealization(
      Contract(), Surface({Format(VK_FORMAT_B8G8R8A8_UNORM, VK_COLOR_SPACE_BT709_NONLINEAR_EXT),
                           Format(VK_FORMAT_B8G8R8A8_UNORM)}));
  ASSERT_TRUE(result.IsValid());
  EXPECT_EQ(result.realization->colorSpace, VK_COLOR_SPACE_PASS_THROUGH_EXT);
}

TEST(VulkanWaylandOutputRealizationTest, PassThroughAbsenceFailsClosed)
{
  const auto result = ResolveVulkanWaylandOutputRealization(
      Contract(), Surface({Format(VK_FORMAT_B8G8R8A8_UNORM, VK_COLOR_SPACE_SRGB_NONLINEAR_KHR)}));
  EXPECT_EQ(result.status, VulkanWaylandOutputRealizationStatus::PASS_THROUGH_UNAVAILABLE);
}

TEST(VulkanWaylandOutputRealizationTest, MissingPrecisionFailsClosed)
{
  const auto result = ResolveVulkanWaylandOutputRealization(
      Contract(), Surface({Format(VK_FORMAT_A2B10G10R10_UNORM_PACK32)}));
  EXPECT_EQ(result.status, VulkanWaylandOutputRealizationStatus::NO_COMPATIBLE_FORMAT);
}

TEST(VulkanWaylandOutputRealizationTest, TenBitNeverFallsBackToEightBit)
{
  const auto result = ResolveVulkanWaylandOutputRealization(
      Contract(OutputEncoding::PQ_BT2020, 10), Surface({Format(VK_FORMAT_B8G8R8A8_UNORM)}));
  EXPECT_EQ(result.status, VulkanWaylandOutputRealizationStatus::PQ_PACKED10_UNAVAILABLE);
}

TEST(VulkanWaylandOutputRealizationTest, UnsupportedChannelDepthFailsClosed)
{
  const auto result = ResolveVulkanWaylandOutputRealization(
      Contract(OutputEncoding::SDR_BT709, 12), Surface({Format(VK_FORMAT_B8G8R8A8_UNORM)}));
  EXPECT_EQ(result.status, VulkanWaylandOutputRealizationStatus::UNSUPPORTED_CHANNEL_DEPTH);
}

TEST(VulkanWaylandOutputRealizationTest, HlgIsNumericallyUnresolved)
{
  auto contract = Contract(OutputEncoding::HLG_BT2020, 10);
  contract.transfer = OutputColorTransfer::HLG;
  contract.surfaceEncoding = OutputSurfaceEncoding::HLG;
  const auto result = ResolveVulkanWaylandOutputRealization(
      contract, Surface({Format(VK_FORMAT_A2B10G10R10_UNORM_PACK32)}));
  EXPECT_EQ(result.status, VulkanWaylandOutputRealizationStatus::HLG_NUMERICAL_POLICY_UNRESOLVED);
}

TEST(VulkanWaylandOutputRealizationTest, DolbyVisionIsUnsupported)
{
  auto contract = Contract(OutputEncoding::NATIVE_DOLBY_VISION, 10);
  const auto result = ResolveVulkanWaylandOutputRealization(
      contract, Surface({Format(VK_FORMAT_A2B10G10R10_UNORM_PACK32)}));
  EXPECT_EQ(result.status, VulkanWaylandOutputRealizationStatus::UNSUPPORTED_OUTPUT_ENCODING);
}

TEST(VulkanWaylandOutputRealizationTest, RangeFactsRemainDistinct)
{
  const auto full = ResolveVulkanWaylandOutputRealization(
      Contract(OutputEncoding::PQ_BT2020, 10, OutputColorRange::FULL),
      Surface({Format(VK_FORMAT_A2B10G10R10_UNORM_PACK32)}));
  const auto limited = ResolveVulkanWaylandOutputRealization(
      Contract(OutputEncoding::PQ_BT2020, 10, OutputColorRange::LIMITED),
      Surface({Format(VK_FORMAT_A2B10G10R10_UNORM_PACK32)}));
  ASSERT_TRUE(full.IsValid());
  ASSERT_TRUE(limited.IsValid());
  EXPECT_EQ(full.realization->format, limited.realization->format);
  EXPECT_NE(full.realization->range, limited.realization->range);
}

TEST(VulkanWaylandOutputRealizationTest, OwnershipIsExplicit)
{
  const auto result = ResolveVulkanWaylandOutputRealization(
      Contract(OutputEncoding::PQ_BT2020, 10),
      Surface({Format(VK_FORMAT_A2B10G10R10_UNORM_PACK32)}));
  ASSERT_TRUE(result.IsValid());
  EXPECT_EQ(result.realization->transferOwner, VulkanWaylandTransferOwner::O1B2_EXPLICIT);
  EXPECT_EQ(result.realization->rangeOwner, VulkanWaylandRangeOwner::O1B2_EXPLICIT);
  EXPECT_EQ(result.realization->quantisationOwner,
            VulkanWaylandQuantisationOwner::VULKAN_UNORM_ATTACHMENT);
  EXPECT_TRUE(result.realization->explicitTransfer);
  EXPECT_TRUE(result.realization->explicitRange);
}

TEST(VulkanWaylandOutputRealizationTest, WaylandOwnsSemanticDescription)
{
  const auto result = ResolveVulkanWaylandOutputRealization(
      Contract(), Surface({Format(VK_FORMAT_B8G8R8A8_UNORM)}));
  ASSERT_TRUE(result.IsValid());
  EXPECT_EQ(result.realization->semanticAuthority,
            VulkanWaylandSemanticAuthority::KODI_WAYLAND_IMAGE_DESCRIPTION);
  EXPECT_EQ(result.realization->wsiColorAuthority,
            VulkanWaylandWsiColorAuthority::PASS_THROUGH_NONE);
}

TEST(VulkanWaylandOutputRealizationTest, PreservesGenerations)
{
  const auto result = ResolveVulkanWaylandOutputRealization(
      Contract(), Surface({Format(VK_FORMAT_B8G8R8A8_UNORM)}));
  ASSERT_TRUE(result.IsValid());
  EXPECT_EQ(result.realization->generations.executionContextGeneration, 23U);
  EXPECT_EQ(result.realization->executionContext, Context());
}

TEST(VulkanWaylandOutputRealizationTest, InvalidSurfaceFactsFailClosed)
{
  auto surface = Surface({Format(VK_FORMAT_B8G8R8A8_UNORM)});
  surface.generation = 0;
  EXPECT_EQ(ResolveVulkanWaylandOutputRealization(Contract(), surface).status,
            VulkanWaylandOutputRealizationStatus::SURFACE_FACTS_INVALID);

  surface = Surface({Format(VK_FORMAT_B8G8R8A8_UNORM)});
  surface.capabilities.supportedUsageFlags = 0;
  EXPECT_EQ(ResolveVulkanWaylandOutputRealization(Contract(), surface).status,
            VulkanWaylandOutputRealizationStatus::SURFACE_FACTS_INVALID);
}

TEST(VulkanWaylandOutputRealizationTest, DuplicateFactsDoNotChangeSelection)
{
  const auto result = ResolveVulkanWaylandOutputRealization(
      Contract(), Surface({Format(VK_FORMAT_R8G8B8A8_UNORM),
                           Format(VK_FORMAT_R8G8B8A8_UNORM),
                           Format(VK_FORMAT_B8G8R8A8_UNORM)}));
  ASSERT_TRUE(result.IsValid());
  EXPECT_EQ(result.realization->format, VK_FORMAT_B8G8R8A8_UNORM);
}

TEST(VulkanWaylandOutputRealizationTest, Fp16IsNotFinalStorage)
{
  const auto result = ResolveVulkanWaylandOutputRealization(
      Contract(), Surface({Format(VK_FORMAT_R16G16B16A16_SFLOAT)}));
  EXPECT_EQ(result.status, VulkanWaylandOutputRealizationStatus::NO_COMPATIBLE_FORMAT);
}

TEST(VulkanWaylandOutputRealizationTest, AlphaIsOpaque)
{
  const auto result = ResolveVulkanWaylandOutputRealization(
      Contract(), Surface({Format(VK_FORMAT_B8G8R8A8_UNORM)}));
  ASSERT_TRUE(result.IsValid());
  EXPECT_TRUE(result.realization->opaqueAlpha);
}

TEST(VulkanWaylandOutputRealizationTest, HostEnumerationOrderCannotBePolicy)
{
  const auto result = ResolveVulkanWaylandOutputRealization(
      Contract(), Surface({Format(VK_FORMAT_R8G8B8A8_UNORM),
                           Format(VK_FORMAT_B8G8R8A8_UNORM)}));
  ASSERT_TRUE(result.IsValid());
  EXPECT_EQ(result.realization->format, VK_FORMAT_B8G8R8A8_UNORM);
}

TEST(VulkanWaylandOutputRealizationTest, InvalidContractFailsClosed)
{
  auto contract = Contract();
  contract.sdrReferenceWhiteNits = std::numeric_limits<float>::quiet_NaN();
  EXPECT_EQ(ResolveVulkanWaylandOutputRealization(
                contract, Surface({Format(VK_FORMAT_B8G8R8A8_UNORM)}))
                .status,
            VulkanWaylandOutputRealizationStatus::INVALID_CONTRACT);
}

TEST(VulkanWaylandWsiColorAuthorityTest, MesaPassThroughIsKodiOwned)
{
  const auto resolved = ResolveVulkanWaylandWsiColorAuthority(MesaNativeSurface());
  ASSERT_EQ(resolved.status, VulkanWaylandWsiColorAuthorityStatus::RESOLVED);
  EXPECT_EQ(resolved.authority, VulkanWaylandWsiColorAuthority::PASS_THROUGH_NONE);
}

TEST(VulkanWaylandWsiColorAuthorityTest, MissingExtensionResolvesToUnmanagedSrgb)
{
  const auto resolved = ResolveVulkanWaylandWsiColorAuthority(MissingExtensionSurface());
  ASSERT_EQ(resolved.status, VulkanWaylandWsiColorAuthorityStatus::RESOLVED);
  EXPECT_EQ(resolved.authority, VulkanWaylandWsiColorAuthority::SRGB_UNMANAGED_NONE);
}

TEST(VulkanWaylandWsiColorAuthorityTest, NamedHdrWithoutPassThroughIsWsiManaged)
{
  const auto resolved = ResolveVulkanWaylandWsiColorAuthority(WsiManagedSurface());
  ASSERT_EQ(resolved.status, VulkanWaylandWsiColorAuthorityStatus::RESOLVED);
  EXPECT_EQ(resolved.authority, VulkanWaylandWsiColorAuthority::WSI_MANAGED);
}

TEST(VulkanWaylandWsiColorAuthorityTest, ExtensionWithOnlySrgbIsUnavailable)
{
  // The extension is enabled, so SRGB_NONLINEAR is a real sRGB promise rather than the only
  // option: Kodi cannot assume the WSI leaves the surface undescribed.
  const auto resolved = ResolveVulkanWaylandWsiColorAuthority(CapabilitySurface(
      VulkanSwapchainColorSpaceExtension::ENABLED,
      {Format(VK_FORMAT_B8G8R8A8_UNORM, VK_COLOR_SPACE_SRGB_NONLINEAR_KHR)}));
  EXPECT_EQ(resolved.status, VulkanWaylandWsiColorAuthorityStatus::PASS_THROUGH_UNAVAILABLE);
  EXPECT_FALSE(resolved.authority);
}

TEST(VulkanWaylandWsiColorAuthorityTest, ContradictoryFactsFailClosed)
{
  const auto resolved = ResolveVulkanWaylandWsiColorAuthority(CapabilitySurface(
      VulkanSwapchainColorSpaceExtension::ABSENT,
      {Format(VK_FORMAT_B8G8R8A8_UNORM, VK_COLOR_SPACE_SRGB_NONLINEAR_KHR),
       Format(VK_FORMAT_A2B10G10R10_UNORM_PACK32, VK_COLOR_SPACE_HDR10_ST2084_EXT)}));
  EXPECT_EQ(resolved.status, VulkanWaylandWsiColorAuthorityStatus::INCONSISTENT_SURFACE_FACTS);
  EXPECT_EQ(ResolveVulkanWaylandOutputRealization(
                Contract(),
                CapabilitySurface(
                    VulkanSwapchainColorSpaceExtension::ABSENT,
                    {Format(VK_FORMAT_B8G8R8A8_UNORM, VK_COLOR_SPACE_HDR10_ST2084_EXT)}))
                .status,
            VulkanWaylandOutputRealizationStatus::SURFACE_FACTS_INVALID);
}

TEST(VulkanWaylandWsiColorAuthorityTest, UnknownExtensionStateKeepsPassThroughOnlyQualification)
{
  EXPECT_EQ(ResolveVulkanWaylandWsiColorAuthority(
                Surface({Format(VK_FORMAT_B8G8R8A8_UNORM, VK_COLOR_SPACE_SRGB_NONLINEAR_KHR)}))
                .status,
            VulkanWaylandWsiColorAuthorityStatus::PASS_THROUGH_UNAVAILABLE);
  EXPECT_EQ(ResolveVulkanWaylandWsiColorAuthority(
                Surface({Format(VK_FORMAT_A2B10G10R10_UNORM_PACK32,
                                VK_COLOR_SPACE_HDR10_ST2084_EXT)}))
                .status,
            VulkanWaylandWsiColorAuthorityStatus::PASS_THROUGH_UNAVAILABLE);
}

TEST(VulkanWaylandWsiColorAuthorityTest, MesaSdrAndPqKeepPassThrough)
{
  const auto surface = MesaNativeSurface();
  const auto sdr = ResolveVulkanWaylandOutputRealization(Contract(), surface);
  const auto pq =
      ResolveVulkanWaylandPqOutputRealization(OutputColorRange::FULL, 10, Context(), surface);
  ASSERT_TRUE(sdr.IsValid());
  ASSERT_TRUE(pq.IsValid());
  EXPECT_EQ(sdr.realization->colorSpace, VK_COLOR_SPACE_PASS_THROUGH_EXT);
  EXPECT_EQ(pq.realization->colorSpace, VK_COLOR_SPACE_PASS_THROUGH_EXT);
  EXPECT_EQ(sdr.realization->wsiColorAuthority, pq.realization->wsiColorAuthority);
  EXPECT_EQ(sdr.realization->semanticAuthority,
            VulkanWaylandSemanticAuthority::KODI_WAYLAND_IMAGE_DESCRIPTION);
}

TEST(VulkanWaylandWsiColorAuthorityTest, MissingExtensionQualifiesSdrAndPqWithKodiDescription)
{
  const auto surface = MissingExtensionSurface();
  const auto sdr = ResolveVulkanWaylandOutputRealization(Contract(), surface);
  ASSERT_TRUE(sdr.IsValid());
  EXPECT_EQ(sdr.realization->format, VK_FORMAT_B8G8R8A8_UNORM);
  EXPECT_EQ(sdr.realization->colorSpace, VK_COLOR_SPACE_SRGB_NONLINEAR_KHR);
  EXPECT_EQ(sdr.realization->wsiColorAuthority,
            VulkanWaylandWsiColorAuthority::SRGB_UNMANAGED_NONE);
  EXPECT_EQ(sdr.realization->semanticAuthority,
            VulkanWaylandSemanticAuthority::KODI_WAYLAND_IMAGE_DESCRIPTION);
  const auto sdrContract = MakeVulkanWaylandPresentationFormatContract(*sdr.realization);
  EXPECT_TRUE(sdrContract.IsValidFor(VK_FORMAT_B8G8R8A8_UNORM, VK_COLOR_SPACE_SRGB_NONLINEAR_KHR));
  EXPECT_FALSE(sdrContract.IsValidFor(VK_FORMAT_B8G8R8A8_UNORM, VK_COLOR_SPACE_PASS_THROUGH_EXT));

  const auto pq =
      ResolveVulkanWaylandPqOutputRealization(OutputColorRange::LIMITED, 10, Context(), surface);
  ASSERT_TRUE(pq.IsValid());
  EXPECT_EQ(pq.realization->format, VK_FORMAT_A2B10G10R10_UNORM_PACK32);
  EXPECT_EQ(pq.realization->colorSpace, VK_COLOR_SPACE_SRGB_NONLINEAR_KHR);
  EXPECT_EQ(pq.realization->wsiColorAuthority, sdr.realization->wsiColorAuthority);
  EXPECT_TRUE(pq.realization->explicitTransfer);
  const auto representation = PqRepresentationFor(*pq.realization);
  ASSERT_TRUE(representation.IsValid());
  EXPECT_EQ(ValidateVulkanWaylandPqRepresentationCurrentness(representation, surface),
            VulkanWaylandPqRepresentationCurrentness::CURRENT);
}

TEST(VulkanWaylandWsiColorAuthorityTest, MissingExtensionStillRequiresPackedTenBitForPq)
{
  const auto surface = CapabilitySurface(
      VulkanSwapchainColorSpaceExtension::ABSENT,
      {Format(VK_FORMAT_B8G8R8A8_UNORM, VK_COLOR_SPACE_SRGB_NONLINEAR_KHR),
       Format(VK_FORMAT_A2R10G10B10_UNORM_PACK32, VK_COLOR_SPACE_SRGB_NONLINEAR_KHR)});
  EXPECT_EQ(
      ResolveVulkanWaylandPqOutputRealization(OutputColorRange::FULL, 10, Context(), surface)
          .status,
      VulkanWaylandOutputRealizationStatus::PQ_ALTERNATE_FORMAT_UNQUALIFIED);
  EXPECT_EQ(ResolveVulkanWaylandOutputRealization(
                Contract(), CapabilitySurface(VulkanSwapchainColorSpaceExtension::ABSENT,
                                              {Format(VK_FORMAT_B8G8R8A8_SRGB,
                                                      VK_COLOR_SPACE_SRGB_NONLINEAR_KHR)}))
                .status,
            VulkanWaylandOutputRealizationStatus::NO_COMPATIBLE_FORMAT);
}

TEST(VulkanWaylandWsiColorAuthorityTest, WsiManagedFailsClosedForSdrAndPq)
{
  const auto surface = WsiManagedSurface();
  EXPECT_EQ(ResolveVulkanWaylandOutputRealization(Contract(), surface).status,
            VulkanWaylandOutputRealizationStatus::WSI_COLOR_MANAGED_UNQUALIFIED);
  EXPECT_EQ(ResolveVulkanWaylandOutputRealization(Contract(OutputEncoding::PQ_BT2020, 10), surface)
                .status,
            VulkanWaylandOutputRealizationStatus::WSI_COLOR_MANAGED_UNQUALIFIED);
  EXPECT_EQ(
      ResolveVulkanWaylandPqOutputRealization(OutputColorRange::FULL, 10, Context(), surface)
          .status,
      VulkanWaylandOutputRealizationStatus::WSI_COLOR_MANAGED_UNQUALIFIED);
}

TEST(VulkanWaylandWsiColorAuthorityTest, ContractNeverPairsAcrossAuthorities)
{
  VulkanWaylandPresentationFormatContract contract;
  contract.wsiColorAuthority = VulkanWaylandWsiColorAuthority::PASS_THROUGH_NONE;
  EXPECT_TRUE(contract.IsValidFor(VK_FORMAT_B8G8R8A8_UNORM, VK_COLOR_SPACE_PASS_THROUGH_EXT));
  EXPECT_FALSE(contract.IsValidFor(VK_FORMAT_B8G8R8A8_UNORM, VK_COLOR_SPACE_SRGB_NONLINEAR_KHR));
  contract.wsiColorAuthority = VulkanWaylandWsiColorAuthority::WSI_MANAGED;
  for (const auto colorSpace :
       {VK_COLOR_SPACE_PASS_THROUGH_EXT, VK_COLOR_SPACE_SRGB_NONLINEAR_KHR,
        VK_COLOR_SPACE_HDR10_ST2084_EXT})
    EXPECT_FALSE(contract.IsValidFor(VK_FORMAT_B8G8R8A8_UNORM, colorSpace));
  EXPECT_FALSE(KodiOwnedVulkanWaylandColorSpace(VulkanWaylandWsiColorAuthority::WSI_MANAGED));
}

TEST(VulkanWaylandWsiColorAuthorityTest, AuthorityChangeInvalidatesPreparedPqRepresentation)
{
  const auto unmanaged = ResolveVulkanWaylandPqOutputRealization(OutputColorRange::FULL, 10,
                                                                 Context(), MissingExtensionSurface());
  ASSERT_TRUE(unmanaged.IsValid());
  const auto representation = PqRepresentationFor(*unmanaged.realization);
  ASSERT_TRUE(representation.IsValid());
  EXPECT_EQ(ValidateVulkanWaylandPqRepresentationCurrentness(representation, MesaNativeSurface()),
            VulkanWaylandPqRepresentationCurrentness::WSI_COLOR_AUTHORITY_CHANGED);
  EXPECT_EQ(ValidateVulkanWaylandPqRepresentationCurrentness(representation, WsiManagedSurface()),
            VulkanWaylandPqRepresentationCurrentness::WSI_COLOR_AUTHORITY_CHANGED);

  const auto passThrough = ResolveVulkanWaylandPqOutputRealization(OutputColorRange::FULL, 10,
                                                                   Context(), MesaNativeSurface());
  ASSERT_TRUE(passThrough.IsValid());
  EXPECT_EQ(ValidateVulkanWaylandPqRepresentationCurrentness(PqRepresentationFor(*passThrough.realization),
                                                              MissingExtensionSurface()),
            VulkanWaylandPqRepresentationCurrentness::WSI_COLOR_AUTHORITY_CHANGED);
}

// The Gamescope 3.17.0 physical probe advertises the PQ pair *alongside* PASS_THROUGH.
// This observation must not silently replace the existing Kodi/Wayland colour authority.
TEST(VulkanWaylandNamedPqTransportTest, CoexistingPassThroughAndPqAreObservedSeparately)
{
  const auto surface = MesaNativeSurface();
  const auto observed = ObserveVulkanWaylandNamedPqTransport(surface);
  ASSERT_TRUE(observed.IsValid());
  EXPECT_EQ(observed.surfaceGeneration, surface.generation);
  EXPECT_EQ(observed.format, VK_FORMAT_A2B10G10R10_UNORM_PACK32);
  EXPECT_EQ(observed.colorSpace, VK_COLOR_SPACE_HDR10_ST2084_EXT);
  EXPECT_TRUE(IsVulkanWaylandNamedPqTransportCurrent(observed, surface));

  const auto standardAuthority = ResolveVulkanWaylandWsiColorAuthority(surface);
  ASSERT_EQ(standardAuthority.status, VulkanWaylandWsiColorAuthorityStatus::RESOLVED);
  EXPECT_EQ(standardAuthority.authority, VulkanWaylandWsiColorAuthority::PASS_THROUGH_NONE);
  const auto standardPq = ResolveVulkanWaylandPqOutputRealization(
      OutputColorRange::FULL, 10, Context(), surface);
  ASSERT_TRUE(standardPq.IsValid());
  EXPECT_EQ(standardPq.realization->colorSpace, VK_COLOR_SPACE_PASS_THROUGH_EXT);
}

TEST(VulkanWaylandNamedPqTransportTest, AlsoObservesWsiOnlyNamedPq)
{
  const auto surface = WsiManagedSurface();
  EXPECT_TRUE(ObserveVulkanWaylandNamedPqTransport(surface).IsValid());
  EXPECT_EQ(ResolveVulkanWaylandPqOutputRealization(
                OutputColorRange::FULL, 10, Context(), surface).status,
            VulkanWaylandOutputRealizationStatus::WSI_COLOR_MANAGED_UNQUALIFIED);
}

TEST(VulkanWaylandNamedPqTransportTest, DisabledHdrDoesNotPassWithSdrFormats)
{
  auto surface = MesaNativeSurface();
  surface.formats.erase(surface.formats.begin() + 3);
  const auto observed = ObserveVulkanWaylandNamedPqTransport(surface);
  EXPECT_EQ(observed.status, VulkanWaylandNamedPqTransportStatus::HDR10_PAIR_UNAVAILABLE);
  EXPECT_FALSE(observed.IsValid());
}

TEST(VulkanWaylandNamedPqTransportTest, ExtensionMustActuallyBeEnabled)
{
  auto surface = MesaNativeSurface();
  for (auto extension : {VulkanSwapchainColorSpaceExtension::ABSENT,
                         VulkanSwapchainColorSpaceExtension::UNKNOWN})
  {
    surface.colorSpaceExtension = extension;
    EXPECT_EQ(ObserveVulkanWaylandNamedPqTransport(surface).status,
              VulkanWaylandNamedPqTransportStatus::COLORSPACE_EXTENSION_UNAVAILABLE);
  }
}

TEST(VulkanWaylandNamedPqTransportTest, RequiresExactPacked10PqPair)
{
  auto surface = WsiManagedSurface();
  surface.formats.back().format = VK_FORMAT_A2R10G10B10_UNORM_PACK32;
  EXPECT_EQ(ObserveVulkanWaylandNamedPqTransport(surface).status,
            VulkanWaylandNamedPqTransportStatus::HDR10_PAIR_UNAVAILABLE);
  surface.formats.back().format = VK_FORMAT_A2B10G10R10_UNORM_PACK32;
  surface.formats.back().colorSpace = VK_COLOR_SPACE_EXTENDED_SRGB_LINEAR_EXT;
  EXPECT_EQ(ObserveVulkanWaylandNamedPqTransport(surface).status,
            VulkanWaylandNamedPqTransportStatus::HDR10_PAIR_UNAVAILABLE);
}

TEST(VulkanWaylandNamedPqTransportTest, RequiresTransferDestinationAndOpaqueComposite)
{
  auto surface = MesaNativeSurface();
  surface.capabilities.supportedUsageFlags = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT;
  EXPECT_EQ(ObserveVulkanWaylandNamedPqTransport(surface).status,
            VulkanWaylandNamedPqTransportStatus::TRANSFER_DESTINATION_UNSUPPORTED);
  surface = MesaNativeSurface();
  surface.capabilities.supportedCompositeAlpha = VK_COMPOSITE_ALPHA_PRE_MULTIPLIED_BIT_KHR;
  EXPECT_EQ(ObserveVulkanWaylandNamedPqTransport(surface).status,
            VulkanWaylandNamedPqTransportStatus::OPAQUE_COMPOSITE_UNSUPPORTED);
}

TEST(VulkanWaylandNamedPqTransportTest, RequiresLiveSurfaceGeneration)
{
  auto surface = MesaNativeSurface();
  surface.generation = 0;
  EXPECT_EQ(ObserveVulkanWaylandNamedPqTransport(surface).status,
            VulkanWaylandNamedPqTransportStatus::INVALID_SURFACE_FACTS);
}

TEST(VulkanWaylandNamedPqTransportTest, WithdrawalOrGenerationChangeRevokesObservation)
{
  const auto surface = MesaNativeSurface();
  const auto observed = ObserveVulkanWaylandNamedPqTransport(surface);
  ASSERT_TRUE(observed.IsValid());
  auto changed = surface;
  changed.generation++;
  EXPECT_FALSE(IsVulkanWaylandNamedPqTransportCurrent(observed, changed));
  changed = surface;
  changed.formats.pop_back();
  EXPECT_FALSE(IsVulkanWaylandNamedPqTransportCurrent(observed, changed));
  changed = surface;
  changed.colorSpaceExtension = VulkanSwapchainColorSpaceExtension::ABSENT;
  EXPECT_FALSE(IsVulkanWaylandNamedPqTransportCurrent(observed, changed));
  changed = surface;
  changed.capabilities.supportedUsageFlags = 0;
  EXPECT_FALSE(IsVulkanWaylandNamedPqTransportCurrent(observed, changed));
  changed = surface;
  changed.capabilities.supportedCompositeAlpha = 0;
  EXPECT_FALSE(IsVulkanWaylandNamedPqTransportCurrent(observed, changed));
}

TEST(VulkanWaylandNamedPqTransportTest, UnqualifiedObservationCannotBeRevalidated)
{
  const auto surface = MesaNativeSurface();
  const VulkanWaylandNamedPqTransportObservation unqualified{};
  EXPECT_FALSE(IsVulkanWaylandNamedPqTransportCurrent(unqualified, surface));
}


// Stage 2B: a Gamescope WSI authority candidate needs two independent, current observations:
// gamescope_control display_info and the exact Vulkan surface's HDR10 PQ transport.
namespace
{
VulkanGamescopePqTargetIdentity GamescopePqTarget()
{
  VulkanGamescopePqTargetIdentity result;
  result.connectionGeneration = 7;
  result.outputGeneration = 8;
  result.surfaceIdentity = 9;
  result.drawableGeneration = 10;
  result.runtimeCandidate = 11;
  result.runtimeGeneration = 12;
  result.executionContext = Context();
  return result;
}

VulkanGamescopeHdrControlSnapshot GamescopePqControl()
{
  VulkanGamescopeHdrControlSnapshot result;
  result.connectionGeneration = 7;
  result.globalName = 21;
  result.bindingGeneration = 22;
  result.displayInfoGeneration = 23;
  result.outputGeneration = 8;
  result.bound = true;
  result.displayInfoReceived = true;
  result.hdrSupported = true;
  result.waylandColorAuthorityKnown = true;
  result.waylandColorAuthorityAvailable = false;
  return result;
}
} // namespace

TEST(VulkanGamescopePqAuthorityTest, RequiresBothLiveControlAndExactSurfaceTransport)
{
  const auto surface = MesaNativeSurface();
  const auto target = GamescopePqTarget();
  const auto control = GamescopePqControl();
  const auto resolved = ResolveVulkanGamescopePqAuthorityCandidate(surface, target, control);
  ASSERT_TRUE(resolved.Qualified());
  EXPECT_EQ(resolved.candidate->transport.colorSpace, VK_COLOR_SPACE_HDR10_ST2084_EXT);
  EXPECT_TRUE(IsVulkanGamescopePqAuthorityCandidateCurrent(
      *resolved.candidate, surface, target, control));
  // Gamescope's PASS_THROUGH support must not silently change the ordinary KWin route.
  const auto ordinary = ResolveVulkanWaylandWsiColorAuthority(surface);
  ASSERT_EQ(ordinary.status, VulkanWaylandWsiColorAuthorityStatus::RESOLVED);
  EXPECT_EQ(ordinary.authority, VulkanWaylandWsiColorAuthority::PASS_THROUGH_NONE);
}

TEST(VulkanGamescopePqAuthorityTest, AbsenceOfCompositorControlFailsClosed)
{
  auto control = GamescopePqControl();
  control.bound = false;
  const auto resolved = ResolveVulkanGamescopePqAuthorityCandidate(
      MesaNativeSurface(), GamescopePqTarget(), control);
  EXPECT_EQ(resolved.status, VulkanGamescopePqAuthorityStatus::CONTROL_NOT_BOUND);
  EXPECT_FALSE(resolved.Qualified());
  control = GamescopePqControl();
  control.globalName = 0;
  EXPECT_EQ(ResolveVulkanGamescopePqAuthorityCandidate(
                MesaNativeSurface(), GamescopePqTarget(), control).status,
            VulkanGamescopePqAuthorityStatus::CONTROL_NOT_BOUND);
  control = GamescopePqControl();
  control.displayInfoReceived = false;
  EXPECT_EQ(ResolveVulkanGamescopePqAuthorityCandidate(
                MesaNativeSurface(), GamescopePqTarget(), control).status,
            VulkanGamescopePqAuthorityStatus::CONTROL_REPORT_UNAVAILABLE);
}

TEST(VulkanGamescopePqAuthorityTest, DisabledHdrCannotSelectWsiOutput)
{
  auto control = GamescopePqControl();
  control.hdrSupported = false;
  EXPECT_EQ(ResolveVulkanGamescopePqAuthorityCandidate(
                MesaNativeSurface(), GamescopePqTarget(), control).status,
            VulkanGamescopePqAuthorityStatus::HDR_NOT_SUPPORTED);
}

TEST(VulkanGamescopePqAuthorityTest, KWinWaylandColorAuthorityRemainsPreferred)
{
  auto control = GamescopePqControl();
  control.waylandColorAuthorityAvailable = true;
  EXPECT_EQ(ResolveVulkanGamescopePqAuthorityCandidate(
                MesaNativeSurface(), GamescopePqTarget(), control).status,
            VulkanGamescopePqAuthorityStatus::WAYLAND_COLOR_AUTHORITY_PREFERRED);
}

TEST(VulkanGamescopePqAuthorityTest, UnknownWaylandColorAuthorityFailsClosed)
{
  auto control = GamescopePqControl();
  control.waylandColorAuthorityKnown = false;
  EXPECT_EQ(ResolveVulkanGamescopePqAuthorityCandidate(
                MesaNativeSurface(), GamescopePqTarget(), control).status,
            VulkanGamescopePqAuthorityStatus::WAYLAND_COLOR_AUTHORITY_UNDETERMINED);
}

TEST(VulkanGamescopePqAuthorityTest, SameConnectionAndOutputAreMandatory)
{
  auto control = GamescopePqControl();
  control.connectionGeneration++;
  EXPECT_EQ(ResolveVulkanGamescopePqAuthorityCandidate(
                MesaNativeSurface(), GamescopePqTarget(), control).status,
            VulkanGamescopePqAuthorityStatus::CONTROL_CONNECTION_MISMATCH);
  control = GamescopePqControl();
  control.outputGeneration++;
  EXPECT_EQ(ResolveVulkanGamescopePqAuthorityCandidate(
                MesaNativeSurface(), GamescopePqTarget(), control).status,
            VulkanGamescopePqAuthorityStatus::CONTROL_OUTPUT_MISMATCH);
}

TEST(VulkanGamescopePqAuthorityTest, MissingPqPairOrTransferRequirementsFailClosed)
{
  auto surface = MesaNativeSurface();
  surface.formats.pop_back();
  EXPECT_EQ(ResolveVulkanGamescopePqAuthorityCandidate(
                surface, GamescopePqTarget(), GamescopePqControl()).status,
            VulkanGamescopePqAuthorityStatus::NAMED_PQ_TRANSPORT_UNAVAILABLE);
  surface = MesaNativeSurface();
  surface.capabilities.supportedUsageFlags = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT;
  EXPECT_EQ(ResolveVulkanGamescopePqAuthorityCandidate(
                surface, GamescopePqTarget(), GamescopePqControl()).status,
            VulkanGamescopePqAuthorityStatus::NAMED_PQ_TRANSPORT_UNAVAILABLE);
  surface = MesaNativeSurface();
  surface.capabilities.supportedCompositeAlpha = VK_COMPOSITE_ALPHA_PRE_MULTIPLIED_BIT_KHR;
  EXPECT_EQ(ResolveVulkanGamescopePqAuthorityCandidate(
                surface, GamescopePqTarget(), GamescopePqControl()).status,
            VulkanGamescopePqAuthorityStatus::NAMED_PQ_TRANSPORT_UNAVAILABLE);
  surface = MesaNativeSurface();
  surface.colorSpaceExtension = VulkanSwapchainColorSpaceExtension::ABSENT;
  EXPECT_EQ(ResolveVulkanGamescopePqAuthorityCandidate(
                surface, GamescopePqTarget(), GamescopePqControl()).status,
            VulkanGamescopePqAuthorityStatus::NAMED_PQ_TRANSPORT_UNAVAILABLE);
}

TEST(VulkanGamescopePqAuthorityTest, StaleControlEventRevokesOldCandidate)
{
  const auto surface = MesaNativeSurface();
  const auto target = GamescopePqTarget();
  auto control = GamescopePqControl();
  const auto result = ResolveVulkanGamescopePqAuthorityCandidate(surface, target, control);
  ASSERT_TRUE(result.Qualified());
  control.displayInfoGeneration++;
  EXPECT_FALSE(IsVulkanGamescopePqAuthorityCandidateCurrent(
      *result.candidate, surface, target, control));
  // Even if HDR is still enabled, the new report requires a new qualification.
  EXPECT_TRUE(ResolveVulkanGamescopePqAuthorityCandidate(surface, target, control).Qualified());
  control.hdrSupported = false;
  EXPECT_FALSE(ResolveVulkanGamescopePqAuthorityCandidate(surface, target, control).Qualified());
}

TEST(VulkanGamescopePqAuthorityTest, ControlRebindRevokesOldCandidate)
{
  const auto surface = MesaNativeSurface();
  const auto target = GamescopePqTarget();
  auto control = GamescopePqControl();
  const auto result = ResolveVulkanGamescopePqAuthorityCandidate(surface, target, control);
  ASSERT_TRUE(result.Qualified());
  control.bindingGeneration++;
  EXPECT_FALSE(IsVulkanGamescopePqAuthorityCandidateCurrent(
      *result.candidate, surface, target, control));
  control.globalName++;
  EXPECT_FALSE(IsVulkanGamescopePqAuthorityCandidateCurrent(
      *result.candidate, surface, target, control));
}

TEST(VulkanGamescopePqAuthorityTest, OutputAndDrawableChangeRevokeOldCandidate)
{
  const auto surface = MesaNativeSurface();
  auto target = GamescopePqTarget();
  const auto control = GamescopePqControl();
  const auto result = ResolveVulkanGamescopePqAuthorityCandidate(surface, target, control);
  ASSERT_TRUE(result.Qualified());
  target.drawableGeneration++;
  EXPECT_FALSE(IsVulkanGamescopePqAuthorityCandidateCurrent(
      *result.candidate, surface, target, control));
  target = GamescopePqTarget();
  target.surfaceIdentity++;
  EXPECT_FALSE(IsVulkanGamescopePqAuthorityCandidateCurrent(
      *result.candidate, surface, target, control));
  target = GamescopePqTarget();
  target.outputGeneration++;
  EXPECT_FALSE(IsVulkanGamescopePqAuthorityCandidateCurrent(
      *result.candidate, surface, target, control));
}

TEST(VulkanGamescopePqAuthorityTest, RuntimeAndExecutionContextChangeRevokeOldCandidate)
{
  const auto surface = MesaNativeSurface();
  auto target = GamescopePqTarget();
  const auto control = GamescopePqControl();
  const auto result = ResolveVulkanGamescopePqAuthorityCandidate(surface, target, control);
  ASSERT_TRUE(result.Qualified());
  target.runtimeGeneration++;
  EXPECT_FALSE(IsVulkanGamescopePqAuthorityCandidateCurrent(
      *result.candidate, surface, target, control));
  target = GamescopePqTarget();
  target.executionContext.contextGeneration++;
  EXPECT_FALSE(IsVulkanGamescopePqAuthorityCandidateCurrent(
      *result.candidate, surface, target, control));
}

TEST(VulkanGamescopePqAuthorityTest, SurfaceRecreationOrHdrWithdrawalRevokesCandidate)
{
  auto surface = MesaNativeSurface();
  const auto target = GamescopePqTarget();
  const auto control = GamescopePqControl();
  const auto result = ResolveVulkanGamescopePqAuthorityCandidate(surface, target, control);
  ASSERT_TRUE(result.Qualified());
  surface.generation++;
  EXPECT_FALSE(IsVulkanGamescopePqAuthorityCandidateCurrent(
      *result.candidate, surface, target, control));
  surface = MesaNativeSurface();
  surface.formats.pop_back();
  EXPECT_FALSE(IsVulkanGamescopePqAuthorityCandidateCurrent(
      *result.candidate, surface, target, control));
}

TEST(VulkanGamescopePqAuthorityTest, UninitialisedIdentitiesCanNeverQualify)
{
  EXPECT_EQ(ResolveVulkanGamescopePqAuthorityCandidate(
                MesaNativeSurface(), {}, GamescopePqControl()).status,
            VulkanGamescopePqAuthorityStatus::INVALID_TARGET_IDENTITY);
  auto control = GamescopePqControl();
  control.displayInfoGeneration = 0;
  EXPECT_EQ(ResolveVulkanGamescopePqAuthorityCandidate(
                MesaNativeSurface(), GamescopePqTarget(), control).status,
            VulkanGamescopePqAuthorityStatus::CONTROL_REPORT_UNAVAILABLE);
}

namespace
{
VkHdrMetadataEXT ValidGamescopeMetadata()
{
  VkHdrMetadataEXT metadata{};
  metadata.sType = VK_STRUCTURE_TYPE_HDR_METADATA_EXT;
  metadata.displayPrimaryRed = {0.68F, 0.32F};
  metadata.displayPrimaryGreen = {0.265F, 0.690F};
  metadata.displayPrimaryBlue = {0.150F, 0.060F};
  metadata.whitePoint = {0.3127F, 0.3290F};
  metadata.maxLuminance = 1000.0F;
  metadata.minLuminance = 0.005F;
  metadata.maxContentLightLevel = 1000.0F;
  metadata.maxFrameAverageLightLevel = 400.0F;
  return metadata;
}

struct GamescopeActivationFixture
{
  VulkanWaylandSurfaceSnapshot surface{MesaNativeSurface()};
  VulkanGamescopePqAuthorityCandidate authority;
  VulkanWaylandPresentationRepresentation representation;

  GamescopeActivationFixture()
  {
    const auto result = ResolveVulkanGamescopePqAuthorityCandidate(
        surface, GamescopePqTarget(), GamescopePqControl());
    if (!result.Qualified())
      return;
    authority = *result.candidate;
    const auto realized = ResolveVulkanWaylandGamescopePqOutputRealization(
        OutputColorRange::FULL, 10, Context(), surface, authority);
    if (!realized.IsValid())
      return;
    representation.signal = MakeVulkanWaylandPresentationFormatContract(*realized.realization);
    representation.format = realized.realization->format;
    representation.colorSpace = realized.realization->colorSpace;
    representation.extent = surface.capabilities.currentExtent;
    representation.imageUsage = representation.signal.requiredImageUsage;
    representation.imageCount = ResolveVulkanWaylandSwapchainImageCount(surface.capabilities);
    representation.compositeAlpha = VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR;
  }
};
} // namespace

TEST(VulkanWaylandOutputRealizationTest, GamescopeStage2dBValidMetadataAndAuthority)
{
  GamescopeActivationFixture f;
  ASSERT_TRUE(f.representation.IsValid());
  EXPECT_EQ(CheckGamescopePqActivation(f.authority, f.authority, f.representation,
                                       f.surface, true, true, ValidGamescopeMetadata()),
            VulkanGamescopePqActivationCheck::READY);
}

TEST(VulkanWaylandOutputRealizationTest, GamescopeStage2dBNoMetadataExtensionFailsClosed)
{
  GamescopeActivationFixture f;
  EXPECT_EQ(CheckGamescopePqActivation(f.authority, f.authority, f.representation,
                                       f.surface, false, true, ValidGamescopeMetadata()),
            VulkanGamescopePqActivationCheck::HDR_METADATA_EXTENSION_UNAVAILABLE);
  EXPECT_EQ(CheckGamescopePqActivation(f.authority, f.authority, f.representation,
                                       f.surface, true, false, ValidGamescopeMetadata()),
            VulkanGamescopePqActivationCheck::HDR_METADATA_DISPATCH_UNAVAILABLE);
}

TEST(VulkanWaylandOutputRealizationTest, GamescopeStage2dBRevokedReportFailsClosed)
{
  GamescopeActivationFixture f;
  auto withdrawn = f.authority;
  withdrawn.control.hdrSupported = false;
  EXPECT_EQ(CheckGamescopePqActivation(f.authority, withdrawn, f.representation,
                                       f.surface, true, true, ValidGamescopeMetadata()),
            VulkanGamescopePqActivationCheck::STALE_AUTHORITY);
  auto renewed = f.authority;
  ++renewed.control.displayInfoGeneration;
  EXPECT_EQ(CheckGamescopePqActivation(f.authority, renewed, f.representation,
                                       f.surface, true, true, ValidGamescopeMetadata()),
            VulkanGamescopePqActivationCheck::STALE_AUTHORITY);
}

TEST(VulkanWaylandOutputRealizationTest, GamescopeStage2dBOutputChangeFailsClosed)
{
  GamescopeActivationFixture f;
  auto moved = f.authority;
  ++moved.target.outputGeneration;
  EXPECT_EQ(CheckGamescopePqActivation(f.authority, moved, f.representation,
                                       f.surface, true, true, ValidGamescopeMetadata()),
            VulkanGamescopePqActivationCheck::STALE_AUTHORITY);
}

TEST(VulkanWaylandOutputRealizationTest, GamescopeStage2dBNamedPairWithdrawalFailsClosed)
{
  GamescopeActivationFixture f;
  f.surface.formats.erase(std::remove_if(
      f.surface.formats.begin(), f.surface.formats.end(),
      [](const auto& entry) { return entry.colorSpace == VK_COLOR_SPACE_HDR10_ST2084_EXT; }),
      f.surface.formats.end());
  EXPECT_EQ(CheckGamescopePqActivation(f.authority, f.authority, f.representation,
                                       f.surface, true, true, ValidGamescopeMetadata()),
            VulkanGamescopePqActivationCheck::STALE_AUTHORITY);
}

TEST(VulkanWaylandOutputRealizationTest, GamescopeStage2dBInvalidMetadataFailsClosed)
{
  GamescopeActivationFixture f;
  auto invalid = ValidGamescopeMetadata();
  invalid.maxLuminance = 0.0F;
  EXPECT_EQ(CheckGamescopePqActivation(f.authority, f.authority, f.representation,
                                       f.surface, true, true, invalid),
            VulkanGamescopePqActivationCheck::INVALID_HDR_METADATA);
  invalid = ValidGamescopeMetadata();
  invalid.displayPrimaryRed.x = std::numeric_limits<float>::quiet_NaN();
  EXPECT_FALSE(IsValidGamescopeHdrMetadata(invalid));
  invalid = ValidGamescopeMetadata();
  invalid.sType = VK_STRUCTURE_TYPE_APPLICATION_INFO;
  EXPECT_FALSE(IsValidGamescopeHdrMetadata(invalid));
}

TEST(VulkanWaylandOutputRealizationTest, GamescopeStage2dBOrdinarySdrCannotUsePqActivation)
{
  GamescopeActivationFixture f;
  auto ordinary = f.representation;
  ordinary.signal.wsiColorAuthority = VulkanWaylandWsiColorAuthority::PASS_THROUGH_NONE;
  EXPECT_EQ(CheckGamescopePqActivation(f.authority, f.authority, ordinary,
                                       f.surface, true, true, ValidGamescopeMetadata()),
            VulkanGamescopePqActivationCheck::STALE_REPRESENTATION);
}

// Stage 2D: a WSI PQ representation must not be constructed from a named
// Vulkan colour space alone. Every successful conversion carries the exact
// Stage 2C.1 candidate and its independent currentness proof.
TEST(VulkanWaylandOutputRealizationTest, GamescopeStage2dSelectsExactNamedPqRepresentation)
{
  const auto surface = MesaNativeSurface();
  auto control = GamescopePqControl();
  auto target = GamescopePqTarget();
  const auto decision = ResolveVulkanGamescopePqAuthorityCandidate(surface, target, control);
  ASSERT_TRUE(decision.Qualified());
  const auto result = ResolveVulkanWaylandGamescopePqOutputRealization(
      OutputColorRange::FULL, 10, Context(), surface, *decision.candidate);
  ASSERT_TRUE(result.IsValid());
  EXPECT_EQ(result.realization->format, VK_FORMAT_A2B10G10R10_UNORM_PACK32);
  EXPECT_EQ(result.realization->colorSpace, VK_COLOR_SPACE_HDR10_ST2084_EXT);
  EXPECT_EQ(result.realization->semanticAuthority,
            VulkanWaylandSemanticAuthority::GAMESCOPE_WSI_HDR10);
  const auto contract = MakeVulkanWaylandPresentationFormatContract(*result.realization);
  EXPECT_EQ(contract.wsiColorAuthority, VulkanWaylandWsiColorAuthority::GAMESCOPE_HDR10_PQ);
  EXPECT_TRUE(contract.IsValidFor(result.realization->format, result.realization->colorSpace));
  EXPECT_FALSE(contract.IsValidFor(result.realization->format, VK_COLOR_SPACE_PASS_THROUGH_EXT));
  EXPECT_FALSE(contract.IsValidFor(VK_FORMAT_B8G8R8A8_UNORM,
                                   VK_COLOR_SPACE_HDR10_ST2084_EXT));
}

TEST(VulkanWaylandOutputRealizationTest, GamescopeStage2dRejectsUnqualifiedCandidate)
{
  const auto surface = MesaNativeSurface();
  const auto result = ResolveVulkanWaylandGamescopePqOutputRealization(
      OutputColorRange::FULL, 10, Context(), surface, {});
  EXPECT_EQ(result.status, VulkanWaylandOutputRealizationStatus::GAMESCOPE_AUTHORITY_UNQUALIFIED);
  EXPECT_FALSE(result.IsValid());
}

TEST(VulkanWaylandOutputRealizationTest, GamescopeStage2dRejectsWrongExecutionContext)
{
  const auto surface = MesaNativeSurface();
  const auto decision = ResolveVulkanGamescopePqAuthorityCandidate(
      surface, GamescopePqTarget(), GamescopePqControl());
  ASSERT_TRUE(decision.Qualified());
  auto mismatched = Context();
  ++mismatched.contextGeneration;
  const auto result = ResolveVulkanWaylandGamescopePqOutputRealization(
      OutputColorRange::FULL, 10, mismatched, surface, *decision.candidate);
  EXPECT_EQ(result.status, VulkanWaylandOutputRealizationStatus::GAMESCOPE_AUTHORITY_UNQUALIFIED);
}

TEST(VulkanWaylandOutputRealizationTest, GamescopeStage2dRejectsWithdrawnNamedPair)
{
  auto surface = MesaNativeSurface();
  const auto decision = ResolveVulkanGamescopePqAuthorityCandidate(
      surface, GamescopePqTarget(), GamescopePqControl());
  ASSERT_TRUE(decision.Qualified());
  surface.formats.erase(std::remove_if(surface.formats.begin(), surface.formats.end(),
                          [](const auto& f) { return f.colorSpace == VK_COLOR_SPACE_HDR10_ST2084_EXT; }),
                        surface.formats.end());
  const auto result = ResolveVulkanWaylandGamescopePqOutputRealization(
      OutputColorRange::FULL, 10, Context(), surface, *decision.candidate);
  EXPECT_EQ(result.status, VulkanWaylandOutputRealizationStatus::GAMESCOPE_PQ_TRANSPORT_STALE);
}

TEST(VulkanWaylandOutputRealizationTest, GamescopeStage2dRejectsSurfaceGenerationChange)
{
  auto surface = MesaNativeSurface();
  const auto decision = ResolveVulkanGamescopePqAuthorityCandidate(
      surface, GamescopePqTarget(), GamescopePqControl());
  ASSERT_TRUE(decision.Qualified());
  ++surface.generation;
  const auto result = ResolveVulkanWaylandGamescopePqOutputRealization(
      OutputColorRange::FULL, 10, Context(), surface, *decision.candidate);
  EXPECT_EQ(result.status, VulkanWaylandOutputRealizationStatus::GAMESCOPE_AUTHORITY_UNQUALIFIED);
}

TEST(VulkanWaylandOutputRealizationTest, GamescopeStage2dCannotUseNamedPqAsSdr)
{
  VulkanWaylandPresentationFormatContract invalid;
  invalid.wsiColorAuthority = VulkanWaylandWsiColorAuthority::GAMESCOPE_HDR10_PQ;
  EXPECT_FALSE(invalid.IsValidFor(VK_FORMAT_B8G8R8A8_UNORM,
                                  VK_COLOR_SPACE_HDR10_ST2084_EXT));
  invalid.wsiColorAuthority = VulkanWaylandWsiColorAuthority::WSI_MANAGED;
  invalid.signal = VulkanWaylandPresentationSignal::PQ;
  invalid.surfaceEncoding = OutputSurfaceEncoding::PQ;
  invalid.primaries = OutputColorPrimaries::BT2020;
  invalid.transfer = OutputColorTransfer::PQ;
  invalid.channelDepth = 10;
  invalid.requireOpaqueComposite = true;
  EXPECT_FALSE(invalid.IsValidFor(VK_FORMAT_A2B10G10R10_UNORM_PACK32,
                                  VK_COLOR_SPACE_HDR10_ST2084_EXT));
}

// Stage 2D-C1: no HDR successor can inherit the predecessor's presentation
// authority; a fresh, exact successor-bound candidate only grants preparation.
TEST(VulkanWaylandOutputRealizationTest, GamescopeStage2dC1ExactSuccessorHandoff)
{
  const auto surface = MesaNativeSurface();
  const auto decision = ResolveVulkanGamescopePqAuthorityCandidate(
      surface, GamescopePqTarget(), GamescopePqControl());
  ASSERT_TRUE(decision.Qualified());
  EXPECT_EQ(CheckGamescopePqPreparationHandoff(*decision.candidate, surface,
                                               GamescopePqTarget(), true, true),
            VulkanGamescopePqHandoffCheck::READY_FOR_PREPARATION);
}

TEST(VulkanWaylandOutputRealizationTest, GamescopeStage2dC1RejectsOtherRuntime)
{
  const auto surface = MesaNativeSurface();
  auto decision = ResolveVulkanGamescopePqAuthorityCandidate(
      surface, GamescopePqTarget(), GamescopePqControl());
  ASSERT_TRUE(decision.Qualified());
  auto other = GamescopePqTarget();
  ++other.runtimeCandidate;
  EXPECT_EQ(CheckGamescopePqPreparationHandoff(*decision.candidate, surface,
                                               other, true, true),
            VulkanGamescopePqHandoffCheck::STALE_CANDIDATE);
}

TEST(VulkanWaylandOutputRealizationTest, GamescopeStage2dC1RejectsChangedDrawable)
{
  const auto surface = MesaNativeSurface();
  const auto decision = ResolveVulkanGamescopePqAuthorityCandidate(
      surface, GamescopePqTarget(), GamescopePqControl());
  ASSERT_TRUE(decision.Qualified());
  auto other = GamescopePqTarget();
  ++other.drawableGeneration;
  EXPECT_EQ(CheckGamescopePqPreparationHandoff(*decision.candidate, surface,
                                               other, true, true),
            VulkanGamescopePqHandoffCheck::STALE_CANDIDATE);
}

TEST(VulkanWaylandOutputRealizationTest, GamescopeStage2dC1RejectsRevokedControl)
{
  const auto surface = MesaNativeSurface();
  const auto decision = ResolveVulkanGamescopePqAuthorityCandidate(
      surface, GamescopePqTarget(), GamescopePqControl());
  ASSERT_TRUE(decision.Qualified());
  auto revoked = *decision.candidate;
  revoked.control.hdrSupported = false;
  EXPECT_EQ(CheckGamescopePqPreparationHandoff(revoked, surface,
                                               GamescopePqTarget(), true, true),
            VulkanGamescopePqHandoffCheck::STALE_CANDIDATE);
}

TEST(VulkanWaylandOutputRealizationTest, GamescopeStage2dC1RequiresPqOutputPolicy)
{
  const auto surface = MesaNativeSurface();
  const auto decision = ResolveVulkanGamescopePqAuthorityCandidate(
      surface, GamescopePqTarget(), GamescopePqControl());
  ASSERT_TRUE(decision.Qualified());
  EXPECT_EQ(CheckGamescopePqPreparationHandoff(*decision.candidate, surface,
                                               GamescopePqTarget(), false, true),
            VulkanGamescopePqHandoffCheck::NOT_PQ_POLICY);
}

TEST(VulkanWaylandOutputRealizationTest, GamescopeStage2dC1RejectsMissingSignalMetadata)
{
  const auto surface = MesaNativeSurface();
  const auto decision = ResolveVulkanGamescopePqAuthorityCandidate(
      surface, GamescopePqTarget(), GamescopePqControl());
  ASSERT_TRUE(decision.Qualified());
  EXPECT_EQ(CheckGamescopePqPreparationHandoff(*decision.candidate, surface,
                                               GamescopePqTarget(), true, false),
            VulkanGamescopePqHandoffCheck::METADATA_UNAVAILABLE);
}

TEST(VulkanWaylandOutputRealizationTest, GamescopeStage2dC1RejectsWithdrawnNamedPair)
{
  auto surface = MesaNativeSurface();
  const auto decision = ResolveVulkanGamescopePqAuthorityCandidate(
      surface, GamescopePqTarget(), GamescopePqControl());
  ASSERT_TRUE(decision.Qualified());
  surface.formats.erase(std::remove_if(
      surface.formats.begin(), surface.formats.end(),
      [](const auto& entry) { return entry.colorSpace == VK_COLOR_SPACE_HDR10_ST2084_EXT; }),
      surface.formats.end());
  EXPECT_EQ(CheckGamescopePqPreparationHandoff(*decision.candidate, surface,
                                               GamescopePqTarget(), true, true),
            VulkanGamescopePqHandoffCheck::STALE_CANDIDATE);
}


// Stage 2D-C2: no fallback metadata is synthesized for the new WSI signal
// owner. The policy must supply an exact, complete HDR10 signal description.
TEST(VulkanWaylandOutputRealizationTest, GamescopeStage2dC2MissingMetadataFailsClosed)
{
  KODI::VIDEO::VideoStaticHdrMetadata metadata;
  EXPECT_FALSE(ConvertGamescopePqOutputMetadata(metadata));
  metadata.masteringDisplay.emplace();
  EXPECT_FALSE(ConvertGamescopePqOutputMetadata(metadata));
  metadata.masteringDisplay->primaries.emplace();
  EXPECT_FALSE(ConvertGamescopePqOutputMetadata(metadata));
  metadata.masteringDisplay->luminance.emplace();
  EXPECT_FALSE(ConvertGamescopePqOutputMetadata(metadata));
}

TEST(VulkanWaylandOutputRealizationTest, GamescopeStage2dC2ExactPolicyMetadataConversion)
{
  KODI::VIDEO::VideoStaticHdrMetadata source;
  source.masteringDisplay.emplace();
  source.masteringDisplay->primaries.emplace();
  auto& p = *source.masteringDisplay->primaries;
  p.red.x = {68, 100}; p.red.y = {32, 100};
  p.green.x = {265, 1000}; p.green.y = {690, 1000};
  p.blue.x = {150, 1000}; p.blue.y = {60, 1000};
  p.whitePoint.x = {3127, 10000}; p.whitePoint.y = {3290, 10000};
  source.masteringDisplay->luminance.emplace();
  auto& l = *source.masteringDisplay->luminance;
  l.minimum = {5, 1000}; l.maximum = {1000, 1};
  source.contentLight.emplace();
  source.contentLight->maxCll = 1000;
  source.contentLight->maxFall = 400;
  const auto converted = ConvertGamescopePqOutputMetadata(source);
  ASSERT_TRUE(converted);
  EXPECT_TRUE(IsValidGamescopeHdrMetadata(*converted));
  EXPECT_EQ(converted->sType, VK_STRUCTURE_TYPE_HDR_METADATA_EXT);
  EXPECT_FLOAT_EQ(converted->maxLuminance, 1000.0F);
  EXPECT_FLOAT_EQ(converted->maxContentLightLevel, 1000.0F);
  EXPECT_FLOAT_EQ(converted->maxFrameAverageLightLevel, 400.0F);
  EXPECT_NEAR(converted->displayPrimaryRed.x, 0.68F, 0.0001F);
}

TEST(VulkanWaylandOutputRealizationTest, GamescopeStage2dC2RejectsInvalidMetadataNumerics)
{
  KODI::VIDEO::VideoStaticHdrMetadata source;
  source.masteringDisplay.emplace();
  source.masteringDisplay->primaries.emplace();
  auto& p = *source.masteringDisplay->primaries;
  p.red.x = {68, 100}; p.red.y = {32, 100};
  p.green.x = {265, 1000}; p.green.y = {690, 1000};
  p.blue.x = {150, 1000}; p.blue.y = {60, 1000};
  p.whitePoint.x = {3127, 10000}; p.whitePoint.y = {3290, 10000};
  source.masteringDisplay->luminance.emplace();
  source.masteringDisplay->luminance->minimum = {5, 1000};
  source.masteringDisplay->luminance->maximum = {1000, 1};
  source.contentLight.emplace();
  source.contentLight->maxCll = 1000;
  source.contentLight->maxFall = 400;
  ASSERT_TRUE(ConvertGamescopePqOutputMetadata(source));
  source.masteringDisplay->primaries->red.x.denominator = 0;
  EXPECT_FALSE(ConvertGamescopePqOutputMetadata(source));
  source.masteringDisplay->primaries->red.x.denominator = 100;
  source.masteringDisplay->luminance->maximum.numerator = 0;
  EXPECT_FALSE(ConvertGamescopePqOutputMetadata(source));
}

TEST(VulkanWaylandOutputRealizationTest, GamescopeStage2eB1aExactMetadataOmissionCertificate)
{
  GamescopeActivationFixture fixture;
  KODI::VIDEO::VideoOutputSignalMetadata signal;
  ASSERT_EQ(signal.decision, KODI::VIDEO::OutputStaticMetadataDecision::OMIT);
  const VulkanGamescopePqSignalCertificate certificate{fixture.authority, 201, 202, signal};
  ASSERT_TRUE(certificate.IsValid());
  EXPECT_TRUE(certificate.Matches(fixture.authority, 201, 202));
  EXPECT_FALSE(certificate.Matches(fixture.authority, 201, 203));
  auto different = fixture.authority;
  ++different.control.displayInfoGeneration;
  EXPECT_FALSE(certificate.Matches(different, 201, 202));

  auto malformed = certificate;
  malformed.signal.staticMetadata.contentLight.emplace();
  EXPECT_FALSE(malformed.IsValid()) << "OMIT must never suppress real metadata";
  malformed = certificate;
  malformed.signal.equivalence = KODI::VIDEO::OutputMetadataEquivalence::PROVEN_SOURCE;
  EXPECT_FALSE(malformed.IsValid()) << "OMIT must remain NOT_PROVEN";
  malformed = certificate;
  malformed.signal.decision = KODI::VIDEO::OutputStaticMetadataDecision::DERIVE;
  EXPECT_FALSE(malformed.IsValid()) << "No fabricated Gamescope mastering metadata";
  malformed = certificate;
  malformed.outputPolicyGeneration = 0;
  EXPECT_FALSE(malformed.IsValid());
}

TEST(VulkanWaylandOutputRealizationTest, GamescopeStage2eB1aCompleteMetadataCertificate)
{
  GamescopeActivationFixture fixture;
  KODI::VIDEO::VideoOutputSignalMetadata signal;
  signal.decision = KODI::VIDEO::OutputStaticMetadataDecision::PRESERVE_EQUIVALENT_SOURCE;
  signal.equivalence = KODI::VIDEO::OutputMetadataEquivalence::PROVEN_SOURCE;
  auto& source = signal.staticMetadata;
  source.masteringDisplay.emplace();
  source.masteringDisplay->primaries.emplace();
  auto& p = *source.masteringDisplay->primaries;
  p.red.x = {68, 100}; p.red.y = {32, 100};
  p.green.x = {265, 1000}; p.green.y = {690, 1000};
  p.blue.x = {150, 1000}; p.blue.y = {60, 1000};
  p.whitePoint.x = {3127, 10000}; p.whitePoint.y = {3290, 10000};
  source.masteringDisplay->luminance.emplace();
  source.masteringDisplay->luminance->minimum = {5, 1000};
  source.masteringDisplay->luminance->maximum = {1000, 1};
  source.contentLight.emplace();
  source.contentLight->maxCll = 1000;
  source.contentLight->maxFall = 400;

  VulkanGamescopePqSignalCertificate certificate{fixture.authority, 201, 202, signal};
  ASSERT_TRUE(certificate.IsValid());
  EXPECT_TRUE(certificate.Matches(fixture.authority, 201, 202));
  certificate.signal.staticMetadata.contentLight.reset();
  EXPECT_FALSE(certificate.IsValid()) << "Incomplete HDR10 metadata is not valid submission";
  certificate.signal = signal;
  certificate.signal.staticMetadata.masteringDisplay->primaries->red.x.denominator = 0;
  EXPECT_FALSE(certificate.IsValid()) << "Invalid metadata numerics remain fail-closed";
}

TEST(VulkanWaylandOutputRealizationTest, GamescopeStage2eB1bOmittedMetadataRequiresNoExtension)
{
  GamescopeActivationFixture fixture;
  ASSERT_TRUE(fixture.representation.IsValid());
  KODI::VIDEO::VideoOutputSignalMetadata signal;
  const VulkanGamescopePqSignalCertificate certificate{fixture.authority, 201, 202, signal};
  ASSERT_TRUE(certificate.IsValid());
  EXPECT_EQ(CheckGamescopePqCertifiedActivation(
                fixture.authority, fixture.authority, fixture.representation, fixture.surface,
                false, false, certificate),
            VulkanGamescopePqActivationCheck::READY)
      << "Explicit OMIT does not need VK_EXT_hdr_metadata or vkSetHdrMetadataEXT";
  auto stale = fixture.authority;
  ++stale.control.displayInfoGeneration;
  EXPECT_EQ(CheckGamescopePqCertifiedActivation(
                fixture.authority, stale, fixture.representation, fixture.surface,
                false, false, certificate),
            VulkanGamescopePqActivationCheck::STALE_AUTHORITY);
  auto wrongCertificate = certificate;
  ++wrongCertificate.authority.target.runtimeGeneration;
  EXPECT_NE(CheckGamescopePqCertifiedActivation(
                fixture.authority, fixture.authority, fixture.representation, fixture.surface,
                false, false, wrongCertificate),
            VulkanGamescopePqActivationCheck::READY);
  auto incomplete = certificate;
  incomplete.signal.staticMetadata.masteringDisplay.emplace();
  EXPECT_EQ(CheckGamescopePqCertifiedActivation(
                fixture.authority, fixture.authority, fixture.representation, fixture.surface,
                false, false, incomplete),
            VulkanGamescopePqActivationCheck::INVALID_HDR_METADATA);
}

TEST(VulkanWaylandOutputRealizationTest, GamescopeStage2eB1bPreservedMetadataNeedsExtension)
{
  GamescopeActivationFixture fixture;
  ASSERT_TRUE(fixture.representation.IsValid());
  KODI::VIDEO::VideoOutputSignalMetadata signal;
  signal.decision = KODI::VIDEO::OutputStaticMetadataDecision::PRESERVE_EQUIVALENT_SOURCE;
  signal.equivalence = KODI::VIDEO::OutputMetadataEquivalence::PROVEN_SOURCE;
  auto& source = signal.staticMetadata;
  source.masteringDisplay.emplace();
  source.masteringDisplay->primaries.emplace();
  auto& p = *source.masteringDisplay->primaries;
  p.red.x = {68, 100}; p.red.y = {32, 100};
  p.green.x = {265, 1000}; p.green.y = {690, 1000};
  p.blue.x = {150, 1000}; p.blue.y = {60, 1000};
  p.whitePoint.x = {3127, 10000}; p.whitePoint.y = {3290, 10000};
  source.masteringDisplay->luminance.emplace();
  source.masteringDisplay->luminance->minimum = {5, 1000};
  source.masteringDisplay->luminance->maximum = {1000, 1};
  source.contentLight.emplace();
  source.contentLight->maxCll = 1000;
  source.contentLight->maxFall = 400;
  const VulkanGamescopePqSignalCertificate certificate{fixture.authority, 201, 202, signal};
  ASSERT_TRUE(certificate.IsValid());
  EXPECT_EQ(CheckGamescopePqCertifiedActivation(
                fixture.authority, fixture.authority, fixture.representation, fixture.surface,
                true, true, certificate),
            VulkanGamescopePqActivationCheck::READY);
  EXPECT_EQ(CheckGamescopePqCertifiedActivation(
                fixture.authority, fixture.authority, fixture.representation, fixture.surface,
                false, true, certificate),
            VulkanGamescopePqActivationCheck::HDR_METADATA_EXTENSION_UNAVAILABLE);
  EXPECT_EQ(CheckGamescopePqCertifiedActivation(
                fixture.authority, fixture.authority, fixture.representation, fixture.surface,
                true, false, certificate),
            VulkanGamescopePqActivationCheck::HDR_METADATA_DISPATCH_UNAVAILABLE);
  auto malformed = certificate;
  malformed.signal.staticMetadata.masteringDisplay->primaries->red.x.denominator = 0;
  EXPECT_EQ(CheckGamescopePqCertifiedActivation(
                fixture.authority, fixture.authority, fixture.representation, fixture.surface,
                true, true, malformed),
            VulkanGamescopePqActivationCheck::INVALID_HDR_METADATA);
}

TEST(VulkanWaylandOutputRealizationTest, GamescopeStage2dC2OldAuthorityCannotCommit)
{
  GamescopeActivationFixture fixture;
  ASSERT_TRUE(fixture.representation.IsValid());
  const auto metadata = ValidGamescopeMetadata();
  auto renewed = fixture.authority;
  ++renewed.control.displayInfoGeneration;
  EXPECT_EQ(CheckGamescopePqActivation(fixture.authority, renewed,
                                      fixture.representation, fixture.surface,
                                      true, true, metadata),
            VulkanGamescopePqActivationCheck::STALE_AUTHORITY);
}

// Stage 2D-C2.1: the Gamescope WSI route can publish only an HDR10-capability
// observation. Video admission, swapchain activation and promotion remain gated
// by their distinct exact owners.
TEST(VulkanGamescopeHdrPolicyBridgeTest, QualifiedNativeWsiProducesHdr10PolicyCapability)
{
  const auto authority = ResolveVulkanGamescopePqAuthorityCandidate(
      MesaNativeSurface(), GamescopePqTarget(), GamescopePqControl());
  ASSERT_TRUE(authority.Qualified());
  const DisplayCapabilityQuery wayland{DisplayCapabilityQueryStatus::UNSUPPORTED};
  const auto merged = KODI::WINDOWING::WAYLAND::MergeQualifiedGamescopeHdrPolicyQuery(
      wayland, authority.candidate);
  EXPECT_EQ(merged.status, DisplayCapabilityQueryStatus::AVAILABLE);
  EXPECT_TRUE(merged.capabilities.SupportsHDR10());
  EXPECT_FALSE(merged.capabilities.SupportsDolbyVision());
  EXPECT_FALSE(merged.capabilities.SupportsHLG());
}

TEST(VulkanGamescopeHdrPolicyBridgeTest, NoLiveAuthorityPreservesCanonicalWaylandResult)
{
  const DisplayCapabilityQuery wayland{DisplayCapabilityQueryStatus::DISCOVERY_INCOMPLETE};
  const auto merged = KODI::WINDOWING::WAYLAND::MergeQualifiedGamescopeHdrPolicyQuery(
      wayland, std::nullopt);
  EXPECT_EQ(merged.status, DisplayCapabilityQueryStatus::DISCOVERY_INCOMPLETE);
  EXPECT_FALSE(merged.capabilities.SupportsHDR10());
}

TEST(VulkanGamescopeHdrPolicyBridgeTest, HdrAdvertisementWithoutPqTransportFailsClosed)
{
  auto authority = ResolveVulkanGamescopePqAuthorityCandidate(
      MesaNativeSurface(), GamescopePqTarget(), GamescopePqControl());
  ASSERT_TRUE(authority.Qualified());
  authority.candidate->transport.colorSpace = VK_COLOR_SPACE_SRGB_NONLINEAR_KHR;
  const DisplayCapabilityQuery wayland{DisplayCapabilityQueryStatus::UNSUPPORTED};
  const auto merged = KODI::WINDOWING::WAYLAND::MergeQualifiedGamescopeHdrPolicyQuery(
      wayland, authority.candidate);
  EXPECT_EQ(merged.status, DisplayCapabilityQueryStatus::UNSUPPORTED);
  EXPECT_FALSE(merged.capabilities.SupportsHDR10());
}

TEST(VulkanGamescopeHdrPolicyBridgeTest, WithdrawalOrOutputIdentityLossRevokesPolicy)
{
  auto authority = ResolveVulkanGamescopePqAuthorityCandidate(
      MesaNativeSurface(), GamescopePqTarget(), GamescopePqControl());
  ASSERT_TRUE(authority.Qualified());
  const DisplayCapabilityQuery wayland{DisplayCapabilityQueryStatus::UNSUPPORTED};
  authority.candidate->control.hdrSupported = false;
  EXPECT_EQ(KODI::WINDOWING::WAYLAND::MergeQualifiedGamescopeHdrPolicyQuery(
                wayland, authority.candidate).status,
            DisplayCapabilityQueryStatus::UNSUPPORTED);
  authority = ResolveVulkanGamescopePqAuthorityCandidate(
      MesaNativeSurface(), GamescopePqTarget(), GamescopePqControl());
  ASSERT_TRUE(authority.Qualified());
  authority.candidate->target.outputGeneration++;
  EXPECT_EQ(KODI::WINDOWING::WAYLAND::MergeQualifiedGamescopeHdrPolicyQuery(
                wayland, authority.candidate).status,
            DisplayCapabilityQueryStatus::UNSUPPORTED);
}

TEST(VulkanGamescopeHdrPolicyBridgeTest, KwinAdvertisedCapabilitiesAreUnchanged)
{
  DisplayCapabilityQuery wayland{DisplayCapabilityQueryStatus::AVAILABLE};
  wayland.capabilities.SetHDR10();
  wayland.capabilities.SetHLG();
  const auto merged = KODI::WINDOWING::WAYLAND::MergeQualifiedGamescopeHdrPolicyQuery(
      wayland, std::nullopt);
  EXPECT_EQ(merged.status, DisplayCapabilityQueryStatus::AVAILABLE);
  EXPECT_TRUE(merged.capabilities.SupportsHDR10());
  EXPECT_TRUE(merged.capabilities.SupportsHLG());
}

// Stage 2D-C2 recovery: PQ video-output signalling uses the exact *prepared*
// Gamescope route, never a fabricated Wayland image-description owner.
TEST(VulkanGamescopePqVideoSignalTest, PreparedNamedTransportPassesPrecommitGate)
{
  GamescopeActivationFixture fixture;
  EXPECT_EQ(CheckGamescopePqVideoSignalPreparation(
                fixture.authority, fixture.surface, fixture.authority.target,
                fixture.representation),
            VulkanGamescopePqVideoSignalCheck::READY);
}

TEST(VulkanGamescopePqVideoSignalTest, WrongSuccessorOwnerFailsClosed)
{
  GamescopeActivationFixture fixture;
  auto wrong = fixture.authority.target;
  ++wrong.runtimeCandidate;
  EXPECT_EQ(CheckGamescopePqVideoSignalPreparation(
                fixture.authority, fixture.surface, wrong, fixture.representation),
            VulkanGamescopePqVideoSignalCheck::STALE_AUTHORITY);
}

TEST(VulkanGamescopePqVideoSignalTest, WithdrawnFormatOrRevokedReportFailsClosed)
{
  GamescopeActivationFixture fixture;
  auto missingPair = fixture.surface;
  missingPair.formats.erase(
      std::remove_if(missingPair.formats.begin(), missingPair.formats.end(),
                     [](const auto& f) {
                       return f.format == VK_FORMAT_A2B10G10R10_UNORM_PACK32 &&
                              f.colorSpace == VK_COLOR_SPACE_HDR10_ST2084_EXT;
                     }),
      missingPair.formats.end());
  EXPECT_NE(CheckGamescopePqVideoSignalPreparation(
                fixture.authority, missingPair, fixture.authority.target,
                fixture.representation),
            VulkanGamescopePqVideoSignalCheck::READY);
  auto withdrawn = fixture.authority;
  withdrawn.control.hdrSupported = false;
  EXPECT_EQ(CheckGamescopePqVideoSignalPreparation(
                withdrawn, fixture.surface, fixture.authority.target,
                fixture.representation),
            VulkanGamescopePqVideoSignalCheck::STALE_AUTHORITY);
}

TEST(VulkanGamescopePqVideoSignalTest, NoNamedRepresentationFailsClosed)
{
  GamescopeActivationFixture fixture;
  EXPECT_EQ(CheckGamescopePqVideoSignalPreparation(
                fixture.authority, fixture.surface, fixture.authority.target, std::nullopt),
            VulkanGamescopePqVideoSignalCheck::STALE_REPRESENTATION);
}

TEST(VulkanWaylandOutputRealizationTest, LinearFp16RequiresExactPassthroughTransport)
{
  auto contract = Contract();
  const auto bound = BindOutputTransformToLogicalComposition(
      contract, {Context(), {1920, 1080}, VK_FORMAT_R16G16B16A16_SFLOAT,
                 VulkanCompositionWorkingMode::SDR_LINEAR_BT709, true, true});
  ASSERT_TRUE(bound);
  contract = *bound;
  contract.channelDepth = 16;
  contract.sdrPixelTransfer = VulkanSdrPixelTransfer::LINEAR;
  ASSERT_TRUE(contract.IsValid());
  auto surface = CapabilitySurface(VulkanSwapchainColorSpaceExtension::ENABLED,
      {Format(VK_FORMAT_B8G8R8A8_UNORM), Format(VK_FORMAT_R16G16B16A16_SFLOAT),
       Format(VK_FORMAT_R16G16B16A16_UNORM)});
  const auto selected = ResolveVulkanWaylandOutputRealization(contract, surface);
  ASSERT_TRUE(selected.IsValid());
  EXPECT_TRUE(selected.realization->IsLinearSdrStorage());
  const auto signal = MakeVulkanWaylandPresentationFormatContract(*selected.realization);
  EXPECT_EQ(signal.signal, VulkanWaylandPresentationSignal::SDR_LINEAR);
  EXPECT_TRUE(signal.IsValidFor(VK_FORMAT_R16G16B16A16_SFLOAT, VK_COLOR_SPACE_PASS_THROUGH_EXT));
  EXPECT_FALSE(signal.IsValidFor(VK_FORMAT_R16G16B16A16_UNORM, VK_COLOR_SPACE_PASS_THROUGH_EXT));
  EXPECT_FALSE(signal.IsValidFor(VK_FORMAT_R16G16B16A16_SFLOAT, VK_COLOR_SPACE_SRGB_NONLINEAR_KHR));
  auto noPair = surface;
  noPair.formats[1].colorSpace = VK_COLOR_SPACE_BT709_LINEAR_EXT;
  EXPECT_FALSE(ResolveVulkanWaylandOutputRealization(contract, noPair).IsValid());
  auto noTransfer = surface;
  noTransfer.capabilities.supportedUsageFlags = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT;
  EXPECT_EQ(ResolveVulkanWaylandOutputRealization(contract, noTransfer).status,
            VulkanWaylandOutputRealizationStatus::TRANSFER_DESTINATION_UNSUPPORTED);
  auto noOpaque = surface;
  noOpaque.capabilities.supportedCompositeAlpha = VK_COMPOSITE_ALPHA_PRE_MULTIPLIED_BIT_KHR;
  EXPECT_FALSE(ResolveVulkanWaylandOutputRealization(contract, noOpaque).IsValid());
  auto wrong = contract;
  wrong.range = OutputColorRange::LIMITED;
  EXPECT_FALSE(ResolveVulkanWaylandOutputRealization(wrong, surface).IsValid());
  wrong = contract;
  wrong.sdrPixelTransfer = VulkanSdrPixelTransfer::BT1886;
  EXPECT_FALSE(ResolveVulkanWaylandOutputRealization(wrong, surface).IsValid());
  // Exercise the two real SDR candidate routes, which lack videoProvenance.
  for (auto candidate : {GuiOnlySdrContract(), NativeSdrVideoContract()})
  {
    const auto logical = BindOutputTransformToLogicalComposition(candidate,
        {Context(), {1920, 1080}, VK_FORMAT_R16G16B16A16_SFLOAT,
         VulkanCompositionWorkingMode::SDR_LINEAR_BT709, true, true});
    ASSERT_TRUE(logical);
    candidate = *logical;
    candidate.channelDepth = 16;
    candidate.sdrPixelTransfer = VulkanSdrPixelTransfer::LINEAR;
    ASSERT_TRUE(candidate.IsValid());
    const auto exact = ResolveVulkanWaylandOutputRealization(candidate, surface);
    ASSERT_TRUE(exact.IsValid());
    EXPECT_TRUE(exact.realization->IsLinearSdrStorage());
  }
  // Automatic/legacy SDR must not silently change just because FP16 is advertised.
  const auto ordinary = ResolveVulkanWaylandOutputRealization(Contract(), surface);
  ASSERT_TRUE(ordinary.IsValid());
  EXPECT_EQ(ordinary.realization->format, VK_FORMAT_B8G8R8A8_UNORM);
}
