/*
 *  Copyright (C) 2005-2018 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "InfoLoader.h"

#include "ServiceBroker.h"
#include "jobs/JobManager.h"
#include "resources/LocalizeStrings.h"
#include "resources/ResourcesComponent.h"

CInfoLoader::CInfoLoader(unsigned int timeToRefresh) : m_timeToRefresh(timeToRefresh)
{
}

CInfoLoader::~CInfoLoader() = default;

void CInfoLoader::OnJobComplete(unsigned int jobID, bool success, CJob *job)
{
  m_refreshTime.store(Clock::now() + m_timeToRefresh);
  m_busy.store(false);
}

void CInfoLoader::OnJobAbort(unsigned int jobID, CJob* job)
{
  m_refreshTime.store(Clock::now());
  m_busy.store(false);
  OnRefreshRequested();
}

bool CInfoLoader::RefreshIfNeeded()
{
  if (Clock::now() < m_refreshTime.load())
    return false;

  bool idle = false;
  if (!m_busy.compare_exchange_strong(idle, true))
    return false;

  // Completion may have advanced the deadline between our first observation
  // and admission. Do not submit a second refresh in that case.
  if (Clock::now() < m_refreshTime.load())
  {
    m_busy.store(false);
    return false;
  }

  const auto jobs = CServiceBroker::GetJobManager();
  if (!jobs || jobs->AddJob(GetJob(), this) == 0)
  {
    m_busy.store(false);
    return false;
  }
  return true;
}

std::string CInfoLoader::GetInfo(int info)
{
  RefreshIfNeeded();

  if (m_busy.load() && Clock::now() > m_refreshTime.load() + std::chrono::seconds(1))
  {
    return BusyInfo(info);
  }
  return TranslateInfo(info);
}

std::string CInfoLoader::BusyInfo(int info) const
{
  return CServiceBroker::GetResourcesComponent().GetLocalizeStrings().Get(503);
}

std::string CInfoLoader::TranslateInfo(int info) const
{
  return "";
}

std::optional<std::chrono::steady_clock::time_point> CInfoLoader::GetIdleRefreshDeadline() const
{
  if (m_busy.load())
    return std::nullopt;
  const auto deadline = m_refreshTime.load();
  if (deadline <= Clock::now())
    return std::nullopt;
  return deadline;
}

void CInfoLoader::Refresh()
{
  m_refreshTime.store(Clock::now());
  OnRefreshRequested();
}

