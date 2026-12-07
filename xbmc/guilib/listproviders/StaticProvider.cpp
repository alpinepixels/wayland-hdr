/*
 *  Copyright (C) 2013-2018 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "StaticProvider.h"

#include "utils/StringUtils.h"
#include "guilib/GUIProcessingObservation.h"
#include "utils/XMLUtils.h"

#include <algorithm>
#include <typeinfo>

CStaticListProvider::CStaticListProvider(const TiXmlElement* element, int parentID)
  : IListProvider(parentID), m_xmlOwned(true)
{
  assert(element);

  const TiXmlElement* item = element->FirstChildElement("item");
  while (item)
  {
    if (item->FirstChild())
    {
      m_items.emplace_back(std::make_shared<CGUIStaticItem>(item, parentID));
      m_observedMetadataRevisions.push_back(m_items.back()->GetMetadataRevision());
    }

    item = item->NextSiblingElement("item");
  }

  if (XMLUtils::GetInt(element, "default", m_defaultItem))
  {
    const char* always = element->FirstChildElement("default")->Attribute("always");
    if (always && StringUtils::CompareNoCase(always, "true", 4) == 0)
      m_defaultAlways = true;
  }
}

CStaticListProvider::CStaticListProvider(const std::vector<CGUIStaticItemPtr>& items)
  : IListProvider(0),
    m_items(items)
{
}

CStaticListProvider::CStaticListProvider(const CStaticListProvider& other)
  : IListProvider(other),
    m_xmlOwned(other.m_xmlOwned),
    m_defaultItem(other.m_defaultItem),
    m_defaultAlways(other.m_defaultAlways),
    m_nextPropertyRefresh(other.m_nextPropertyRefresh)
{
  for (const auto& item : other.m_items)
  {
    const std::shared_ptr<CGUIListItem> control(item->Clone());
    if (!control)
      continue;

    auto newItem{std::dynamic_pointer_cast<CGUIStaticItem>(control)};
    if (!newItem)
      continue;

    m_items.emplace_back(std::move(newItem));
    if (m_xmlOwned)
      m_observedMetadataRevisions.push_back(m_items.back()->GetMetadataRevision());
  }
}

CStaticListProvider::~CStaticListProvider() = default;

std::unique_ptr<IListProvider> CStaticListProvider::Clone()
{
  return std::make_unique<CStaticListProvider>(*this);
}

bool CStaticListProvider::Update(bool forceRefresh)
{
  return UpdateAt(forceRefresh, Clock::now());
}

void CStaticListProvider::BindMetadataWake(std::function<void()> wake)
{
  if (!m_xmlOwned || typeid(*this) != typeid(CStaticListProvider) || m_metadataWake)
    return;
  m_metadataWake = std::make_shared<const std::function<void()>>(
      [this, wake = std::move(wake)]()
      {
        // UpdateAt already publishes through the container after traversal.
        if (!m_updatingMetadata)
          wake();
      });
  for (const auto& item : m_items)
    item->m_metadataWake.callback = m_metadataWake;
}

bool CStaticListProvider::UpdateAt(bool forceRefresh, Clock::time_point now)
{
  struct UpdateGuard
  {
    bool& updating;
    const bool previous;
    ~UpdateGuard() { updating = previous; }
  } guard{m_updatingMetadata, std::exchange(m_updatingMetadata, true)};
  bool changed = forceRefresh;
  m_itemPropertiesChanged = false;
  bool updatedProperties{false};

  const bool hasDynamicProperties = std::ranges::any_of(
      m_items, [](const auto& item) { return item->HasDynamicProperties(); });
  constexpr auto interval = std::chrono::seconds(1);
  if (!hasDynamicProperties)
    m_nextPropertyRefresh.reset();
  else if (!m_nextPropertyRefresh)
    m_nextPropertyRefresh = now + interval;
  else if (now >= *m_nextPropertyRefresh)
  {
    m_nextPropertyRefresh = now + interval;
    for (const auto& i : m_items)
      m_itemPropertiesChanged |= i->UpdateProperties(GetParentId());
    updatedProperties = true;
  }

  bool visibilityChanged{false};
  size_t itemIndex = 0;
  for (const auto& i : m_items)
  {
    if (i->UpdateVisibility(GetParentId()))
    {
      visibilityChanged = true;
      if (!updatedProperties)
        m_itemPropertiesChanged |= i->UpdateProperties(GetParentId());
    }
    // Detect direct mutations during the existing owner traversal, without
    // resetting selection, adding a traversal, or introducing another clock.
    if (m_xmlOwned)
    {
      auto& observed = m_observedMetadataRevisions[itemIndex];
      const auto revision = i->GetMetadataRevision();
      m_itemPropertiesChanged |= observed != revision;
      observed = revision;
    }
    ++itemIndex;
  }

  if (visibilityChanged && hasDynamicProperties)
    m_nextPropertyRefresh = now + interval;

  if (m_nextPropertyRefresh)
    KODI::GUILIB::GUIProcessingObservationScope::ObserveDeadline(*m_nextPropertyRefresh);

  changed |= visibilityChanged;
  return changed;
}

std::optional<bool> CStaticListProvider::TryIsUpdating() const
{
  if (typeid(*this) != typeid(CStaticListProvider))
    return std::nullopt;
  return false;
}

bool CStaticListProvider::OwnsPublishedRowMetadata(const CGUIListItem& item) const
{
  return m_xmlOwned && typeid(*this) == typeid(CStaticListProvider) && m_metadataWake &&
         std::ranges::any_of(m_items, [&](const auto& owned)
         { return owned.get() == &item && owned->m_metadataWake.callback.lock() == m_metadataWake; });
}

bool CStaticListProvider::OwnsConstantXmlProperty(const CGUIListItem& item,
                                                const std::string& name) const
{
  // Python supplies shared item objects. Only XML-constructed provider content
  // (and its owned clones) has the audited static definition lifetime.
  return m_xmlOwned && typeid(*this) == typeid(CStaticListProvider) &&
         std::ranges::any_of(m_items, [&](const auto& owned)
         { return owned.get() == &item && owned->HasConstantXmlProperty(name); });
}

void CStaticListProvider::Fetch(std::vector<std::shared_ptr<CGUIListItem>>& items)
{
  items.clear();
  for (const auto& i : m_items)
  {
    if (i->IsVisible())
      items.push_back(i);
  }
}

void CStaticListProvider::SetDefaultItem(int item, bool always)
{
  m_defaultItem = item;
  m_defaultAlways = always;
}

int CStaticListProvider::GetDefaultItem() const
{
  if (m_defaultItem >= 0)
  {
    unsigned int offset = 0;
    for (const auto& i : m_items)
    {
      if (!i->IsVisible())
        continue;

      if (i->GetProgramCount() == m_defaultItem)
        return offset;

      offset++;
    }
  }
  return -1;
}

bool CStaticListProvider::AlwaysFocusDefaultItem() const
{
  return m_defaultAlways;
}

bool CStaticListProvider::OnClick(const std::shared_ptr<CGUIListItem>& item)
{
  const auto* staticItem{static_cast<CGUIStaticItem*>(item.get())};
  return staticItem->GetClickActions().ExecuteActions(0, GetParentId());
}
