/*
 *  Copyright (C) 2026 Team Kodi
 *  SPDX-License-Identifier: GPL-2.0-or-later
 */

#include "cores/VideoPlayer/DVDCodecs/Video/VaapiSettingsPolicy.h"
#include "settings/VideoEngineSettingsOptions.h"
#include "settings/lib/Setting.h"
#include "test/TestUtils.h"
#include "utils/XBMCTinyXML.h"

#include <algorithm>
#include <array>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include <gtest/gtest.h>

namespace
{
struct SettingLocation
{
  TiXmlElement* setting{};
  TiXmlElement* section{};
  TiXmlElement* category{};
  TiXmlElement* group{};
};

SettingLocation FindSetting(TiXmlElement* element,
                            std::string_view id,
                            TiXmlElement* section = nullptr,
                            TiXmlElement* category = nullptr,
                            TiXmlElement* group = nullptr)
{
  if (element == nullptr)
    return {};

  const std::string_view tag{element->Value()};
  if (tag == "section")
    section = element;
  else if (tag == "category")
    category = element;
  else if (tag == "group")
    group = element;

  if (tag == "setting")
  {
    const char* const settingId = element->Attribute("id");
    if (settingId != nullptr && settingId == id)
      return {element, section, category, group};
  }

  for (auto* child = element->FirstChildElement(); child != nullptr;
       child = child->NextSiblingElement())
  {
    auto result = FindSetting(child, id, section, category, group);
    if (result.setting != nullptr)
      return result;
  }
  return {};
}

bool HasPropertyCondition(TiXmlElement* element, std::string_view name)
{
  if (element == nullptr)
    return false;

  const auto tag = std::string_view{element->Value()};
  if (tag == "condition" || tag == "dependency")
  {
    const char* const conditionName = element->Attribute("name");
    const char* const on = element->Attribute("on");
    const char* const type = element->Attribute("type");
    const bool visibleDependency = tag != "dependency" ||
                                   (type != nullptr && std::string_view{type} == "visible");
    if (visibleDependency && conditionName != nullptr && conditionName == name && on != nullptr &&
        std::string_view{on} == "property")
      return true;
  }

  for (auto* child = element->FirstChildElement(); child != nullptr;
       child = child->NextSiblingElement())
  {
    if (HasPropertyCondition(child, name))
      return true;
  }
  return false;
}

bool HasUpdateDependency(TiXmlElement* element, std::string_view settingId)
{
  if (element == nullptr)
    return false;

  if (std::string_view{element->Value()} == "dependency")
  {
    const char* const type = element->Attribute("type");
    const char* const setting = element->Attribute("setting");
    if (type != nullptr && setting != nullptr && std::string_view{type} == "update" &&
        std::string_view{setting} == settingId)
      return true;
  }

  for (auto* child = element->FirstChildElement(); child != nullptr;
       child = child->NextSiblingElement())
    if (HasUpdateDependency(child, settingId))
      return true;
  return false;
}

struct DecoderOptionsContext
{
  RenderBackend activeBackend;
  StartupRendererOverride nextRenderer;
  bool haveVaapi{true};
};

std::vector<std::string> OptionValues(const StringSettingOptions& options)
{
  std::vector<std::string> values;
  values.reserve(options.size());
  for (const auto& option : options)
    values.emplace_back(option.value);
  return values;
}

StringSettingOptions PopulateDecoderSettingOptions(const std::shared_ptr<CSettingString>& setting,
                                                   const std::shared_ptr<DecoderOptionsContext>& context)
{
  const KODI::SETTINGS::IntegratedDecoderOptionLabels labels{
      "Auto", "Vulkan Video", "VAAPI", "Software"};
  setting->SetOptionsFiller([context, labels](const SettingConstPtr&,
                                              StringSettingOptions& options,
                                              std::string& /*bestMatchingValue*/)
                            {
                              const EffectiveStartupRendererPreference preference{
                                  true, context->nextRenderer,
                                  KODI::VIDEO::SELECTION::PreferenceSource::SAVED};
                              options = KODI::SETTINGS::BuildIntegratedDecoderPreferenceOptions(
                                  context->activeBackend, preference, context->haveVaapi, labels);
                            });
  return setting->UpdateDynamicOptions();
}

bool LoadDefinitions(const std::string& path, CXBMCTinyXML& document)
{
  const bool loaded = document.LoadFile(path.c_str());
  EXPECT_TRUE(loaded) << path;
  return loaded;
}
} // namespace

TEST(TestVideoEngineSettings, LegacyVaapiSettingsRemainLegacyOnlyAndAreHiddenForIntegratedWayland)
{
  CXBMCTinyXML linux;
  ASSERT_TRUE(LoadDefinitions(XBMC_REF_FILE_PATH("/system/settings/linux.xml"), linux));
  ASSERT_NE(linux.RootElement(), nullptr);

  constexpr std::array<std::string_view, 10> legacyVaapiSettings{
      "videoplayer.usevaapi",       "videoplayer.usevaapimpeg2",
      "videoplayer.usevaapimpeg4",  "videoplayer.usevaapivc1",
      "videoplayer.usevaapivp8",    "videoplayer.usevaapivp9",
      "videoplayer.usevaapihevc",   "videoplayer.usevaapiav1",
      "videoplayer.usevaapiavc",    "videoplayer.prefervaapirender"};
  for (const auto id : legacyVaapiSettings)
  {
    const auto location = FindSetting(linux.RootElement(), id);
    ASSERT_NE(location.setting, nullptr) << id;
    const auto* const visible = location.setting->FirstChildElement("visible");
    ASSERT_NE(visible, nullptr) << id;
    ASSERT_NE(visible->GetText(), nullptr) << id;
    EXPECT_STREQ(visible->GetText(), "false") << id;
    EXPECT_TRUE(HasPropertyCondition(location.setting, "notintegratedwaylandrendering")) << id;
  }

  EXPECT_TRUE(VAAPI::UsesLegacyDecoderPreferences(VAAPI::DecoderSelectionPath::LEGACY_PLATFORM));
  EXPECT_TRUE(VAAPI::UsesLegacyDecoderPreferences(
      VAAPI::DecoderSelectionPath::INTEGRATED_WAYLAND_INSPECTION));
  EXPECT_FALSE(VAAPI::UsesLegacyDecoderPreferences(
      VAAPI::DecoderSelectionPath::INTEGRATED_WAYLAND_PLAYBACK));
}

TEST(TestVideoEngineSettings, VideoEngineControlsAreAdvancedAndScopedToIntegratedWayland)
{
  CXBMCTinyXML settings;
  ASSERT_TRUE(LoadDefinitions(XBMC_REF_FILE_PATH("/system/settings/settings.xml"), settings));
  ASSERT_NE(settings.RootElement(), nullptr);
  CXBMCTinyXML linux;
  ASSERT_TRUE(LoadDefinitions(XBMC_REF_FILE_PATH("/system/settings/linux.xml"), linux));
  ASSERT_NE(linux.RootElement(), nullptr);

  constexpr std::array<std::string_view, 3> commonControls{
      "videoscreen.rendererbackend", "videoscreen.rendererbackend.active",
      "videoscreen.rendererbackend.restart"};
  for (const auto id : commonControls)
  {
    const auto location = FindSetting(settings.RootElement(), id);
    ASSERT_NE(location.setting, nullptr) << id;
    ASSERT_NE(location.category, nullptr) << id;
    ASSERT_NE(location.group, nullptr) << id;
    EXPECT_STREQ(location.category->Attribute("id"), "videoplayer");
    EXPECT_STREQ(location.group->Attribute("id"), "6");
    EXPECT_STREQ(location.group->Attribute("label"), "40919");
    EXPECT_TRUE(HasPropertyCondition(location.setting, "integratedwaylandrendering")) << id;
    const auto* const level = location.setting->FirstChildElement("level");
    ASSERT_NE(level, nullptr) << id;
    ASSERT_NE(level->GetText(), nullptr) << id;
    EXPECT_STREQ(level->GetText(), "2") << id;
  }

  const auto decoder = FindSetting(linux.RootElement(), "videoplayer.decoderbackend");
  ASSERT_NE(decoder.setting, nullptr);
  ASSERT_NE(decoder.category, nullptr);
  ASSERT_NE(decoder.group, nullptr);
  EXPECT_STREQ(decoder.category->Attribute("id"), "videoplayer");
  EXPECT_STREQ(decoder.group->Attribute("id"), "6");
  EXPECT_TRUE(HasPropertyCondition(decoder.setting, "integratedwaylandrendering"));
  EXPECT_TRUE(HasUpdateDependency(decoder.setting, "videoscreen.rendererbackend"));
  const auto* const decoderLevel = decoder.setting->FirstChildElement("level");
  ASSERT_NE(decoderLevel, nullptr);
  ASSERT_NE(decoderLevel->GetText(), nullptr);
  EXPECT_STREQ(decoderLevel->GetText(), "2");
}

TEST(TestVideoEngineSettings, LegacyRenderMethodControlsAreExcludedOnlyFromIntegratedWayland)
{
  CXBMCTinyXML settings;
  ASSERT_TRUE(LoadDefinitions(XBMC_REF_FILE_PATH("/system/settings/settings.xml"), settings));
  ASSERT_NE(settings.RootElement(), nullptr);
  for (const auto id : {"videoplayer.rendermethod", "videoplayer.hqscalers",
                         "videoplayer.hqscalerprecision"})
  {
    const auto location = FindSetting(settings.RootElement(), id);
    ASSERT_NE(location.setting, nullptr) << id;
    EXPECT_TRUE(HasPropertyCondition(location.setting, "notintegratedwaylandrendering")) << id;
  }
  for (const auto id : {"videoplayer.hqscalers", "videoplayer.hqscalerprecision"})
    EXPECT_TRUE(FindSetting(settings.RootElement(), id).setting != nullptr) << id;

  EXPECT_STREQ(FindSetting(settings.RootElement(), "videoplayer.adjustrefreshrate")
                   .setting->Attribute("id"),
               "videoplayer.adjustrefreshrate");
  EXPECT_NE(FindSetting(settings.RootElement(), "winsystem.ishdrdisplay").setting, nullptr);
}

TEST(TestVideoEngineSettings, VideoEngineGroupPrecedesOtherPlayerVideoGroups)
{
  CXBMCTinyXML settings;
  ASSERT_TRUE(LoadDefinitions(XBMC_REF_FILE_PATH("/system/settings/settings.xml"), settings));
  ASSERT_NE(settings.RootElement(), nullptr);

  auto* section = settings.RootElement()->FirstChildElement("section");
  ASSERT_NE(section, nullptr);
  auto* category = section->FirstChildElement("category");
  ASSERT_NE(category, nullptr);
  ASSERT_STREQ(category->Attribute("id"), "videoplayer");

  auto* firstGroup = category->FirstChildElement("group");
  ASSERT_NE(firstGroup, nullptr);
  EXPECT_STREQ(firstGroup->Attribute("id"), "6");
  EXPECT_STREQ(firstGroup->Attribute("label"), "40919");

  const std::array<std::string_view, 6> commonSettingOrder{
      "videoscreen.rendererbackend",
      "videoscreen.rendererbackend.active",
      "videoscreen.rendererbackend.restart",
      "videoscreen.vulkanrenderdevice",
      "videoscreen.vulkansdroutputformat",
      "videoscreen.vulkanhdroutputformat"};
  auto* commonSetting = firstGroup->FirstChildElement("setting");
  for (const auto id : commonSettingOrder)
  {
    ASSERT_NE(commonSetting, nullptr);
    EXPECT_STREQ(commonSetting->Attribute("id"), std::string{id}.c_str());
    commonSetting = commonSetting->NextSiblingElement("setting");
  }

  CXBMCTinyXML linux;
  ASSERT_TRUE(LoadDefinitions(XBMC_REF_FILE_PATH("/system/settings/linux.xml"), linux));
  ASSERT_NE(linux.RootElement(), nullptr);
  auto* platformSection = linux.RootElement()->FirstChildElement("section");
  ASSERT_NE(platformSection, nullptr);
  auto* platformCategory = platformSection->FirstChildElement("category");
  ASSERT_NE(platformCategory, nullptr);
  auto* platformGroup = platformCategory->FirstChildElement("group");
  ASSERT_NE(platformGroup, nullptr);
  ASSERT_STREQ(platformGroup->Attribute("id"), "6");

  auto* decoder = platformGroup->FirstChildElement("setting");
  ASSERT_NE(decoder, nullptr);
  ASSERT_STREQ(decoder->Attribute("id"), "videoplayer.decoderbackend");
  EXPECT_STREQ(decoder->Attribute("before"), "videoscreen.vulkansdroutputformat");

  std::vector<std::string_view> mergedOrder(commonSettingOrder.begin(), commonSettingOrder.end());
  mergedOrder.insert(mergedOrder.begin() + 4, "videoplayer.decoderbackend");
  EXPECT_EQ(mergedOrder,
            (std::vector<std::string_view>{"videoscreen.rendererbackend",
                                           "videoscreen.rendererbackend.active",
                                           "videoscreen.rendererbackend.restart",
                                           "videoscreen.vulkanrenderdevice",
                                           "videoplayer.decoderbackend",
                                           "videoscreen.vulkansdroutputformat",
                                           "videoscreen.vulkanhdroutputformat"}));
}

TEST(TestVideoEngineSettings, PopulatedOpenGlDecoderDropdownOmitsVulkanVideo)
{
  auto setting = std::make_shared<CSettingString>("videoplayer.decoderbackend");
  auto context = std::make_shared<DecoderOptionsContext>(
      DecoderOptionsContext{RenderBackend::OPENGL, StartupRendererOverride::GL});

  const auto options = PopulateDecoderSettingOptions(setting, context);
  EXPECT_EQ(OptionValues(options), (std::vector<std::string>{"auto", "vaapi", "software"}));
}

TEST(TestVideoEngineSettings, PopulatedVulkanDecoderDropdownOffersVulkanVideo)
{
  auto setting = std::make_shared<CSettingString>("videoplayer.decoderbackend");
  auto context = std::make_shared<DecoderOptionsContext>(
      DecoderOptionsContext{RenderBackend::VULKAN, StartupRendererOverride::VULKAN});

  const auto options = PopulateDecoderSettingOptions(setting, context);
  EXPECT_EQ(OptionValues(options),
            (std::vector<std::string>{"auto", "vulkan", "vaapi", "software"}));
}

TEST(TestVideoEngineSettings, PendingRendererChangesMustRemainCompatibleWithActiveBackend)
{
  auto setting = std::make_shared<CSettingString>("videoplayer.decoderbackend");

  for (const auto [active, next] :
       {std::pair{RenderBackend::VULKAN, StartupRendererOverride::GL},
        std::pair{RenderBackend::OPENGL, StartupRendererOverride::VULKAN},
        std::pair{RenderBackend::VULKAN, StartupRendererOverride::AUTO},
        std::pair{RenderBackend::OPENGL, StartupRendererOverride::AUTO}})
  {
    auto context = std::make_shared<DecoderOptionsContext>(DecoderOptionsContext{active, next});
    const auto options = PopulateDecoderSettingOptions(setting, context);
    const auto values = OptionValues(options);
    EXPECT_EQ(std::find(values.begin(), values.end(), "vulkan"), values.end())
        << static_cast<int>(active) << " -> " << static_cast<int>(next);
  }
}

TEST(TestVideoEngineSettings, InvalidPersistedVulkanPreferenceIsNotShownOrRewritten)
{
  auto setting = std::make_shared<CSettingString>("videoplayer.decoderbackend");
  ASSERT_TRUE(setting->SetValue("vulkan"));
  auto context = std::make_shared<DecoderOptionsContext>(
      DecoderOptionsContext{RenderBackend::OPENGL, StartupRendererOverride::GL});

  const auto options = PopulateDecoderSettingOptions(setting, context);
  EXPECT_EQ(OptionValues(options), (std::vector<std::string>{"auto", "vaapi", "software"}));
  EXPECT_EQ(setting->GetValue(), "vulkan");
}

TEST(TestVideoEngineSettings, DynamicOptionsRefreshAfterGraphicsSessionRestart)
{
  auto setting = std::make_shared<CSettingString>("videoplayer.decoderbackend");
  auto context = std::make_shared<DecoderOptionsContext>(
      DecoderOptionsContext{RenderBackend::OPENGL, StartupRendererOverride::GL});

  auto options = PopulateDecoderSettingOptions(setting, context);
  EXPECT_EQ(OptionValues(options), (std::vector<std::string>{"auto", "vaapi", "software"}));

  // A real backend switch requires a new Kodi process. The restarted process publishes Vulkan
  // authority and the same dynamic setting is rebuilt from that new committed identity.
  context->activeBackend = RenderBackend::VULKAN;
  context->nextRenderer = StartupRendererOverride::VULKAN;
  options = setting->UpdateDynamicOptions();
  EXPECT_EQ(OptionValues(options),
            (std::vector<std::string>{"auto", "vulkan", "vaapi", "software"}));
}
