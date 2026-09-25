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

VulkanOutputTransformContract SdrContract(OutputColorRange range = OutputColorRange::FULL,
                                          uint8_t depth = 8,
                                          float referenceWhiteNits = 203.0F)
{
  auto contract = Contract(range, depth);
  contract.inputMode = VulkanCompositionWorkingMode::SDR_LINEAR_BT709;
  contract.surfaceEncoding = OutputSurfaceEncoding::SDR;
  contract.primaries = OutputColorPrimaries::BT709;
  contract.transfer = OutputColorTransfer::SDR;
  contract.encoding = OutputEncoding::SDR_BT709;
  contract.sdrReferenceWhiteNits = referenceWhiteNits;
  return contract;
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

TEST(VulkanOutputNumericalPolicyTest, SdrBt1886BlackAndReferenceWhite)
{
  const auto contract = SdrContract();
  const auto black = EvaluateVulkanSdrBt1886InverseReference(contract, 0.0F);
  const auto white = EvaluateVulkanSdrBt1886InverseReference(contract, 1.0F);
  ASSERT_TRUE(black.IsValid());
  ASSERT_TRUE(white.IsValid());
  EXPECT_FLOAT_EQ(black.value, 0.0F);
  EXPECT_FLOAT_EQ(white.value, 1.0F);
}

TEST(VulkanOutputNumericalPolicyTest, SdrBt1886MatchesInverseReference)
{
  const auto contract = SdrContract();
  struct Point
  {
    float linear;
    float encoded;
  };
  constexpr std::array<Point, 14> points{{
      {0.0F, 0.0F},          {0.0001F, 0.0F},      {0.001F, 0.0F},
      {0.002F, 0.01995138F}, {0.005F, 0.05692786F}, {0.010F, 0.09594095F},
      {0.020F, 0.14801718F}, {0.050F, 0.24453161F}, {0.100F, 0.34636191F},
      {0.180F, 0.45901528F}, {0.250F, 0.53508705F}, {0.500F, 0.73420689F},
      {0.750F, 0.88030711F}, {1.000F, 1.0F},
  }};
  for (const auto& point : points)
  {
    const auto result = EvaluateVulkanSdrBt1886InverseReference(contract, point.linear);
    ASSERT_TRUE(result.IsValid());
    EXPECT_NEAR(result.value, point.encoded, 2.0e-7F) << "linear=" << point.linear;
  }
}

TEST(VulkanOutputNumericalPolicyTest, DerivesBt1886ParametersFromNominalBlackAndWhite)
{
  const auto parameters = ResolveVulkanSdrBt1886Parameters(SdrContract());
  ASSERT_TRUE(parameters.has_value());
  EXPECT_NEAR(parameters->normalizedBlack, 0.001F, 1.0e-8F);
  EXPECT_FLOAT_EQ(parameters->normalizedWhite, 1.0F);
  EXPECT_NEAR(parameters->a, 0.870310532767F, 2.0e-7F);
  EXPECT_NEAR(parameters->b, 0.059584833969F, 2.0e-7F);
  EXPECT_FALSE(ResolveVulkanSdrBt1886Parameters(Contract()).has_value());
}

TEST(VulkanOutputNumericalPolicyTest, SdrBt1886NegativeFiniteSanitizesToBlack)
{
  const auto result = EvaluateVulkanSdrBt1886InverseReference(SdrContract(), -1.0F);
  ASSERT_TRUE(result.IsValid());
  EXPECT_FLOAT_EQ(result.value, 0.0F);
}

TEST(VulkanOutputNumericalPolicyTest, SdrBt1886RejectsNonFiniteInput)
{
  const auto contract = SdrContract();
  for (const float value : {std::numeric_limits<float>::quiet_NaN(),
                            std::numeric_limits<float>::infinity(),
                            -std::numeric_limits<float>::infinity()})
  {
    EXPECT_EQ(EvaluateVulkanSdrBt1886InverseReference(contract, value).status,
              VulkanOutputTransferStatus::NON_FINITE_INPUT);
  }
}

TEST(VulkanOutputNumericalPolicyTest, SdrBt1886ClampsAboveReferenceWhite)
{
  const auto result = EvaluateVulkanSdrBt1886InverseReference(SdrContract(), 1.000001F);
  ASSERT_TRUE(result.IsValid());
  EXPECT_FLOAT_EQ(result.value, 1.0F);
}

TEST(VulkanOutputNumericalPolicyTest, SdrReferenceWhiteNitsDoNotAlterNormalizedEncoding)
{
  const auto reference =
      EvaluateVulkanSdrBt1886InverseReference(SdrContract(OutputColorRange::FULL, 8, 203.0F),
                                              0.18F);
  const auto alternate =
      EvaluateVulkanSdrBt1886InverseReference(SdrContract(OutputColorRange::FULL, 8, 100.0F),
                                              0.18F);
  ASSERT_TRUE(reference.IsValid());
  ASSERT_TRUE(alternate.IsValid());
  EXPECT_FLOAT_EQ(reference.value, alternate.value);
}

TEST(VulkanOutputNumericalPolicyTest, SdrRangeAndDepthDoNotAlterTransfer)
{
  const auto full8 = EvaluateVulkanSdrBt1886InverseReference(
      SdrContract(OutputColorRange::FULL, 8), 0.18F);
  const auto limited10 = EvaluateVulkanSdrBt1886InverseReference(
      SdrContract(OutputColorRange::LIMITED, 10), 0.18F);
  ASSERT_TRUE(full8.IsValid());
  ASSERT_TRUE(limited10.IsValid());
  EXPECT_FLOAT_EQ(full8.value, limited10.value);
}

TEST(VulkanOutputNumericalPolicyTest, SdrBt1886IsNotSrgbPiecewiseEncoding)
{
  const auto result = EvaluateVulkanSdrBt1886InverseReference(SdrContract(), 0.01F);
  ASSERT_TRUE(result.IsValid());
  EXPECT_NEAR(result.value, 0.09594095F, 2.0e-7F);
  EXPECT_NE(result.value, 0.01F / 12.92F);
}

TEST(VulkanOutputNumericalPolicyTest, SdrOutputClampsOutOfRangeLinearInputAfterEncoding)
{
  const auto negative = EvaluateVulkanSdrOutputReference(
      SdrContract(OutputColorRange::FULL, 8), -0.5, 1, 0);
  const auto aboveFull = EvaluateVulkanSdrOutputReference(
      SdrContract(OutputColorRange::FULL, 8), 1.5, 1, 0);
  const auto aboveLimited = EvaluateVulkanSdrOutputReference(
      SdrContract(OutputColorRange::LIMITED, 8), 1.5, 1, 0);
  ASSERT_TRUE(negative.IsValid());
  ASSERT_TRUE(aboveFull.IsValid());
  ASSERT_TRUE(aboveLimited.IsValid());
  EXPECT_DOUBLE_EQ(negative.value, 0.0);
  EXPECT_DOUBLE_EQ(aboveFull.value, 1.0);
  EXPECT_DOUBLE_EQ(aboveLimited.value, 235.0 / 255.0);
}

TEST(VulkanOutputNumericalPolicyTest, ExistingPqAndHlgContractsRemainUnchanged)
{
  EXPECT_EQ(EvaluateVulkanSdrBt1886InverseReference(Contract(), 0.5F).status,
            VulkanOutputTransferStatus::UNSUPPORTED_TRANSFER);
  auto hlg = Contract();
  hlg.surfaceEncoding = OutputSurfaceEncoding::HLG;
  hlg.transfer = OutputColorTransfer::HLG;
  hlg.encoding = OutputEncoding::HLG_BT2020;
  EXPECT_EQ(EvaluateVulkanSdrBt1886InverseReference(hlg, 0.5F).status,
            VulkanOutputTransferStatus::UNSUPPORTED_TRANSFER);
  EXPECT_TRUE(EvaluateVulkanOutputTransferReference(Contract(), 1.0F).IsValid());
}

TEST(VulkanOutputNumericalPolicyTest, RgbOutputRangeFullIsIdentityAtBothDepths)
{
  for (const auto depth : {uint8_t{8}, uint8_t{10}})
  {
    for (const double value : {0.0, 0.5, 1.0})
    {
      const auto result = EvaluateVulkanRgbOutputRangeReference(
          value, OutputColorRange::FULL, depth);
      ASSERT_TRUE(result.IsValid());
      EXPECT_DOUBLE_EQ(result.value, value);
    }
  }
}

TEST(VulkanOutputNumericalPolicyTest, RgbOutputRangeLimitedEightBitUsesExactCodeDomain)
{
  const auto black = EvaluateVulkanRgbOutputRangeReference(0.0, OutputColorRange::LIMITED, 8);
  const auto middle = EvaluateVulkanRgbOutputRangeReference(0.5, OutputColorRange::LIMITED, 8);
  const auto white = EvaluateVulkanRgbOutputRangeReference(1.0, OutputColorRange::LIMITED, 8);
  ASSERT_TRUE(black.IsValid());
  ASSERT_TRUE(middle.IsValid());
  ASSERT_TRUE(white.IsValid());
  EXPECT_DOUBLE_EQ(black.value, 16.0 / 255.0);
  EXPECT_DOUBLE_EQ(middle.value, 16.0 / 255.0 + 0.5 * (219.0 / 255.0));
  EXPECT_DOUBLE_EQ(white.value, 235.0 / 255.0);
}

TEST(VulkanOutputNumericalPolicyTest, RgbOutputRangeLimitedTenBitUsesExactCodeDomain)
{
  const auto black = EvaluateVulkanRgbOutputRangeReference(0.0, OutputColorRange::LIMITED, 10);
  const auto middle = EvaluateVulkanRgbOutputRangeReference(0.5, OutputColorRange::LIMITED, 10);
  const auto white = EvaluateVulkanRgbOutputRangeReference(1.0, OutputColorRange::LIMITED, 10);
  ASSERT_TRUE(black.IsValid());
  ASSERT_TRUE(middle.IsValid());
  ASSERT_TRUE(white.IsValid());
  EXPECT_DOUBLE_EQ(black.value, 64.0 / 1023.0);
  EXPECT_DOUBLE_EQ(middle.value, 64.0 / 1023.0 + 0.5 * (876.0 / 1023.0));
  EXPECT_DOUBLE_EQ(white.value, 940.0 / 1023.0);
}

TEST(VulkanOutputNumericalPolicyTest, RgbOutputRangeRejectsInvalidInputsExplicitly)
{
  for (const double value : {std::numeric_limits<double>::quiet_NaN(),
                             std::numeric_limits<double>::infinity(),
                             -std::numeric_limits<double>::infinity()})
  {
    EXPECT_EQ(EvaluateVulkanRgbOutputRangeReference(value, OutputColorRange::FULL, 8).status,
              VulkanRgbOutputRangeStatus::NON_FINITE_INPUT);
  }
  EXPECT_EQ(EvaluateVulkanRgbOutputRangeReference(-0.01, OutputColorRange::FULL, 8).status,
            VulkanRgbOutputRangeStatus::OUT_OF_SIGNAL_DOMAIN);
  EXPECT_EQ(EvaluateVulkanRgbOutputRangeReference(1.01, OutputColorRange::FULL, 8).status,
            VulkanRgbOutputRangeStatus::OUT_OF_SIGNAL_DOMAIN);
  EXPECT_EQ(EvaluateVulkanRgbOutputRangeReference(0.5, OutputColorRange::FULL, 12).status,
            VulkanRgbOutputRangeStatus::UNSUPPORTED_BIT_DEPTH);
  EXPECT_EQ(EvaluateVulkanRgbOutputRangeReference(
                0.5, static_cast<OutputColorRange>(99), 8)
                .status,
            VulkanRgbOutputRangeStatus::INVALID_RANGE);
}

TEST(VulkanOutputNumericalPolicyTest, RgbOutputRangeIsNotQuantisedOrDithered)
{
  const auto result = EvaluateVulkanRgbOutputRangeReference(0.123456789, OutputColorRange::FULL, 8);
  ASSERT_TRUE(result.IsValid());
  EXPECT_DOUBLE_EQ(result.value, 0.123456789);
}

TEST(VulkanOutputNumericalPolicyTest, RgbOutputRangeIsMonotonicAndDepthSpecific)
{
  const auto low8 = EvaluateVulkanRgbOutputRangeReference(0.25, OutputColorRange::LIMITED, 8);
  const auto high8 = EvaluateVulkanRgbOutputRangeReference(0.75, OutputColorRange::LIMITED, 8);
  const auto low10 = EvaluateVulkanRgbOutputRangeReference(0.25, OutputColorRange::LIMITED, 10);
  const auto high10 = EvaluateVulkanRgbOutputRangeReference(0.75, OutputColorRange::LIMITED, 10);
  ASSERT_TRUE(low8.IsValid());
  ASSERT_TRUE(high8.IsValid());
  ASSERT_TRUE(low10.IsValid());
  ASSERT_TRUE(high10.IsValid());
  EXPECT_LT(low8.value, high8.value);
  EXPECT_LT(low10.value, high10.value);
  EXPECT_NE(low8.value, low10.value);
}

TEST(VulkanOutputNumericalPolicyTest, SdrOutputDitherIsFixedSpatialAndHalfLsbBounded)
{
  const double lsb = 1.0 / 255.0;
  EXPECT_DOUBLE_EQ(EvaluateVulkanSdrOutputDitherReference(0, 0), -0.5 * lsb);
  EXPECT_DOUBLE_EQ(EvaluateVulkanSdrOutputDitherReference(1, 0), 0.0);
  EXPECT_DOUBLE_EQ(EvaluateVulkanSdrOutputDitherReference(0, 1), 0.25 * lsb);
  EXPECT_DOUBLE_EQ(EvaluateVulkanSdrOutputDitherReference(1, 1), -0.25 * lsb);
  EXPECT_DOUBLE_EQ(EvaluateVulkanSdrOutputDitherReference(2, 2),
                   EvaluateVulkanSdrOutputDitherReference(0, 0));
}

TEST(VulkanOutputNumericalPolicyTest, SdrOutputReferenceComposesTransferRangeAndDither)
{
  const auto full = EvaluateVulkanSdrOutputReference(SdrContract(OutputColorRange::FULL, 8),
                                                     0.18, 1, 0);
  ASSERT_TRUE(full.IsValid());
  const auto encoded = EvaluateVulkanSdrBt1886InverseReference(
      SdrContract(OutputColorRange::FULL, 8), 0.18F);
  ASSERT_TRUE(encoded.IsValid());
  EXPECT_DOUBLE_EQ(full.value, static_cast<double>(encoded.value));

  const auto limited = EvaluateVulkanSdrOutputReference(
      SdrContract(OutputColorRange::LIMITED, 8), 0.18, 1, 0);
  ASSERT_TRUE(limited.IsValid());
  const auto ranged = EvaluateVulkanRgbOutputRangeReference(
      encoded.value, OutputColorRange::LIMITED, 8);
  ASSERT_TRUE(ranged.IsValid());
  EXPECT_DOUBLE_EQ(limited.value, ranged.value);
}

TEST(VulkanOutputNumericalPolicyTest, SdrOutputReferenceClampsOnlyExplicitDitherEdges)
{
  const auto fullBlack = EvaluateVulkanSdrOutputReference(
      SdrContract(OutputColorRange::FULL, 8), 0.0, 0, 0);
  const auto fullWhite = EvaluateVulkanSdrOutputReference(
      SdrContract(OutputColorRange::FULL, 8), 1.0, 1, 0);
  const auto limitedBlack = EvaluateVulkanSdrOutputReference(
      SdrContract(OutputColorRange::LIMITED, 8), 0.0, 0, 0);
  const auto limitedWhite = EvaluateVulkanSdrOutputReference(
      SdrContract(OutputColorRange::LIMITED, 8), 1.0, 1, 0);
  ASSERT_TRUE(fullBlack.IsValid());
  ASSERT_TRUE(fullWhite.IsValid());
  ASSERT_TRUE(limitedBlack.IsValid());
  ASSERT_TRUE(limitedWhite.IsValid());
  EXPECT_DOUBLE_EQ(fullBlack.value, 0.0);
  EXPECT_DOUBLE_EQ(fullWhite.value, 1.0);
  EXPECT_DOUBLE_EQ(limitedBlack.value, 16.0 / 255.0);
  EXPECT_DOUBLE_EQ(limitedWhite.value, 235.0 / 255.0);
}

TEST(VulkanOutputNumericalPolicyTest, SdrOutputReferencePreservesRangeBeforeDither)
{
  const auto encoded = EvaluateVulkanSdrBt1886InverseReference(
      SdrContract(OutputColorRange::FULL, 8), 0.18F);
  const auto ranged = EvaluateVulkanRgbOutputRangeReference(
      encoded.value, OutputColorRange::LIMITED, 8);
  ASSERT_TRUE(encoded.IsValid());
  ASSERT_TRUE(ranged.IsValid());
  const auto result = EvaluateVulkanSdrOutputReference(
      SdrContract(OutputColorRange::LIMITED, 8), 0.18, 0, 0);
  ASSERT_TRUE(result.IsValid());
  EXPECT_DOUBLE_EQ(result.value,
                   std::clamp(ranged.value - 0.5 / 255.0, 16.0 / 255.0, 235.0 / 255.0));
}

TEST(VulkanOutputNumericalPolicyTest, SdrOutputReferencePropagatesInvalidRange)
{
  auto contract = SdrContract(static_cast<OutputColorRange>(99), 8);
  const auto result = EvaluateVulkanSdrOutputReference(contract, 0.5, 0, 0);
  EXPECT_EQ(result.status, VulkanOutputTransferStatus::INVALID_RANGE);
  EXPECT_FALSE(result.IsValid());
}
