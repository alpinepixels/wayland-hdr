/*
 *  Copyright (C) 2013-2018 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "InfoBool.h"

#include "guilib/GUIProcessingObservation.h"
#include "utils/FlightOwnerCausality.h"
#include "utils/StringUtils.h"

namespace INFO
{
InfoBool::InfoBool(const std::string& expression, int context, InfoCacheEpoch& refreshCounter)
  : m_context(context), m_expression(expression), m_parentRefreshCounter(refreshCounter)
{
  StringUtils::ToLower(m_expression);
}

bool InfoBool::Get(int contextWindow, const CGUIListItem* item)
{
  using KODI::GUILIB::GUIProcessingObservationScope;
  const bool candidate = GUIProcessingObservationScope::IsInformationCandidate();
  const int dependencyContext = m_context == 0 ? contextWindow : m_context;
  const auto update = [&](const CGUIListItem* updateItem)
  {
    m_informationDependency = {};
    if (!candidate)
    {
      Update(contextWindow, updateItem);
      return;
    }
    // A compound expression can be decided by an independent, qualified
    // operand even when another operand refers to a list item. Individual
    // list-item leaves still cannot certify their own mutable information.
    GUIProcessingObservationScope::InformationReadScope read(CanObserveInformationDependencies());
    Update(contextWindow, updateItem);
    m_informationDependency = read.GetDependency();
    m_dependencyContext = dependencyContext;
  };
  if (item && m_listItemDependent)
  {
    update(item);
    // The explicit-item value and its dependency witness must never be reused
    // as a cached implicit-context value in the same refresh generation.
    m_refreshCounter = 0;
  }
  else
  {
    const auto generation = m_parentRefreshCounter.ObserveRead();
    if (m_refreshCounter != generation || m_refreshCounter == 0)
    {
      update(nullptr);
      // A reset during evaluation must invalidate this result, not be
      // acknowledged by assigning the newer generation after Update.
      m_refreshCounter = generation;
    }
  }
  if (candidate)
  {
    // A cached value evaluated outside this contract or in another context
    // cannot authorize sleep. A past deadline forces a fresh traversal.
    const auto dependency = m_dependencyContext == dependencyContext
                                ? m_informationDependency
                                : KODI::GUILIB::GUIInformationDependency{};
    GUIProcessingObservationScope::ReplayInformationDependency(dependency);
    if (!dependency.complete && KODI::UTILS::CAUSAL::Enabled())
      KODI::UTILS::CAUSAL::RecordGuiInformationExpression(contextWindow, m_expression);
  }
  return m_value;
}
std::optional<bool> InfoBool::TryGetWithoutItem(int contextWindow)
{
  if (KODI::GUILIB::GUIProcessingObservationScope::IsCollecting() || m_listItemDependent)
    return std::nullopt;
  const auto generation = m_parentRefreshCounter.ObserveRead();
  if (m_refreshCounter != generation || m_refreshCounter == 0)
  {
    const auto value = TryUpdate(contextWindow);
    if (!value)
      return std::nullopt;
    m_informationDependency = {};
    m_value = *value;
    m_refreshCounter = generation;
  }
  return m_value;
}
} // namespace INFO
