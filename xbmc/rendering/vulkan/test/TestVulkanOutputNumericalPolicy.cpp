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

double IndependentPqReference(double nits)
{
  constexpr double m1 = 2610.0 / 16384.0;
  constexpr double m2 = (2523.0 / 4096.0) * 128.0;
  constexpr double c1 = 3424.0 / 4096.0;
  constexpr double c2 = (2413.0 / 4096.0) * 32.0;
  constexpr double c3 = (2392.0 / 4096.0) * 32.0;
  if (nits == 0.0)
    return std::pow(c1, m2);
  const double normalized = nits / 10000.0;
  const double powered = std::pow(normalized, m1);
  return std::pow((c1 + c2 * powered) / (1.0 + c3 * powered), m2);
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

TEST(VulkanOutputNumericalPolicyTest, NativeLinearHdrUsesAbsoluteNormalizedContainerScale)
{
  // The internal HDR working unit is 203 nits; native linear output is not.
  for (const float nits : {0.0F, 0.005F, 80.0F, 203.0F, 219.7096F, 1000.0F,
                           4000.0F, 10000.0F})
  {
    const float working = HdrLinearWorkingScale::NitsToWorkingUnits(nits);
    const float pixel = HdrLinearOutputScale::FromWorkingUnits(working);
    EXPECT_NEAR(pixel, nits / 10000.0F, 1.0e-7F);
    EXPECT_NEAR(HdrLinearOutputScale::ToNits(pixel), nits, 0.002F);
  }
  EXPECT_NEAR(HdrLinearOutputScale::FromWorkingUnits(1.0F), 0.0203F, 1.0e-7F);
}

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

TEST(VulkanOutputNumericalPolicyTest, PqDomainLimitUsesFixedHdrWorkingScale)
{
  auto contract = Contract();
  contract.sdrReferenceWhiteNits = 1000.0F;
  EXPECT_TRUE(EvaluateVulkanOutputTransferReference(contract, 49.0F).IsValid());
  EXPECT_EQ(EvaluateVulkanOutputTransferReference(contract, 50.0F).status,
            VulkanOutputTransferStatus::OUT_OF_SIGNAL_DOMAIN);
}

TEST(VulkanOutputNumericalPolicyTest, PqReferenceMatchesIndependentHighPrecisionVectors)
{
  struct Vector
  {
    double nits;
    double encoded;
  };
  constexpr std::array<Vector, 11> vectors{{
      {0.0, 7.3095590257839665e-7},
      {0.1, 0.06233686566269587},
      {1.0, 0.1499457321001802},
      {10.0, 0.2996990924209860},
      {100.0, 0.5080784215173990},
      {101.5, 0.5095734436684075},
      {203.0, 0.5806888810416109},
      {406.0, 0.6541758317576151},
      {1000.0, 0.7518270962470410},
      {4000.0, 0.9025723933109373},
      {10000.0, 1.0},
  }};
  const auto contract = Contract();
  for (const auto& vector : vectors)
  {
    const float working = static_cast<float>(vector.nits / 203.0);
    const auto result = EvaluateVulkanOutputTransferReference(contract, working);
    ASSERT_TRUE(result.IsValid()) << "nits=" << vector.nits;
    EXPECT_NEAR(IndependentPqReference(vector.nits), vector.encoded, 2.0e-15)
        << "reference vector nits=" << vector.nits;
    EXPECT_NEAR(result.value, vector.encoded, 3.0e-6) << "nits=" << vector.nits;
  }
}

TEST(VulkanOutputNumericalPolicyTest, ExactPqMaximumIsAcceptedAndNextRepresentableValueRejected)
{
  const auto contract = Contract();
  const float maximumWorking = 10000.0F / HdrLinearWorkingScale::NITS_PER_UNIT;
  EXPECT_TRUE(EvaluateVulkanOutputTransferReference(contract, maximumWorking).IsValid());
  EXPECT_EQ(EvaluateVulkanOutputTransferReference(
                contract, std::nextafter(maximumWorking, std::numeric_limits<float>::infinity()))
                .status,
            VulkanOutputTransferStatus::OUT_OF_SIGNAL_DOMAIN);
}

TEST(VulkanOutputNumericalPolicyTest, PqInputEnvelopeMustBeKnownCurrentAndInsideAbsoluteDomain)
{
  const auto contract = Contract();
  constexpr GuiCompositionColorDomain domain{
      GuiColorModel::RGB, GuiColorPrimaries::BT2020, GuiColorTransfer::LINEAR,
      GuiColorDomainQualification::QUALIFIED};
  const auto known = LinearSignalEnvelope::Proven(
      domain, -0.1F, 1000.0F / 203.0F, 203.0F,
      LinearSignalEnvelopeProvenance::PROVEN_BY_COMPOSITION, 17);
  const auto valid = QualifyVulkanPqInputEnvelope(contract, known, 17, 23);
  ASSERT_TRUE(valid.IsValid());
  EXPECT_FLOAT_EQ(valid.outputEnvelope.minimumAbsoluteNits, 0.0F);
  EXPECT_NEAR(valid.outputEnvelope.maximumAbsoluteNits, 1000.0F, 1.0e-4F);
  EXPECT_EQ(valid.outputEnvelope.targetGeneration, 23U);

  EXPECT_EQ(QualifyVulkanPqInputEnvelope(contract, LinearSignalEnvelope::Unknown(domain, 17), 17,
                                         23)
                .status,
            VulkanPqEnvelopeQualificationStatus::UNKNOWN);
  EXPECT_EQ(QualifyVulkanPqInputEnvelope(contract, known, 18, 23).status,
            VulkanPqEnvelopeQualificationStatus::STALE_GENERATION);
  const auto tooBright = LinearSignalEnvelope::Proven(
      domain, 0.0F, 50.0F, 203.0F, LinearSignalEnvelopeProvenance::PROVEN_BY_COMPOSITION, 17);
  EXPECT_EQ(QualifyVulkanPqInputEnvelope(contract, tooBright, 17, 23).status,
            VulkanPqEnvelopeQualificationStatus::OUT_OF_SIGNAL_DOMAIN);
  const auto nonFinite = LinearSignalEnvelope::Proven(
      domain, 0.0F, std::numeric_limits<float>::infinity(), 203.0F,
      LinearSignalEnvelopeProvenance::PROVEN_BY_COMPOSITION, 17);
  EXPECT_EQ(QualifyVulkanPqInputEnvelope(contract, nonFinite, 17, 23).status,
            VulkanPqEnvelopeQualificationStatus::INVALID_ENVELOPE);
}

TEST(VulkanOutputNumericalPolicyTest, NativeLinearHdrEnvelopeQualifiesExactFloatingStorage)
{
  auto packed = Contract();
  const VulkanLogicalCompositionContract logical{
      Context(), {1920, 1080}, VK_FORMAT_R16G16B16A16_SFLOAT,
      VulkanCompositionWorkingMode::HDR_LINEAR_BT2020, true, true};
  const auto fused = BindOutputTransformToLogicalComposition(packed, logical);
  ASSERT_TRUE(fused);
  packed = *fused;
  packed.minimumLuminanceNits.reset();
  packed.peakLuminanceNits.reset();
  packed.luminanceSource = HdrOutputLuminanceSource::NONE;
  packed.nativePqPolicy = OutputPolicyGenerationIdentity{11, 12};
  ASSERT_TRUE(packed.IsValid());
  auto linear = packed;
  linear.hdrPixelTransfer = VulkanHdrPixelTransfer::LINEAR;
  linear.channelDepth = 16;
  ASSERT_TRUE(linear.IsValid());
  constexpr GuiCompositionColorDomain domain{
      GuiColorModel::RGB, GuiColorPrimaries::BT2020, GuiColorTransfer::LINEAR,
      GuiColorDomainQualification::QUALIFIED};
  const auto input = LinearSignalEnvelope::Proven(
      domain, 0.005F / 203.0F, 1000.0F / 203.0F, 203.0F,
      LinearSignalEnvelopeProvenance::PROVEN_BY_COMPOSITION, 17);
  const auto linearResult = QualifyVulkanPqInputEnvelope(linear, input, 17, 23);
  ASSERT_TRUE(linearResult.IsValid());
  EXPECT_NEAR(linearResult.outputEnvelope.minimumNormalizedCode, 0.0000005F, 1.0e-10F);
  EXPECT_NEAR(linearResult.outputEnvelope.maximumNormalizedCode, 0.1F, 1.0e-7F);
  EXPECT_NEAR(linearResult.outputEnvelope.maximumAbsoluteNits, 1000.0F, 1.0e-4F);
  EXPECT_EQ(linearResult.outputEnvelope.targetGeneration, 23U);
  EXPECT_FLOAT_EQ(EvaluateVulkanOutputTransferReference(linear, 0.0F).value, 0.0F);
  EXPECT_NEAR(EvaluateVulkanOutputTransferReference(linear, 1.0F).value, 0.0203F, 1.0e-7F);
  const auto packedResult = QualifyVulkanPqInputEnvelope(packed, input, 17, 23);
  ASSERT_TRUE(packedResult.IsValid());
  EXPECT_NEAR(packedResult.outputEnvelope.maximumNormalizedCode, ReferencePq(1000.0F), 1.0e-7F);
  EXPECT_EQ(QualifyVulkanPqInputEnvelope(linear, input, 18, 23).status,
            VulkanPqEnvelopeQualificationStatus::STALE_GENERATION);
  EXPECT_EQ(QualifyVulkanPqInputEnvelope(linear, LinearSignalEnvelope::Unknown(domain, 17),
                                         17, 23).status,
            VulkanPqEnvelopeQualificationStatus::UNKNOWN);
  const auto tooBright = LinearSignalEnvelope::Proven(
      domain, 0.0F, 50.0F, 203.0F,
      LinearSignalEnvelopeProvenance::PROVEN_BY_COMPOSITION, 17);
  EXPECT_EQ(QualifyVulkanPqInputEnvelope(linear, tooBright, 17, 23).status,
            VulkanPqEnvelopeQualificationStatus::OUT_OF_SIGNAL_DOMAIN);
  auto wrong = linear;
  wrong.range = OutputColorRange::LIMITED;
  EXPECT_FALSE(QualifyVulkanPqInputEnvelope(wrong, input, 17, 23).IsValid());
  wrong = linear;
  wrong.channelDepth = 10;
  EXPECT_FALSE(QualifyVulkanPqInputEnvelope(wrong, input, 17, 23).IsValid());
  EXPECT_EQ(EvaluateVulkanRgbOutputRangeReference(0.1, OutputColorRange::FULL, 16).status,
            VulkanRgbOutputRangeStatus::UNSUPPORTED_BIT_DEPTH);
}

TEST(VulkanOutputNumericalPolicyTest, PqEnvelopeAppliesNegativePolicyAndLimitedTenBitRange)
{
  const auto contract = Contract(OutputColorRange::LIMITED, 10);
  constexpr GuiCompositionColorDomain domain{
      GuiColorModel::RGB, GuiColorPrimaries::BT2020, GuiColorTransfer::LINEAR,
      GuiColorDomainQualification::QUALIFIED};
  const auto input = LinearSignalEnvelope::Proven(
      domain, -0.5F, 10000.0F / 203.0F, 203.0F,
      LinearSignalEnvelopeProvenance::PROVEN_BY_COMPOSITION, 31);
  const auto result = QualifyVulkanPqInputEnvelope(contract, input, 31, 47);
  ASSERT_TRUE(result.IsValid());
  EXPECT_FLOAT_EQ(result.outputEnvelope.minimumAbsoluteNits, 0.0F);
  EXPECT_FLOAT_EQ(result.outputEnvelope.maximumAbsoluteNits, 10000.0F);
  const auto expectedMinimumCode = EvaluateVulkanRgbOutputRangeReference(
      IndependentPqReference(0.0), OutputColorRange::LIMITED, 10);
  ASSERT_TRUE(expectedMinimumCode.IsValid());
  EXPECT_NEAR(result.outputEnvelope.minimumNormalizedCode,
              expectedMinimumCode.value, 1.0e-7F);
  EXPECT_NEAR(result.outputEnvelope.maximumNormalizedCode, 940.0F / 1023.0F, 1.0e-7F);
  EXPECT_EQ(result.outputEnvelope.targetGeneration, 47U);
}

TEST(VulkanOutputNumericalPolicyTest, PqEnvelopeRejectsUnsupportedWorkingOrOutputSemantics)
{
  constexpr GuiCompositionColorDomain domain{
      GuiColorModel::RGB, GuiColorPrimaries::BT2020, GuiColorTransfer::LINEAR,
      GuiColorDomainQualification::QUALIFIED};
  const auto input = LinearSignalEnvelope::Proven(
      domain, 0.0F, 1.0F, 203.0F, LinearSignalEnvelopeProvenance::PROVEN_BY_COMPOSITION, 5);
  auto sdr = Contract();
  sdr.inputMode = VulkanCompositionWorkingMode::SDR_LINEAR_BT709;
  sdr.surfaceEncoding = OutputSurfaceEncoding::SDR;
  sdr.primaries = OutputColorPrimaries::BT709;
  sdr.transfer = OutputColorTransfer::SDR;
  sdr.encoding = OutputEncoding::SDR_BT709;
  EXPECT_EQ(QualifyVulkanPqInputEnvelope(sdr, input, 5, 6).status,
            VulkanPqEnvelopeQualificationStatus::UNSUPPORTED_DOMAIN);

  auto pq8 = Contract(OutputColorRange::FULL, 8);
  EXPECT_EQ(QualifyVulkanPqInputEnvelope(pq8, input, 5, 6).status,
            VulkanPqEnvelopeQualificationStatus::UNSUPPORTED_DOMAIN);

  auto wrongWhite = input;
  wrongWhite.sdrReferenceWhiteNits = 250.0F;
  EXPECT_EQ(QualifyVulkanPqInputEnvelope(Contract(), wrongWhite, 5, 6).status,
            VulkanPqEnvelopeQualificationStatus::UNSUPPORTED_DOMAIN);
}

TEST(VulkanOutputNumericalPolicyTest, HdrWorkingScaleDefinesNitsPerComponent)
{
  EXPECT_FLOAT_EQ(HdrLinearWorkingScale::NITS_PER_UNIT, 203.0F);
  EXPECT_FLOAT_EQ(HdrLinearWorkingScale::ToNits(0.0F), 0.0F);
  EXPECT_FLOAT_EQ(HdrLinearWorkingScale::ToNits(1.0F), 203.0F);
  EXPECT_FLOAT_EQ(HdrLinearWorkingScale::ToNits(0.5F), 101.5F);
  EXPECT_FLOAT_EQ(HdrLinearWorkingScale::ToNits(2.0F), 406.0F);
}

TEST(VulkanOutputNumericalPolicyTest, GuiReferenceWhiteDoesNotChangeHdrWorkingScale)
{
  for (const float guiReferenceWhiteNits : {100.0F, 203.0F, 250.0F, 1000.0F})
  {
    auto contract = Contract();
    contract.sdrReferenceWhiteNits = guiReferenceWhiteNits;

    const auto result = EvaluateVulkanOutputTransferReference(contract, 1.0F);
    ASSERT_TRUE(result.IsValid());
    EXPECT_NEAR(result.value, ReferencePq(203.0F), 1.0e-7F);
    EXPECT_FLOAT_EQ(contract.sdrReferenceWhiteNits, guiReferenceWhiteNits);
  }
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
