#include "rendering/vulkan/VulkanOutputNumericalPolicy.h"

#include <gtest/gtest.h>

#include <cmath>
#include <limits>

using namespace KODI::RENDERING;
using namespace KODI::RENDERING::VULKAN;
using namespace KODI::VIDEO;

namespace
{
GraphicsExecutionContextIdentity Context()
{
  return {GraphicsBackendType::VULKAN, GraphicsPhysicalDeviceIdentity{7}, 19};
}

VulkanOutputTransformContract Contract(OutputColorRange range = OutputColorRange::FULL,
                                       uint8_t depth = 10)
{
  VulkanOutputTransformContract contract;
  contract.inputTarget = {1, 2, 3, 4, 5, Context()};
  contract.inputExecutionContext = Context();
  contract.inputExtent = {1920, 1080};
  contract.inputFormat = VK_FORMAT_R16G16B16A16_SFLOAT;
  contract.inputLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
  contract.inputMode = VulkanCompositionWorkingMode::HDR_LINEAR_BT2020;
  contract.inputReferenceWhiteIsSdr = true;
  contract.inputPremultipliedAlpha = true;
  contract.surfaceEncoding = OutputSurfaceEncoding::PQ;
  contract.primaries = OutputColorPrimaries::BT2020;
  contract.transfer = OutputColorTransfer::PQ;
  contract.range = range;
  contract.channelDepth = depth;
  contract.encoding = OutputEncoding::PQ_BT2020;
  contract.outputWidth = 1920;
  contract.outputHeight = 1080;
  contract.targetFormat = VideoRenderTargetFormat::RGBA16_FLOAT_OR_BETTER;
  contract.minimumLuminanceNits = 0.1F;
  contract.peakLuminanceNits = 1000.0F;
  contract.luminanceSource = HdrOutputLuminanceSource::ACTIVE_DISPLAY;
  contract.sdrReferenceWhiteNits = 203.0F;
  contract.generations = {1, 2, 3, 4, 5, 6, 7, 19, 8, 9};
  return contract;
}

float ReferencePq(float nits)
{
  constexpr float m1 = 2610.0F / 16384.0F;
  constexpr float m2 = (2523.0F / 4096.0F) * 128.0F;
  constexpr float c1 = 3424.0F / 4096.0F;
  constexpr float c2 = (2413.0F / 4096.0F) * 32.0F;
  constexpr float c3 = (2392.0F / 4096.0F) * 32.0F;
  const float p = std::pow(nits / 10000.0F, m1);
  return std::pow((c1 + c2 * p) / (1.0F + c3 * p), m2);
}
} // namespace

TEST(VulkanOutputNumericalPolicyTest, EvaluatesKnownPqPoints)
{
  const auto contract = Contract();
  EXPECT_FLOAT_EQ(EvaluateVulkanOutputTransferReference(contract, 0.0F).value,
                  ReferencePq(0.0F));
  EXPECT_NEAR(EvaluateVulkanOutputTransferReference(contract, 1.0F).value,
              ReferencePq(203.0F), 1.0e-7F);
  EXPECT_NEAR(EvaluateVulkanOutputTransferReference(contract, 0.5F).value,
              ReferencePq(101.5F), 1.0e-7F);
  EXPECT_NEAR(EvaluateVulkanOutputTransferReference(contract, 10.0F).value,
              ReferencePq(2030.0F), 1.0e-7F);
}

TEST(VulkanOutputNumericalPolicyTest, AcceptsExactTenThousandNitsOnly)
{
  auto contract = Contract();
  contract.sdrReferenceWhiteNits = 1000.0F;
  EXPECT_TRUE(EvaluateVulkanOutputTransferReference(contract, 10.0F).IsValid());
  EXPECT_EQ(EvaluateVulkanOutputTransferReference(contract, 10.000001F).status,
            VulkanOutputTransferStatus::OUT_OF_SIGNAL_DOMAIN);
}

TEST(VulkanOutputNumericalPolicyTest, SanitizesNegativeFiniteInput)
{
  const auto contract = Contract();
  const auto negative = EvaluateVulkanOutputTransferReference(contract, -1.0F);
  const auto black = EvaluateVulkanOutputTransferReference(contract, 0.0F);
  EXPECT_TRUE(negative.IsValid());
  EXPECT_FLOAT_EQ(negative.value, black.value);
}

TEST(VulkanOutputNumericalPolicyTest, RejectsNonFiniteInput)
{
  const auto contract = Contract();
  for (const float value : {std::numeric_limits<float>::quiet_NaN(),
                            std::numeric_limits<float>::infinity(),
                            -std::numeric_limits<float>::infinity()})
  {
    EXPECT_EQ(EvaluateVulkanOutputTransferReference(contract, value).status,
              VulkanOutputTransferStatus::NON_FINITE_INPUT);
  }
}

TEST(VulkanOutputNumericalPolicyTest, RejectsInvalidAndDeferredContracts)
{
  auto invalid = Contract();
  invalid.sdrReferenceWhiteNits = 0.0F;
  EXPECT_EQ(EvaluateVulkanOutputTransferReference(invalid, 0.0F).status,
            VulkanOutputTransferStatus::INVALID_CONTRACT);

  auto sdr = Contract();
  sdr.inputMode = VulkanCompositionWorkingMode::SDR_LINEAR_BT709;
  sdr.surfaceEncoding = OutputSurfaceEncoding::SDR;
  sdr.primaries = OutputColorPrimaries::BT709;
  sdr.transfer = OutputColorTransfer::SDR;
  sdr.encoding = OutputEncoding::SDR_BT709;
  EXPECT_EQ(EvaluateVulkanOutputTransferReference(sdr, 0.0F).status,
            VulkanOutputTransferStatus::UNSUPPORTED_TRANSFER);

  auto hlg = Contract();
  hlg.surfaceEncoding = OutputSurfaceEncoding::HLG;
  hlg.transfer = OutputColorTransfer::HLG;
  hlg.encoding = OutputEncoding::HLG_BT2020;
  EXPECT_EQ(EvaluateVulkanOutputTransferReference(hlg, 0.0F).status,
            VulkanOutputTransferStatus::UNSUPPORTED_TRANSFER);
}

TEST(VulkanOutputNumericalPolicyTest, EvaluatesRgbIndependentlyWithOpaqueAlpha)
{
  const auto result =
      EvaluateVulkanOutputRgbTransferReference(Contract(), {0.0F, 1.0F, 2.0F});
  ASSERT_TRUE(result.IsValid());
  EXPECT_FLOAT_EQ(result.rgb[0], ReferencePq(0.0F));
  EXPECT_NEAR(result.rgb[1], ReferencePq(203.0F), 1.0e-7F);
  EXPECT_NEAR(result.rgb[2], ReferencePq(406.0F), 1.0e-7F);
  EXPECT_FLOAT_EQ(result.alpha, 1.0F);
}

TEST(VulkanOutputNumericalPolicyTest, RgbFailsIfAnyComponentFails)
{
  auto rgb = EvaluateVulkanOutputRgbTransferReference(
      Contract(), {0.0F, std::numeric_limits<float>::quiet_NaN(), 1.0F});
  EXPECT_EQ(rgb.status, VulkanOutputTransferStatus::NON_FINITE_INPUT);

  rgb = EvaluateVulkanOutputRgbTransferReference(Contract(), {0.0F, 100.0F, 1.0F});
  EXPECT_EQ(rgb.status, VulkanOutputTransferStatus::OUT_OF_SIGNAL_DOMAIN);
}

TEST(VulkanOutputNumericalPolicyTest, RangeAndChannelDepthDoNotChangeTransfer)
{
  const auto full8 = EvaluateVulkanOutputRgbTransferReference(
      Contract(OutputColorRange::FULL, 8), {0.1F, 1.0F, 2.0F});
  const auto limited10 = EvaluateVulkanOutputRgbTransferReference(
      Contract(OutputColorRange::LIMITED, 10), {0.1F, 1.0F, 2.0F});
  ASSERT_TRUE(full8.IsValid());
  ASSERT_TRUE(limited10.IsValid());
  EXPECT_EQ(full8.rgb, limited10.rgb);
}
