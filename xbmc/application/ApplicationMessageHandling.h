/*
 *  Copyright (C) 2005-2018 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "application/AppInboundProtocol.h"
#include "cores/IPlayerCallback.h"

#include <chrono>
#include <memory>
#include <optional>
#include <utility>

class CApplication;
class CGUIMessage;
class CGUIListItem;

// Application-owner state only. The existing busy dialog retains its own lease;
// this object schedules a single presentation deadline, not a readiness poll.
class CPlaybackStartupIndicator
{
public:
  using Clock = std::chrono::steady_clock;
  using Token = std::shared_ptr<CGUIListItem>;

  [[nodiscard]] std::optional<Clock::time_point> Deadline() const { return m_deadline; }
  [[nodiscard]] bool HasRequest() const { return static_cast<bool>(m_request); }

  template<typename End>
  void Arm(const PlaybackRequestIdentity& request, Clock::time_point now, End&& end)
  {
    if (!request || request == m_request ||
        request->GetStartupCompletion() != CPlaybackRequestIdentity::StartupCompletion::PENDING)
      return;
    auto old = std::exchange(m_token, {});
    m_request = request;
    m_deadline = now + std::chrono::milliseconds(100);
    // Publish the new state before entering the potentially reentrant dialog code.
    if (old)
      end(old);
  }

  template<typename End>
  void Retire(End&& end)
  {
    auto token = std::exchange(m_token, {});
    m_request.reset();
    m_deadline.reset();
    if (token)
      end(token);
  }

  template<typename Current, typename MakeToken, typename Begin, typename End>
  void Service(Clock::time_point now, Current&& current, MakeToken&& makeToken,
               Begin&& begin, End&& end)
  {
    const auto request = m_request;
    if (!request)
      return;
    const auto pending = [&]
    {
      return current(request) && request->GetStartupCompletion() ==
                                     CPlaybackRequestIdentity::StartupCompletion::PENDING;
    };
    if (!pending())
    {
      Retire(end);
      return;
    }
    if (!m_deadline || now < *m_deadline)
      return;

    // Consume the one-shot deadline before any reentrant GUI work. A cancelled
    // or unavailable dialog is not retried and never cancels the media itself.
    m_deadline.reset();
    const auto token = makeToken();
    m_token = token;
    const bool opened = begin(token);
    if (m_request != request || m_token != token)
    {
      // A nested recipient may have retired us during Begin. End is token scoped.
      if (opened)
        end(token);
      return;
    }
    if (!opened)
      m_token.reset();
    if (!pending())
      Retire(end);
  }

private:
  PlaybackRequestIdentity m_request;
  std::optional<Clock::time_point> m_deadline;
  Token m_token;
};
namespace KODI::MESSAGING
{
class ThreadMessage;
}

class CApplicationMessageHandling : public CAppInboundProtocol
{
public:
  explicit CApplicationMessageHandling(CApplication& app);

  void OnApplicationMessage(KODI::MESSAGING::ThreadMessage* pMsg);
  bool OnMessage(const CGUIMessage& message);
  [[nodiscard]] std::optional<CPlaybackStartupIndicator::Clock::time_point>
  PlaybackStartupDeadline() const { return m_playbackStartupIndicator.Deadline(); }
  void ServicePlaybackStartupIndicator();
  void RetirePlaybackStartupIndicator();

private:
  CApplication& m_app;
  CPlaybackStartupIndicator m_playbackStartupIndicator;
};
