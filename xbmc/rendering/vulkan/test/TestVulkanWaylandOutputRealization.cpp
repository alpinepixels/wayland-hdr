#include "rendering/vulkan/VulkanWaylandOutputRealization.h"

#include <gtest/gtest.h>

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
