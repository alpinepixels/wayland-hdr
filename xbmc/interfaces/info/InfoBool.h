/*
 *  Copyright (C) 2005-2018 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "guilib/GUIProcessingObservation.h"

#include <atomic>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>

class CGUIListItem;
class CGUIInfoManager;

namespace INFO
{
// Consecutive invalidations with no intervening cache read are equivalent.
// The low bit records reads of the current generation. Update both together
// so a reader racing Reset cannot publish an untracked current generation.
class InfoCacheEpoch
{
public:
  uint64_t ObserveRead() noexcept
  {
    auto state = m_state.load();
    if ((state & 1) == 0)
      state = m_state.fetch_or(1);
    return state >> 1;
  }

  void Reset() noexcept
  {
    auto state = m_state.load();
    // Generation zero retains the historical uncached initial state.
    while (state == 0 || (state & 1) != 0)
    {
      if (m_state.compare_exchange_weak(state, (state | 1) + 1))
        return;
    }
  }

private:
  std::atomic<uint64_t> m_state{0};
};

/*!
 \ingroup info
 \brief Base class, wrapping boolean conditions and expressions
 */
class InfoBool
{
public:
  InfoBool(const std::string &expression, int context, InfoCacheEpoch& refreshCounter);
  virtual ~InfoBool() = default;

  virtual void Initialize(CGUIInfoManager* infoMgr) { m_infoMgr = infoMgr; }

  /*! \brief Get the value of this info bool
   This is called to update (if dirty) and fetch the value of the info bool
   \param contextWindow the context (window id) where this condition is being evaluated
   \param item the item used to evaluate the bool
   */
  bool Get(int contextWindow, const CGUIListItem* item = nullptr);

  bool operator==(const InfoBool &right) const
  {
    return (m_context == right.m_context &&
            m_expression == right.m_expression);
  }

  bool operator<(const InfoBool &right) const
  {
    if (m_context < right.m_context)
      return true;
    else if (m_context == right.m_context)
      return m_expression < right.m_expression;
    else
      return false;
  }

  /*! \brief Update the value of this info bool
   This is called if and only if the info bool is dirty, allowing it to update it's current value
   */
  virtual void Update(int contextWindow, const CGUIListItem* item) {}

  const std::string &GetExpression() const { return m_expression; }
  bool ListItemDependent() const { return m_listItemDependent; }
protected:
  // Used by a qualified single condition while the manager owns the GUI and
  // information guards. A failed update leaves the cache and witness intact.
  std::optional<bool> TryGetWithoutItem(int contextWindow);
  virtual std::optional<bool> TryUpdate(int contextWindow) { return std::nullopt; }

  // Unknown/custom expression implementations must opt in explicitly.
  virtual bool CanObserveInformationDependencies() const { return false; }

  bool m_value = false; ///< current value
  int m_context;               ///< contextual information to go with the condition
  bool m_listItemDependent = false; ///< do not cache if a listitem pointer is given
  std::string  m_expression;   ///< original expression
  CGUIInfoManager* m_infoMgr{nullptr};

private:
  KODI::GUILIB::GUIInformationDependency m_informationDependency;
  int m_dependencyContext{0};
  uint64_t m_refreshCounter{0};
  InfoCacheEpoch& m_parentRefreshCounter;
};

typedef std::shared_ptr<InfoBool> InfoPtr;
};
