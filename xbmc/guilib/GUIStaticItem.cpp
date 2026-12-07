/*
 *  Copyright (C) 2005-2018 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "GUIStaticItem.h"

#include "GUIControlFactory.h"
#include "GUIInfoManager.h"
#include "ServiceBroker.h"
#include "application/AppInboundProtocol.h"
#include "guilib/GUIComponent.h"
#include "messaging/ApplicationMessenger.h"
#include "utils/StringUtils.h"
#include "utils/Variant.h"
#include "utils/XMLUtils.h"

#include <algorithm>

using namespace KODI::GUILIB;

CGUIStaticItem::CGUIStaticItem(const TiXmlElement *item, int parentID) : CFileItem()
{
  m_visState = false;

  assert(item);

  GUIINFO::CGUIInfoLabel label, label2, thumb, icon;
  CGUIControlFactory::GetInfoLabel(item, "label", label, parentID);
  CGUIControlFactory::GetInfoLabel(item, "label2", label2, parentID);
  CGUIControlFactory::GetInfoLabel(item, "thumb", thumb, parentID);
  CGUIControlFactory::GetInfoLabel(item, "icon", icon, parentID);
  const char *id = item->Attribute("id");
  std::string condition;
  CGUIControlFactory::GetConditionalVisibility(item, condition);
  SetVisibleCondition(condition, parentID);
  CGUIControlFactory::GetActions(item, "onclick", m_clickActions);
  SetLabel(label.GetLabel(parentID));
  SetLabel2(label2.GetLabel(parentID));
  SetArt("thumb", thumb.GetLabel(parentID, true));
  SetArt("icon", icon.GetLabel(parentID, true));
  if (!label.IsConstant())
    m_info.emplace_back(label, "label");
  if (!label2.IsConstant())
    m_info.emplace_back(label2, "label2");
  if (!thumb.IsConstant())
    m_info.emplace_back(thumb, "thumb");
  if (!icon.IsConstant())
    m_info.emplace_back(icon, "icon");
  SetProgramCount(id ? std::atoi(id) : 0);
  // add any properties
  const TiXmlElement *property = item->FirstChildElement("property");
  while (property)
  {
    std::string name = XMLUtils::GetAttribute(property, "name");
    GUIINFO::CGUIInfoLabel prop;
    if (!name.empty() && CGUIControlFactory::GetInfoLabelFromElement(property, prop, parentID))
    {
      SetProperty(name, prop.GetLabel(parentID, true).c_str());
      if (!prop.IsConstant())
        m_info.emplace_back(prop, name);
      else
        m_constantXmlProperties.emplace_back(name, GetProperty(name));
    }
    property = property->NextSiblingElement("property");
  }
}

CGUIStaticItem::CGUIStaticItem(const CFileItem &item)
: CFileItem(item)
{
  m_visState = false;
}

CGUIStaticItem::CGUIStaticItem(const CGUIStaticItem& other)
  : CFileItem(other),
    m_info(other.m_info),
    m_constantXmlProperties(other.m_constantXmlProperties),
    m_visCondition(other.m_visCondition),
    m_visState(other.m_visState),
    m_clickActions(other.m_clickActions)
{
}

void CGUIStaticItem::OnMetadataChanged()
{
  // Directory rows publish only a worker-safe work notification. The weak
  // lease has no pointer to a provider, window or container. Retired rows
  // cannot keep their former owner alive.
  if (const auto lease = m_directoryMetadataLease.owner.load().lock();
      lease && lease->load())
  {
    if (auto port = CServiceBroker::GetAppPort())
      port->NotifyWorkAvailable(ApplicationWakeReason::GUI_STATE);
  }
  // The XML provider binds this lease before exposing its rows. A worker may
  // only publish generic work, never retain or invoke the owner callback.
  // A retirement race can cause a redundant wake, not access to retired GUI.
  if (m_metadataWake.callback.expired())
    return;
  const auto messenger = CServiceBroker::GetAppMessenger();
  if (!messenger || !messenger->IsProcessThread())
  {
    if (auto port = CServiceBroker::GetAppPort())
      port->NotifyWorkAvailable(ApplicationWakeReason::GUI_STATE);
    return;
  }
  if (const auto wake = m_metadataWake.callback.lock())
    (*wake)();
}

bool CGUIStaticItem::HasConstantXmlProperty(const std::string& name) const
{
  const auto matches = [&](const std::string& key) { return StringUtils::EqualsNoCase(key, name); };
  const auto property = std::ranges::find_if(
      m_constantXmlProperties, [&](const auto& entry) { return matches(entry.first); });
  return std::ranges::count_if(m_constantXmlProperties,
                               [&](const auto& entry) { return matches(entry.first); }) == 1 &&
         property != m_constantXmlProperties.end() && HasProperty(name) &&
         GetProperty(name) == property->second &&
         std::ranges::none_of(m_info, [&](const auto& entry) { return matches(entry.second); });
}

bool CGUIStaticItem::UpdateProperties(int contextWindow)
{
  bool changed = false;
  for (const auto& i : m_info)
  {
    const GUIINFO::CGUIInfoLabel& info = i.first;
    const std::string& name = i.second;
    bool preferTexture = StringUtils::CompareNoCase("label", name, 5) != 0;
    const std::string& value(info.GetLabel(contextWindow, preferTexture));
    if (StringUtils::EqualsNoCase(name, "label"))
    {
      changed |= GetLabel() != value;
      SetLabel(value);
    }
    else if (StringUtils::EqualsNoCase(name, "label2"))
    {
      changed |= GetLabel2() != value;
      SetLabel2(value);
    }
    else if (StringUtils::EqualsNoCase(name, "thumb") ||
             StringUtils::EqualsNoCase(name, "icon"))
    {
      const std::string key = StringUtils::EqualsNoCase(name, "thumb") ? "thumb" : "icon";
      const auto& art = GetArt();
      const auto existing = art.find(key);
      changed |= existing == art.end() || existing->second != value;
      SetArt(key, value);
    }
    else
    {
      const CVariant property(value.c_str());
      changed |= !HasProperty(name) || GetProperty(name) != property;
      SetProperty(name, property);
    }
  }
  return changed;
}

bool CGUIStaticItem::UpdateVisibility(int contextWindow)
{
  if (!m_visCondition)
    return false;
  bool state = m_visCondition->Get(contextWindow);
  if (state != m_visState)
  {
    m_visState = state;
    return true;
  }
  return false;
}

bool CGUIStaticItem::IsVisible() const
{
  if (m_visCondition)
    return m_visState;
  return true;
}

void CGUIStaticItem::SetVisibleCondition(const std::string &condition, int context)
{
  m_visCondition = CServiceBroker::GetGUI()->GetInfoManager().Register(condition, context);
  m_visState = false;
}
