#include "windowing/wayland/WaylandGraphicsDeviceFeedback.h"

#include <gtest/gtest.h>
#include <sys/sysmacros.h>

using namespace KODI::WINDOWING::WAYLAND;
using KODI::RENDERING::GraphicsPhysicalDeviceIdentity;

namespace
{
const auto PrimaryA = makedev(226, 1);
const auto RenderA = makedev(226, 128);
const auto PrimaryB = makedev(226, 2);
const auto RenderB = makedev(226, 129);

DrmRenderNodeResolver Resolver()
{
  return [](dev_t device) -> std::optional<dev_t> {
    if (device == PrimaryA || device == RenderA)
      return RenderA;
    if (device == PrimaryB || device == RenderB)
      return RenderB;
    return std::nullopt;
  };
}
} // namespace

TEST(WaylandGraphicsDeviceFeedbackTest, NormalizesPrimaryAndRenderEvidenceToSameIdentity)
{
  const auto resolver = Resolver();
  const auto primary = NormalizeDrmDeviceIdentity(PrimaryA, resolver);
  const auto render = NormalizeDrmDeviceIdentity(RenderA, resolver);
  ASSERT_TRUE(primary.has_value());
  ASSERT_TRUE(render.has_value());
  EXPECT_EQ(*primary, *render);
  EXPECT_EQ(*primary, GraphicsPhysicalDeviceIdentity::FromDrmDeviceNumbers(226, 128));
}

TEST(WaylandGraphicsDeviceFeedbackTest, FormatsCanonicalIdentityAsDrmNumbers)
{
  EXPECT_EQ(FormatGraphicsPhysicalDeviceIdentity(
                GraphicsPhysicalDeviceIdentity::FromDrmDeviceNumbers(226, 128)),
            "226:128");
}

TEST(WaylandGraphicsDeviceFeedbackTest, RejectsUnusableEvidence)
{
  EXPECT_FALSE(NormalizeDrmDeviceIdentity(0, Resolver()).has_value());
  EXPECT_FALSE(NormalizeDrmDeviceIdentity(PrimaryA, {}).has_value());
  EXPECT_FALSE(NormalizeDrmDeviceIdentity(0x3001, Resolver()).has_value());
}

TEST(WaylandGraphicsDeviceFeedbackTest, SelectsOnlyExactVulkanRenderNodeIdentity)
{
  const auto expected = GraphicsPhysicalDeviceIdentity::FromDrmDeviceNumbers(226, 128);
  const auto other = GraphicsPhysicalDeviceIdentity::FromDrmDeviceNumbers(226, 129);
  const std::vector<DrmRenderNodeCandidate> candidates{{"/dev/dri/renderD129", other},
                                                        {"/dev/dri/renderD128", expected}};
  EXPECT_EQ(SelectExactRenderNodePath(expected, candidates),
            std::optional<std::string>{"/dev/dri/renderD128"});
  EXPECT_FALSE(SelectExactRenderNodePath(other, {}).has_value());
  EXPECT_FALSE(SelectExactRenderNodePath({}, candidates).has_value());
}

TEST(WaylandGraphicsDeviceFeedbackTest, RejectsAmbiguousAliasesForExactIdentity)
{
  const auto expected = GraphicsPhysicalDeviceIdentity::FromDrmDeviceNumbers(226, 128);
  const std::vector<DrmRenderNodeCandidate> candidates{{"/dev/dri/renderD128", expected},
                                                        {"/dev/dri/renderD200", expected}};
  EXPECT_FALSE(SelectExactRenderNodePath(expected, candidates).has_value());
}

TEST(WaylandGraphicsDeviceFeedbackTest, V4UsesMainDevice)
{
  const auto [device, source] = SelectPreferredDrmDevice(5, PrimaryA, {});
  ASSERT_TRUE(device.has_value());
  EXPECT_EQ(*device, PrimaryA);
  EXPECT_STREQ(source, "main_device");
}

TEST(WaylandGraphicsDeviceFeedbackTest, V6UsesFirstSamplingTranche)
{
  const std::vector<WaylandGraphicsDeviceTranche> tranches{{PrimaryA, 1},
                                                            {PrimaryB, 2},
                                                            {RenderA, 2}};
  const auto [device, source] = SelectPreferredDrmDevice(6, std::nullopt, tranches);
  ASSERT_TRUE(device.has_value());
  EXPECT_EQ(*device, PrimaryB);
  EXPECT_STREQ(source, "sampling_tranche");
}

TEST(WaylandGraphicsDeviceFeedbackTest, V6WithoutSamplingTrancheIsUnavailable)
{
  const std::vector<WaylandGraphicsDeviceTranche> tranches{{PrimaryA, 1}};
  const auto [device, source] = SelectPreferredDrmDevice(6, PrimaryB, tranches);
  EXPECT_FALSE(device.has_value());
  EXPECT_STREQ(source, "unavailable");
}

TEST(WaylandGraphicsDeviceFeedbackTest, RetirementIsIdempotentBeforeInitialization)
{
  CWaylandGraphicsDeviceFeedback feedback;
  feedback.Stop();
  feedback.Stop();
  EXPECT_FALSE(feedback.Identity().has_value());
}
