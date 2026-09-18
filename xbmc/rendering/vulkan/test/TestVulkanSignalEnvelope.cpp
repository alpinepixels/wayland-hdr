#include "cores/VideoPlayer/VideoSignalEnvelope.h"

#include <gtest/gtest.h>

namespace KODI::VIDEO
{
namespace
{
const GuiCompositionColorDomain SDR{
    GuiColorModel::RGB, GuiColorPrimaries::BT709, GuiColorTransfer::LINEAR,
    GuiColorDomainQualification::QUALIFIED};

LinearSignalEnvelope Bounded(float minimum, float maximum, uint64_t generation = 1)
{
  return LinearSignalEnvelope::Proven(SDR, minimum, maximum, 203.0F,
                                      LinearSignalEnvelopeProvenance::EXPLICITLY_BOUNDED,
                                      generation);
}

LinearSignalBlendContract Blend(uint64_t generation = 3)
{
  return {SDR, GuiBlendOperator::SOURCE_OVER, true, true, 0.0F, 1.0F, generation};
}
} // namespace

TEST(TestVulkanSignalEnvelope, ValidBoundedEnvelopePreservesFacts)
{
  const auto envelope = Bounded(0.0F, 1.0F);
  EXPECT_TRUE(envelope.IsKnown());
  EXPECT_TRUE(envelope.IsStructurallyValid());
  EXPECT_EQ(envelope.unit, LinearSignalEnvelopeUnit::RELATIVE_TO_REFERENCE_WHITE);
  EXPECT_FLOAT_EQ(envelope.sdrReferenceWhiteNits, 203.0F);
}

TEST(TestVulkanSignalEnvelope, InvalidBoundsAndNonFiniteValuesFail)
{
  EXPECT_FALSE(LinearSignalEnvelope::Proven(SDR, 2.0F, 1.0F, 203.0F,
                                             LinearSignalEnvelopeProvenance::EXPLICITLY_BOUNDED,
                                             1)
                   .IsStructurallyValid());
  EXPECT_FALSE(LinearSignalEnvelope::Proven(SDR, NAN, 1.0F, 203.0F,
                                             LinearSignalEnvelopeProvenance::EXPLICITLY_BOUNDED,
                                             1)
                   .IsStructurallyValid());
  EXPECT_FALSE(LinearSignalEnvelope::Proven(SDR, 0.0F, INFINITY, 203.0F,
                                             LinearSignalEnvelopeProvenance::EXPLICITLY_BOUNDED,
                                             1)
                   .IsStructurallyValid());
}

TEST(TestVulkanSignalEnvelope, UnknownRemainsUnknown)
{
  const auto result = DeriveCompositionSignalEnvelope(LinearSignalEnvelope::Unknown(SDR, 1),
                                                       Bounded(0.0F, 1.0F, 2), Blend());
  EXPECT_EQ(result.status, LinearSignalEnvelopeStatus::UNKNOWN);
  EXPECT_FALSE(result.envelope.IsKnown());
  EXPECT_EQ(result.envelope.compositionGeneration, 3);
}

TEST(TestVulkanSignalEnvelope, PremultipliedSourceOverDerivesSdrBound)
{
  const auto result = DeriveCompositionSignalEnvelope(Bounded(0.0F, 1.0F, 1),
                                                       Bounded(0.0F, 1.0F, 2), Blend());
  ASSERT_TRUE(result.IsValid());
  EXPECT_FLOAT_EQ(result.envelope.minimumLinearComponent, 0.0F);
  EXPECT_FLOAT_EQ(result.envelope.maximumLinearComponent, 1.0F);
  EXPECT_EQ(result.envelope.compositionGeneration, 3);
  EXPECT_EQ(result.envelope.provenance, LinearSignalEnvelopeProvenance::PROVEN_BY_COMPOSITION);
}

TEST(TestVulkanSignalEnvelope, LargerDestinationBoundIsPreserved)
{
  const auto result = DeriveCompositionSignalEnvelope(Bounded(0.0F, 4.0F, 1),
                                                       Bounded(0.0F, 1.0F, 2), Blend());
  ASSERT_TRUE(result.IsValid());
  EXPECT_FLOAT_EQ(result.envelope.maximumLinearComponent, 4.0F);
}

TEST(TestVulkanSignalEnvelope, OpaqueWhiteOverBlackDerivesUnitBound)
{
  auto blend = Blend();
  blend.sourceAlphaMinimum = 1.0F;
  blend.sourceAlphaMaximum = 1.0F;
  const auto result = DeriveCompositionSignalEnvelope(Bounded(0.0F, 0.0F, 1),
                                                       Bounded(1.0F, 1.0F, 2), blend);
  ASSERT_TRUE(result.IsValid());
  EXPECT_FLOAT_EQ(result.envelope.minimumLinearComponent, 0.0F);
  EXPECT_FLOAT_EQ(result.envelope.maximumLinearComponent, 1.0F);
}

TEST(TestVulkanSignalEnvelope, NegativeInputDoesNotClaimZeroLowerBound)
{
  const auto result = DeriveCompositionSignalEnvelope(Bounded(-1.0F, 1.0F, 1),
                                                       Bounded(0.0F, 1.0F, 2), Blend());
  ASSERT_TRUE(result.IsValid());
  EXPECT_LT(result.envelope.minimumLinearComponent, 0.0F);
}

TEST(TestVulkanSignalEnvelope, InvalidAlphaOrBlendFailsClosed)
{
  auto blend = Blend();
  blend.sourceAlphaMaximum = 2.0F;
  EXPECT_EQ(DeriveCompositionSignalEnvelope(Bounded(0.0F, 1.0F), Bounded(0.0F, 1.0F), blend).status,
            LinearSignalEnvelopeStatus::INVALID_CONTRACT);
  blend = Blend();
  blend.sourcePremultiplied = false;
  EXPECT_EQ(DeriveCompositionSignalEnvelope(Bounded(0.0F, 1.0F), Bounded(0.0F, 1.0F), blend).status,
            LinearSignalEnvelopeStatus::INVALID_CONTRACT);
  blend = Blend();
  blend.operation = GuiBlendOperator::UNKNOWN;
  EXPECT_EQ(DeriveCompositionSignalEnvelope(Bounded(0.0F, 1.0F), Bounded(0.0F, 1.0F), blend).status,
            LinearSignalEnvelopeStatus::INVALID_CONTRACT);
}

TEST(TestVulkanSignalEnvelope, StaleGenerationIsRejected)
{
  const auto envelope = Bounded(0.0F, 1.0F, 7);
  EXPECT_TRUE(envelope.IsAssociatedWith(7));
  EXPECT_FALSE(envelope.IsAssociatedWith(8));
}
} // namespace KODI::VIDEO
