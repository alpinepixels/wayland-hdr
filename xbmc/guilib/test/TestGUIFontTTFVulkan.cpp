#include "guilib/GUIFontTTF.h"
#include "guilib/GUIFontTTFVulkan.h"

#include <gtest/gtest.h>

TEST(GUIFontTTFVulkan, RegisteredFactorySelectsVulkanFont)
{
  CGUIFontTTFVulkan::Register();
  auto* font = CGUIFontTTF::CreateFromRegisteredFactory("vulkan-test");
  ASSERT_NE(font, nullptr);
  EXPECT_NE(dynamic_cast<CGUIFontTTFVulkan*>(font), nullptr);
  delete font;
  CGUIFontTTF::ClearFactory();
}

TEST(GUIFontTTFVulkan, ClearFactoryRestoresNoOverride)
{
  CGUIFontTTFVulkan::Register();
  auto* font = CGUIFontTTF::CreateFromRegisteredFactory("vulkan-test");
  ASSERT_NE(font, nullptr);
  CGUIFontTTF::ClearFactory();
  EXPECT_EQ(CGUIFontTTF::CreateFromRegisteredFactory("vulkan-test"), nullptr);
  delete font;
}
