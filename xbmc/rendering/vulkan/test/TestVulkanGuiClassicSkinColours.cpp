/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "rendering/vulkan/VulkanGuiLegacyAppearance.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <limits>

#include <gtest/gtest.h>

using namespace KODI::RENDERING::VULKAN;

namespace
{
double IndependentLegacyAppearance(double linear)
{
  if (!(linear > 0.0))
    return 0.0;
  if (linear >= 1.0)
    return 1.0;
  constexpr double gamma = 2.4;
  constexpr double black = 0.001;
  constexpr double white = 1.0;
  const double blackRoot = std::pow(black, 1.0 / gamma);
  const double whiteRoot = std::pow(white, 1.0 / gamma);
  const double span = whiteRoot - blackRoot;
  const double a = std::pow(span, gamma);
  const double b = blackRoot / span;
  const double encoded = std::clamp(std::pow(linear / a, 1.0 / gamma) - b, 0.0, 1.0);
  return std::pow(encoded, 2.2);
}
} // namespace

TEST(VulkanGuiClassicSkinColoursTest, EnvironmentParsingIsFailSafe)
{
  EXPECT_FALSE(ParseVulkanGuiLegacyAppearance(nullptr).present);
  EXPECT_FALSE(ParseVulkanGuiLegacyAppearance("").present);
  EXPECT_TRUE(ParseVulkanGuiLegacyAppearance("0").present);
  EXPECT_FALSE(ParseVulkanGuiLegacyAppearance("0").enabled);
  EXPECT_TRUE(ParseVulkanGuiLegacyAppearance("1").enabled);
  const auto invalid = ParseVulkanGuiLegacyAppearance("true");
  EXPECT_TRUE(invalid.present);
  EXPECT_FALSE(invalid.valid);
  EXPECT_FALSE(invalid.enabled);
}

TEST(VulkanGuiClassicSkinColoursTest, EnvironmentOverridesSettingOnlyWhenValid)
{
  for (const bool setting : {false, true})
  {
    EXPECT_EQ(ResolveVulkanGuiLegacyAppearancePreference(ParseVulkanGuiLegacyAppearance(nullptr),
                                                         setting),
              setting);
    EXPECT_EQ(ResolveVulkanGuiLegacyAppearancePreference(ParseVulkanGuiLegacyAppearance("bad"),
                                                         setting),
              setting);
    EXPECT_FALSE(ResolveVulkanGuiLegacyAppearancePreference(
        ParseVulkanGuiLegacyAppearance("0"), setting));
    EXPECT_TRUE(ResolveVulkanGuiLegacyAppearancePreference(
        ParseVulkanGuiLegacyAppearance("1"), setting));
  }
}

TEST(VulkanGuiClassicSkinColoursTest, ActivationRequiresGuiAndLinearOutput)
{
  EXPECT_FALSE(ResolveVulkanGuiLegacyAppearanceActivation(false, true, true));
  EXPECT_FALSE(ResolveVulkanGuiLegacyAppearanceActivation(true, false, true));
  EXPECT_FALSE(ResolveVulkanGuiLegacyAppearanceActivation(true, true, false));
  EXPECT_TRUE(ResolveVulkanGuiLegacyAppearanceActivation(true, true, true));

  EXPECT_EQ(MakeVulkanGuiCompositionFlags(false, false), 0U);
  EXPECT_EQ(MakeVulkanGuiCompositionFlags(true, false),
            VULKAN_GUI_COMPOSITION_FLAG_HDR_LINEAR_BT2020);
  EXPECT_EQ(MakeVulkanGuiCompositionFlags(false, true),
            VULKAN_GUI_COMPOSITION_FLAG_LEGACY_APPEARANCE);
  EXPECT_EQ(MakeVulkanGuiCompositionFlags(true, true),
            VULKAN_GUI_COMPOSITION_FLAG_HDR_LINEAR_BT2020 |
                VULKAN_GUI_COMPOSITION_FLAG_LEGACY_APPEARANCE);
}

TEST(VulkanGuiClassicSkinColoursTest, DenseNeutralAndRgbReference)
{
  EXPECT_FLOAT_EQ(EvaluateVulkanGuiLegacyAppearanceChannel(0.0F), 0.0F);
  EXPECT_FLOAT_EQ(EvaluateVulkanGuiLegacyAppearanceChannel(1.0F), 1.0F);
  EXPECT_FLOAT_EQ(EvaluateVulkanGuiLegacyAppearanceChannel(2.0F), 1.0F);
  EXPECT_FLOAT_EQ(EvaluateVulkanGuiLegacyAppearanceChannel(-1.0F), 0.0F);

  // Dense near-black coverage includes the normalized BT.1886 clamp boundary.
  for (uint32_t index = 0; index <= 4096; ++index)
  {
    const double linear = static_cast<double>(index) / 4096.0 * 0.02;
    EXPECT_NEAR(EvaluateVulkanGuiLegacyAppearanceChannel(static_cast<float>(linear)),
                IndependentLegacyAppearance(linear), 2.0e-6)
        << "linear=" << linear;
  }
  constexpr std::array<double, 9> values{0.0,  0.0003035269835488375, 0.001,
                                         0.0012141079341953501, 0.01, 0.21586050011389926,
                                         0.5,  0.99, 1.0};
  for (const double linear : values)
    EXPECT_NEAR(EvaluateVulkanGuiLegacyAppearanceChannel(static_cast<float>(linear)),
                IndependentLegacyAppearance(linear), 2.0e-6)
        << "linear=" << linear;

  const auto colour = EvaluateVulkanGuiLegacyAppearancePremultiplied({0.2F, 0.1F, 0.05F, 1.0F});
  EXPECT_NEAR(colour[0], IndependentLegacyAppearance(0.2), 2.0e-6);
  EXPECT_NEAR(colour[1], IndependentLegacyAppearance(0.1), 2.0e-6);
  EXPECT_NEAR(colour[2], IndependentLegacyAppearance(0.05), 2.0e-6);
  EXPECT_FLOAT_EQ(colour[3], 1.0F);
}

TEST(VulkanGuiClassicSkinColoursTest, PreservesPremultipliedCoverage)
{
  constexpr float alpha = 0.5F;
  const auto translucent =
      EvaluateVulkanGuiLegacyAppearancePremultiplied({0.25F, 0.125F, 0.0625F, alpha});
  constexpr std::array<double, 3> straight{0.5, 0.25, 0.125};
  for (std::size_t channel = 0; channel < 3; ++channel)
  {
    EXPECT_NEAR(translucent[channel],
                IndependentLegacyAppearance(straight[channel]) * static_cast<double>(alpha),
                2.0e-6);
    EXPECT_GE(translucent[channel], 0.0F);
    EXPECT_LE(translucent[channel], alpha);
  }
  EXPECT_FLOAT_EQ(translucent[3], alpha);

  // Directly transforming premultiplied 0.5 would give 0.506758 > alpha.
  const auto halfWhite = EvaluateVulkanGuiLegacyAppearancePremultiplied({0.5F, 0.5F, 0.5F, 0.5F});
  for (std::size_t channel = 0; channel < 3; ++channel)
  {
    EXPECT_NEAR(halfWhite[channel], 0.5, 2.0e-6);
    EXPECT_LE(halfWhite[channel], 0.5F);
  }
  EXPECT_FLOAT_EQ(halfWhite[3], 0.5F);

  for (const auto& transparent :
       {EvaluateVulkanGuiLegacyAppearancePremultiplied({0.0F, 0.0F, 0.0F, 0.0F}),
        EvaluateVulkanGuiLegacyAppearancePremultiplied({1.0F, 1.0F, 1.0F, 0.0F}),
        EvaluateVulkanGuiLegacyAppearancePremultiplied({1.0F, 1.0F, 1.0F, 2.0F}),
        EvaluateVulkanGuiLegacyAppearancePremultiplied(
            {1.0F, 1.0F, 1.0F, std::numeric_limits<float>::quiet_NaN()})})
    for (const float component : transparent)
      EXPECT_FLOAT_EQ(component, 0.0F);
}

TEST(VulkanGuiClassicSkinColoursTest, SettingAppliesLiveWithoutEnvironment)
{
  // Only meaningful when the flight override is absent; it would otherwise win.
  if (ParseVulkanGuiLegacyAppearance(std::getenv("KODI_VULKAN_GUI_LEGACY_APPEARANCE")).present)
    GTEST_SKIP() << "KODI_VULKAN_GUI_LEGACY_APPEARANCE is set";
  const bool original = GetVulkanGuiLegacyAppearance();
  SetVulkanGuiLegacyAppearanceSetting(false);
  EXPECT_FALSE(GetVulkanGuiLegacyAppearance());
  SetVulkanGuiLegacyAppearanceSetting(true);
  EXPECT_TRUE(GetVulkanGuiLegacyAppearance());
  SetVulkanGuiLegacyAppearanceSetting(original);
}
