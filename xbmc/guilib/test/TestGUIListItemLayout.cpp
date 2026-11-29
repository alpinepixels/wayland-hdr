/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "FileItem.h"
#include "GUIInfoManager.h"
#include "ServiceBroker.h"
#include "guilib/GUIComponent.h"
#include "guilib/GUIControlGroup.h"
#include "guilib/GUIListContainer.h"
#include "guilib/GUIListItem.h"
#include "guilib/GUIListItemLayout.h"
#include "guilib/GUIWindowManager.h"
#include "utils/XBMCTinyXML.h"
#include "windowing/WinSystem.h"

#include <memory>
#include <string>
#include <vector>

#include <gtest/gtest.h>

namespace
{
using namespace std::string_literals;

class CTestGroup : public CGUIControlGroup
{
public:
  using CGUIControlLookup::GetLookup;
};

class CTestContainer : public CGUIListContainer
{
public:
  CTestContainer() : CGUIListContainer(0, 1, 0, 0, 100, 100, VERTICAL, CScroller(0), 0) {}
  explicit CTestContainer(const CTestContainer& other) : CGUIListContainer(other) {}

  using CGUIBaseContainer::Reset;
  using CGUIBaseContainer::FreeMemory;
  using CGUIBaseContainer::GetMaterializedItemIndices;
  using CGUIBaseContainer::HasCurrentMaterializedItemIndex;

  void AddBareItem(const std::shared_ptr<CGUIListItem>& item)
  {
    InvalidateMaterializedItems();
    m_items.emplace_back(item);
  }

  void Materialize(int index, bool focused = false)
  {
    auto& item = *m_items.at(index);
    item.SetCurrentItem(index + 1);
    CreateItemLayout(item, focused ? m_focusedLayouts.front() : m_layouts.front(), focused);
  }

  const std::shared_ptr<CGUIListItem>& Item(int index) const { return m_items.at(index); }

  void AddItem(const std::shared_ptr<CGUIListItem>& item)
  {
    m_items.emplace_back(item);
    ASSERT_FALSE(m_layouts.empty());
    ASSERT_FALSE(m_focusedLayouts.empty());
    item->SetLayout(std::make_unique<CGUIListItemLayout>(m_layouts.front(), this));
    item->SetFocusedLayout(std::make_unique<CGUIListItemLayout>(m_focusedLayouts.front(), this));
  }
};

class CGUITestComponent : public CGUIComponent
{
public:
  CGUITestComponent() : CGUIComponent(false)
  {
    m_pWindowManager = std::make_unique<CGUIWindowManager>();
    m_guiInfoManager = std::make_unique<CGUIInfoManager>();
    CServiceBroker::RegisterGUI(this);
  }
};

class CTestWinSystem : public CWinSystemBase
{
public:
  DisplayCapabilityQuery QueryDisplayCapabilities() const override
  {
    return {DisplayCapabilityQueryStatus::UNSUPPORTED};
  }

  CTestWinSystem() : m_previousWinSystem(CServiceBroker::GetWinSystem())
  {
    CServiceBroker::RegisterWinSystem(this);
  }

  ~CTestWinSystem() override
  {
    if (m_previousWinSystem)
      CServiceBroker::RegisterWinSystem(m_previousWinSystem);
    else
      CServiceBroker::UnregisterWinSystem();
  }

  bool CreateNewWindow(const std::string& name, bool fullScreen, RESOLUTION_INFO& res) override
  {
    return true;
  }
  bool ResizeWindow(int newWidth, int newHeight, int newLeft, int newTop) override { return true; }
  bool SetFullScreen(bool fullScreen, RESOLUTION_INFO& res, bool blankOtherDisplays) override
  {
    return true;
  }
  void Register(IDispResource* resource) override {}
  void Unregister(IDispResource* resource) override {}

private:
  CWinSystemBase* m_previousWinSystem;
};

class TestGUIListItemLayout : public testing::Test
{
protected:
  void LoadLayouts(CTestContainer& container)
  {
    CXBMCTinyXML xml;
    ASSERT_TRUE(xml.Parse(R"(<control type="list">
      <itemlayout width="100" height="20">
        <control type="group" id="10">
          <control type="group" id="11"><control type="group" id="15"/></control>
          <control type="list" id="12">
            <width>100</width><height>20</height>
            <itemlayout width="100" height="20"><control type="group" id="13"/></itemlayout>
            <focusedlayout width="100" height="20"><control type="group" id="14"/></focusedlayout>
          </control>
        </control>
      </itemlayout>
      <focusedlayout width="100" height="20">
        <control type="group" id="20"><control type="group" id="21"/></control>
      </focusedlayout>
    </control>)"s));
    container.LoadLayout(xml.RootElement());
  }

private:
  CTestWinSystem m_winSystem;
  CGUITestComponent m_gui;
};
} // namespace

TEST_F(TestGUIListItemLayout, GuiOnlyRetentionQualifiesNormalAndFocusedTemplates)
{
  CTestContainer container;
  LoadLayouts(container);
  EXPECT_TRUE(container.CanRetainGuiOnlyControl(true));
}

TEST_F(TestGUIListItemLayout, TemplateRetentionReusesStructureAndRequalifiesAfterMutation)
{
  class CCountingGroup : public CGUIControlGroup
  {
  public:
    CCountingGroup() { ControlType = GUICONTROL_LISTGROUP; }
    bool CanRetainGuiOnlyControl(bool layoutTemplate, bool ancestorHidden) const override
    {
      ++checks;
      return CGUIControlGroup::CanRetainGuiOnlyControl(layoutTemplate, ancestorHidden);
    }
    mutable unsigned int checks{0};
  };
  class CUnsupportedGroup : public CGUIControlGroup
  {
  public:
    CUnsupportedGroup() { ControlType = GUICONTROL_UNKNOWN; }
  };

  CTestGroup ancestor;
  CGUIListItemLayout layout;
  layout.SetParentControl(&ancestor);
  CXBMCTinyXML xml;
  ASSERT_TRUE(xml.Parse(R"(<itemlayout width="100" height="20">
    <control type="group" id="10"/>
  </itemlayout>)"s));
  layout.LoadLayout(xml.RootElement(), 0, false, 100, 100);
  auto* group = dynamic_cast<CGUIControlGroup*>(ancestor.GetControl(10));
  ASSERT_NE(group, nullptr);
  auto* counting = new CCountingGroup;
  group->AddControl(counting);

  EXPECT_TRUE(layout.CanRetainGuiOnlyControl());
  EXPECT_TRUE(layout.CanRetainGuiOnlyControl());
  EXPECT_EQ(counting->checks, 1u);

  // An unknown descendant must revoke the previous positive certificate.
  auto* unsupported = new CUnsupportedGroup;
  counting->AddControl(unsupported);
  EXPECT_FALSE(layout.CanRetainGuiOnlyControl());
  EXPECT_FALSE(layout.CanRetainGuiOnlyControl());
  EXPECT_EQ(counting->checks, 2u);

  ASSERT_TRUE(counting->RemoveControl(unsupported));
  delete unsupported;
  EXPECT_TRUE(layout.CanRetainGuiOnlyControl());
  EXPECT_EQ(counting->checks, 3u);

  counting->AddControl(new CUnsupportedGroup);
  EXPECT_FALSE(layout.CanRetainGuiOnlyControl());
  counting->ClearAll();
  EXPECT_TRUE(layout.CanRetainGuiOnlyControl());
  EXPECT_EQ(counting->checks, 5u);
}

TEST_F(TestGUIListItemLayout, NestedTemplateAdditionRevokesRetentionCertificate)
{
  CTestGroup ancestor;
  CGUIListItemLayout layout;
  layout.SetParentControl(&ancestor);
  CXBMCTinyXML xml;
  ASSERT_TRUE(xml.Parse(R"(<itemlayout width="100" height="20">
    <control type="list" id="12">
      <width>100</width><height>20</height>
      <itemlayout width="100" height="20"><control type="group" id="13"/></itemlayout>
    </control>
  </itemlayout>)"s));
  layout.LoadLayout(xml.RootElement(), 0, false, 100, 100);
  ASSERT_TRUE(layout.CanRetainGuiOnlyControl());
  ASSERT_TRUE(layout.CanRetainGuiOnlyControl());

  auto* nested = dynamic_cast<CGUIBaseContainer*>(ancestor.GetControl(12));
  ASSERT_NE(nested, nullptr);
  CXBMCTinyXML appended;
  ASSERT_TRUE(appended.Parse(R"(<control type="list">
    <focusedlayout width="100" height="20"><control type="videowindow" id="14"/></focusedlayout>
  </control>)"s));
  nested->LoadLayout(appended.RootElement());
  EXPECT_FALSE(layout.CanRetainGuiOnlyControl());
}

TEST_F(TestGUIListItemLayout, MaterializedIndexTracksLocalAndExternalAllocations)
{
  CTestContainer container;
  LoadLayouts(container);
  for (int index = 0; index < 256; ++index)
    container.AddBareItem(std::make_shared<CGUIListItem>());

  EXPECT_TRUE(container.GetMaterializedItemIndices().empty());
  ASSERT_TRUE(container.HasCurrentMaterializedItemIndex());

  container.Materialize(150);
  EXPECT_TRUE(container.HasCurrentMaterializedItemIndex());
  container.Materialize(3, true);
  EXPECT_TRUE(container.HasCurrentMaterializedItemIndex());
  container.Materialize(150, true);
  EXPECT_TRUE(container.HasCurrentMaterializedItemIndex());
  EXPECT_EQ(container.GetMaterializedItemIndices(), (std::vector<int>{3, 150}));

  // A layout can be allocated through a shared reference, outside ProcessItem.
  container.Item(200)->SetLayout(std::make_unique<CGUIListItemLayout>());
  EXPECT_FALSE(container.HasCurrentMaterializedItemIndex());
  EXPECT_EQ(container.GetMaterializedItemIndices(), (std::vector<int>{3, 150, 200}));

  container.Item(150)->FreeMemory();
  EXPECT_TRUE(container.HasCurrentMaterializedItemIndex());
  EXPECT_EQ(container.GetMaterializedItemIndices(), (std::vector<int>{3, 200}));
  container.Materialize(150);
  EXPECT_TRUE(container.HasCurrentMaterializedItemIndex());
  EXPECT_EQ(container.GetMaterializedItemIndices(), (std::vector<int>{3, 150, 200}));

  container.Reset();
  EXPECT_TRUE(container.GetMaterializedItemIndices().empty());
}

TEST_F(TestGUIListItemLayout, MaterializedIndexPreservesSharedAliasesAndKeepRanges)
{
  CTestContainer container;
  LoadLayouts(container);
  auto shared = std::make_shared<CGUIListItem>();
  for (int index = 0; index < 256; ++index)
    container.AddBareItem(index == 5 || index == 190 ? shared : std::make_shared<CGUIListItem>());

  ASSERT_TRUE(container.GetMaterializedItemIndices().empty());
  container.Materialize(190);
  // The sparse index must rediscover both occurrences of the shared item.
  EXPECT_FALSE(container.HasCurrentMaterializedItemIndex());
  EXPECT_EQ(container.GetMaterializedItemIndices(), (std::vector<int>{5, 190}));
  container.FreeMemory(180, 200);
  EXPECT_EQ(shared->GetLayout(), nullptr);
  EXPECT_TRUE(container.GetMaterializedItemIndices().empty());

  for (int index : {0, 20, 21, 219, 220, 255})
    container.Materialize(index);
  container.FreeMemory(220, 20);
  EXPECT_EQ(container.GetMaterializedItemIndices(), (std::vector<int>{0, 20, 220, 255}));
  container.FreeMemory(20, 220);
  EXPECT_EQ(container.GetMaterializedItemIndices(), (std::vector<int>{20, 220}));
  container.FreeMemory(20, 20);
  EXPECT_EQ(container.GetMaterializedItemIndices(), (std::vector<int>{20, 220}));
}

TEST_F(TestGUIListItemLayout, MaterializedDepthKeepsFocusedItemLast)
{
  class CDepthWitness : public CGUIControlGroup
  {
  public:
    CDepthWitness(int tag, std::vector<int>& visits) : m_tag(tag), m_visits(visits)
    {
      ControlType = GUICONTROL_LISTGROUP;
    }

    CDepthWitness* Clone() const override { return new CDepthWitness(*this); }
    void AssignDepth() override { m_visits.emplace_back(m_tag); }

  private:
    int m_tag;
    std::vector<int>& m_visits;
  };

  std::vector<int> visits;
  CTestGroup ancestor;
  CTestContainer container;
  for (int index = 0; index < 256; ++index)
    container.AddBareItem(std::make_shared<CGUIListItem>());

  // The focused item is at offset + cursor == 0. Each materialized
  // layout records its depth assignment instead of using the GPU.
  for (int index : {0, 5, 200})
  {
    for (bool focused : {false, true})
    {
      const int tag = index * 2 + (focused ? 1 : 0);
      const int id = tag + 10;
      CXBMCTinyXML xml;
      ASSERT_TRUE(xml.Parse("<itemlayout width=\"100\" height=\"20\"><control type=\"group\" id=\""s +
                            std::to_string(id) + "\"/></itemlayout>"));
      auto layout = std::make_unique<CGUIListItemLayout>();
      layout->SetParentControl(&ancestor);
      layout->LoadLayout(xml.RootElement(), 0, focused, 100, 100);
      auto* group = dynamic_cast<CGUIControlGroup*>(ancestor.GetControl(id));
      ASSERT_NE(group, nullptr);
      group->AddControl(new CDepthWitness(tag, visits));
      if (focused)
        container.Item(index)->SetFocusedLayout(std::move(layout));
      else
        container.Item(index)->SetLayout(std::move(layout));
    }
  }

  container.AssignDepth();
  EXPECT_EQ(visits, (std::vector<int>{11, 10, 401, 400, 1, 0}));
  visits.clear();
  container.AssignDepth();
  EXPECT_EQ(visits, (std::vector<int>{11, 10, 401, 400, 1, 0}));
}

TEST_F(TestGUIListItemLayout, ResetReleasesRetainedItemLayouts)
{
  auto item = std::make_shared<CFileItem>();
  auto ancestor = std::make_unique<CTestGroup>();
  auto* container = new CTestContainer;
  LoadLayouts(*container);
  ancestor->AddControl(container);
  const auto initialLookup = ancestor->GetLookup();
  container->AddItem(item);
  ASSERT_NE(item->GetLayout(), nullptr);
  ASSERT_NE(item->GetFocusedLayout(), nullptr);
  CGUIControl* control = container;
  EXPECT_EQ(dynamic_cast<CGUIControlLookup*>(control), nullptr);
  EXPECT_EQ(ancestor->GetLookup(), initialLookup);

  container->Reset();

  EXPECT_EQ(item->GetLayout(), nullptr);
  EXPECT_EQ(item->GetFocusedLayout(), nullptr);
  EXPECT_EQ(ancestor->GetLookup(), initialLookup);
  ancestor.reset();
  item.reset();
}

TEST_F(TestGUIListItemLayout, LiveFreeMemoryPreservesContainerAncestorLookup)
{
  for (bool immediately : {false, true})
  {
    SCOPED_TRACE(immediately);
    CTestGroup ancestor;
    auto* container = new CTestContainer;
    LoadLayouts(*container);
    ancestor.AddControl(container);
    const auto initialLookup = ancestor.GetLookup();
    auto item = std::make_shared<CGUIListItem>();
    container->AddItem(item);
    EXPECT_EQ(ancestor.GetLookup(), initialLookup);

    item->FreeMemory(immediately);

    EXPECT_EQ(ancestor.GetLookup(), initialLookup);
    EXPECT_EQ(item->GetLayout(), nullptr);
    EXPECT_EQ(item->GetFocusedLayout(), nullptr);
  }
}

TEST_F(TestGUIListItemLayout, LiveFreeMemoryUnregistersDescendantsFromLookupParents)
{
  for (bool immediately : {false, true})
  {
    SCOPED_TRACE(immediately);
    CTestGroup ancestor;
    auto* parent = new CTestGroup;
    ancestor.AddControl(parent);
    CXBMCTinyXML xml;
    ASSERT_TRUE(xml.Parse(R"(<itemlayout width="100" height="20">
      <control type="group" id="10"/>
    </itemlayout>)"s));
    const auto createLayout = [&]
    {
      auto layout = std::make_unique<CGUIListItemLayout>();
      layout->SetParentControl(parent);
      layout->LoadLayout(xml.RootElement(), 0, false, 100, 100);
      return layout;
    };
    CGUIListItem retained;
    retained.SetLayout(createLayout());
    const auto retainedParentLookup = parent->GetLookup();
    const auto retainedAncestorLookup = ancestor.GetLookup();
    ASSERT_EQ(retainedParentLookup.count(10), 1);
    ASSERT_EQ(retainedAncestorLookup.count(10), 1);
    CGUIListItem item;
    item.SetLayout(createLayout());
    item.SetFocusedLayout(createLayout());
    ASSERT_EQ(parent->GetLookup().count(10), 3);
    ASSERT_EQ(ancestor.GetLookup().count(10), 3);

    item.FreeMemory(immediately);

    EXPECT_EQ(item.GetLayout(), nullptr);
    EXPECT_EQ(item.GetFocusedLayout(), nullptr);
    EXPECT_EQ(parent->GetLookup(), retainedParentLookup);
    EXPECT_EQ(ancestor.GetLookup(), retainedAncestorLookup);
    retained.FreeMemory(immediately);
    EXPECT_TRUE(parent->GetLookup().empty());
    EXPECT_TRUE(ancestor.GetLookup().empty());
  }
}

TEST_F(TestGUIListItemLayout, ContainerCopyDoesNotRegisterWithSourceAncestor)
{
  CTestGroup sourceAncestor;
  auto* source = new CTestContainer;
  LoadLayouts(*source);
  sourceAncestor.AddControl(source);
  source->AddItem(std::make_shared<CGUIListItem>());
  const auto sourceLookup = sourceAncestor.GetLookup();
  auto copy = std::make_unique<CTestContainer>(*source);
  EXPECT_EQ(sourceAncestor.GetLookup(), sourceLookup);
  CTestGroup destinationAncestor;
  auto* destination = copy.get();
  destinationAncestor.AddControl(copy.release());
  const auto destinationLookup = destinationAncestor.GetLookup();
  auto item = std::make_shared<CGUIListItem>();
  destination->AddItem(item);
  ASSERT_NE(item->GetLayout(), nullptr);
  ASSERT_NE(item->GetFocusedLayout(), nullptr);
  EXPECT_EQ(destinationAncestor.GetLookup(), destinationLookup);
  EXPECT_EQ(sourceAncestor.GetLookup(), sourceLookup);

  item->FreeMemory();

  EXPECT_EQ(destinationAncestor.GetLookup(), destinationLookup);
  EXPECT_EQ(sourceAncestor.GetLookup(), sourceLookup);
  destinationAncestor.ClearAll();
  EXPECT_TRUE(destinationAncestor.GetLookup().empty());
  EXPECT_EQ(item->GetLayout(), nullptr);
  EXPECT_EQ(item->GetFocusedLayout(), nullptr);
  EXPECT_EQ(sourceAncestor.GetLookup(), sourceLookup);
}
