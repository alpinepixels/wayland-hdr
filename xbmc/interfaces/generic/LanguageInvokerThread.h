/*
 *  Copyright (C) 2013-2018 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "interfaces/generic/ILanguageInvoker.h"
#include "threads/Thread.h"

#include <string>
#include <vector>

class CScriptInvocationManager;

class CLanguageInvokerThread : public ILanguageInvoker, protected CThread
{
public:
  CLanguageInvokerThread(std::shared_ptr<ILanguageInvoker> invoker,
                         CScriptInvocationManager* invocationManager,
                         bool reuseable);
  ~CLanguageInvokerThread() override;

  virtual InvokerState GetState() const;

  const std::string& GetScript() const { return m_script; }
  std::shared_ptr<ILanguageInvoker> GetInvoker() const { return m_invoker; }
  enum class ReuseDecision : unsigned int
  {
    Eligible, Stopping, Disabled, MissingInvoker, InvokerIneligible, DifferentScript
  };
  bool Reuseable(const std::string& script, ReuseDecision* reason = nullptr) const
  {
    const auto decision = m_bStop ? ReuseDecision::Stopping :
                          !m_reusable ? ReuseDecision::Disabled :
                          !m_invoker ? ReuseDecision::MissingInvoker :
                          !m_invoker->IsReusable() ? ReuseDecision::InvokerIneligible :
                          m_script != script ? ReuseDecision::DifferentScript :
                          ReuseDecision::Eligible;
    if (reason)
      *reason = decision;
    return decision == ReuseDecision::Eligible;
  };
  virtual void Release();

protected:
  bool execute(const std::string &script, const std::vector<std::string> &arguments) override;
  bool stop(bool wait) override;
  void requestStop() override;

  void OnStartup() override;
  void Process() override;
  void OnExit() override;
  void OnException() override;

private:
  std::shared_ptr<ILanguageInvoker> m_invoker;
  CScriptInvocationManager *m_invocationManager;
  std::string m_script;
  std::vector<std::string> m_args;

  std::mutex m_mutex;
  std::condition_variable m_condition;
  bool m_restart = false;
  bool m_reusable = false;
};
