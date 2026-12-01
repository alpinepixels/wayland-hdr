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
  // A cached read is still an information dependency, even when no provider
  // is invoked. Unknown skin expressions retain the bounded refresh contract.
  if (m_expression != "true" && m_expression != "false")
  {
    using KODI::GUILIB::GUIProcessingObservationScope;
    GUIProcessingObservationScope::ObserveUnnotifiedInformation();
    if (GUIProcessingObservationScope::IsInformationCandidate() && KODI::UTILS::CAUSAL::Enabled())
      KODI::UTILS::CAUSAL::RecordGuiInformationExpression(contextWindow, m_expression);
  }
  if (item && m_listItemDependent)
    Update(contextWindow, item);
  else
  {
    const auto generation = m_parentRefreshCounter.ObserveRead();
    if (m_refreshCounter != generation || m_refreshCounter == 0)
    {
      Update(contextWindow, nullptr);
      // A reset during evaluation must invalidate this result, not be
      // acknowledged by assigning the newer generation after Update.
      m_refreshCounter = generation;
    }
  }
  return m_value;
}
} // namespace INFO
