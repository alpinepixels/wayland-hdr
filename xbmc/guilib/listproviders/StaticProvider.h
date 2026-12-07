/*
 *  Copyright (C) 2013-2018 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "IListProvider.h"
#include "guilib/GUIStaticItem.h"

#include <chrono>
#include <vector>

class TiXmlElement;

class CStaticListProvider : public IListProvider
{
public:
  CStaticListProvider(const TiXmlElement* element, int parentID);
  explicit CStaticListProvider(const std::vector<CGUIStaticItemPtr>& items); // for python
  explicit CStaticListProvider(const CStaticListProvider& other);
  ~CStaticListProvider() override;

  // Implementation of IListProvider
  std::unique_ptr<IListProvider> Clone() override;
  bool Update(bool forceRefresh) override;
  bool ItemPropertiesChanged() const override { return m_itemPropertiesChanged; }
  std::optional<bool> TryIsUpdating() const override;
  void Fetch(std::vector<std::shared_ptr<CGUIListItem>>& items) override;
  bool OnClick(const std::shared_ptr<CGUIListItem>& item) override;
  bool OnInfo(const std::shared_ptr<CGUIListItem>& item) override { return false; }
  bool OnContextMenu(const std::shared_ptr<CGUIListItem>& item) override { return false; }
  void SetDefaultItem(int item, bool always) override;
  int GetDefaultItem() const override;
  bool AlwaysFocusDefaultItem() const override;
  // Bind only the exact native XML provider, before Fetch exposes its rows.
  void BindMetadataWake(std::function<void()> wake);
  bool OwnsConstantXmlProperty(const CGUIListItem& item, const std::string& name) const;
  bool OwnsPublishedRowMetadata(const CGUIListItem& item) const;

protected:
  using Clock = std::chrono::steady_clock;
  bool UpdateAt(bool forceRefresh, Clock::time_point now);

private:
  bool m_xmlOwned{false};
  int m_defaultItem{-1};
  bool m_defaultAlways{false};
  std::optional<Clock::time_point> m_nextPropertyRefresh;
  bool m_itemPropertiesChanged{false};
  std::vector<CGUIStaticItemPtr> m_items;
  // Only XML-owned rows participate. Externally supplied shared rows retain
  // their existing conservative observation contract.
  std::vector<uint64_t> m_observedMetadataRevisions;
  bool m_updatingMetadata{false};
  // Declared last so the lease expires before provider members are destroyed.
  std::shared_ptr<const std::function<void()>> m_metadataWake;
};
