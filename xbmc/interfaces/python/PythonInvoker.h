/*
 *  Copyright (C) 2013-2018 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "interfaces/generic/ILanguageInvoker.h"
#include "interfaces/legacy/Addon.h"
#include "interfaces/python/LanguageHook.h"
#include "threads/CriticalSection.h"
#include "threads/Event.h"

#include <atomic>
#include <condition_variable>
#include <cstddef>
#include <functional>
#include <mutex>

#include <map>
#include <string>
#include <vector>

typedef struct _object PyObject;

class CPythonInvoker : public ILanguageInvoker
{
public:
  explicit CPythonInvoker(ILanguageInvocationHandler* invocationHandler);
  ~CPythonInvoker() override;

  bool Execute(const std::string& script,
               const std::vector<std::string>& arguments = std::vector<std::string>()) override;

  bool IsStopping() const override { return m_stop || ILanguageInvoker::IsStopping(); }

protected:
  // implementation of ILanguageInvoker
  bool execute(const std::string& script, const std::vector<std::string>& arguments) override;
  virtual void executeScript(FILE* fp, const std::string& script, PyObject* moduleDict);
  bool stop(bool abort) override;
  void requestStop() override;
  void onExecutionDone() override;
  void onExecutionFailed() override;

  // custom virtual methods
  virtual const char* getInitializationScript() const = 0;
  virtual void onInitialization();
  // actually a PyObject* but don't wanna draw Python.h include into the header
  virtual void onPythonModuleInitialization(void* moduleDict);
  virtual void onDeinitialization();

  virtual void onSuccess() {}
  virtual void onAbort() {}
  virtual void onError(const std::string& exceptionType = "",
                       const std::string& exceptionValue = "",
                       const std::string& exceptionTraceback = "");

  std::string m_sourceFile;
  CCriticalSection m_critical;

private:
  friend class CTestPythonInvokerAccess;

  // The caller owns m_critical. Successful admission releases
  // the supplied lock before acquiring the GIL. A rejected
  // operation leaves the lock owned by the caller.
  bool RunStopAction(
      std::unique_lock<CCriticalSection>& lock,
      bool notification,
      const std::function<void(PyThreadState*)>& action);

  bool NotifyStop(std::unique_lock<CCriticalSection>& lock,
                  const std::string& sourceFile);

  // Must be called without the GIL. Waiting releases m_critical.
  void CloseStopAdmission(std::unique_lock<CCriticalSection>& lock);

  // Join the threading.Thread objects behind the script's sub-thread states, so the wait below
  // ends with each thread's own completion. Must be called with the GIL held; join() releases
  // it while it waits.
  void JoinScriptThreads();
  void getAddonModuleDeps(const ADDON::AddonPtr& addon, std::set<std::string>& paths);
  bool execute(const std::string& script, std::vector<std::wstring>& arguments);
  FILE* PyFile_AsFileWithMode(PyObject* py_file, const char* mode);

  PyThreadState* m_threadState;
  PyThreadState* m_mainThreadState{nullptr};
  std::atomic<bool> m_stop{false};

  bool m_stopAdmissionClosed{false};
  std::size_t m_stopThreadStates{0};
  std::condition_variable_any m_stopThreadStatesChanged;

  // Identity tracking is independent of the lifetime wait.
  std::mutex m_stopStateIdentityMutex;
  std::vector<PyThreadState*> m_stopStateIdentities;

  bool IsStopThreadState(PyThreadState* state);

  // Final interpreter completion is persistent, including for
  // concurrent stop observers.
  CEvent m_stoppedEvent{true};

  XBMCAddon::AddonClass::Ref<XBMCAddon::Python::PythonLanguageHook> m_languageHook;

  static CCriticalSection s_critical;

private:
  struct PyObjectDeleter
  {
    void operator()(PyObject* p) const;
  };

public:
  typedef std::unique_ptr<PyObject, PyObjectDeleter> PyObjectPtr;
};
