/*
 *  Copyright (C) 2013-2018 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

// clang-format off
// python.h should always be included first before any other includes
#include <mutex>
#include <Python.h>
// clang-format on

#include "PythonInvoker.h"
#include "PythonFlightRecorder.h"

namespace PYFlight = KODI::PYTHON::FLIGHT;

#include "ServiceBroker.h"
#include "addons/AddonManager.h"
#include "addons/addoninfo/AddonInfo.h"
#include "addons/addoninfo/AddonType.h"
#include "application/ApplicationProcessTrace.h"
#include "dialogs/GUIDialogKaiToast.h"
#include "filesystem/SpecialProtocol.h"
#include "guilib/GUIComponent.h"
#include "guilib/GUIWindowManager.h"
#include "interfaces/python/PyContext.h"
#include "interfaces/python/PythonToCppException.h"
#include "interfaces/python/pythreadstate.h"
#include "messaging/ApplicationMessenger.h"
#include "resources/LocalizeStrings.h"
#include "resources/ResourcesComponent.h"
#include "threads/SingleLock.h"
#include "threads/SystemClock.h"
#include "utils/CharsetConverter.h"
#include "utils/FileUtils.h"
#include "utils/StringUtils.h"
#include "utils/URIUtils.h"
#include "utils/XTimeUtils.h"
#include "utils/log.h"
#include "windowing/GraphicContext.h"
#include "windowing/WinSystem.h"

// clang-format off
// This breaks fmt because of SEP define, don't include
// before anything that includes logging
#include <osdefs.h>
// clang-format on

#include "XBPython.h"

#include <algorithm>
#include <cassert>
#include <set>
#include <chrono>
#include <iterator>

#ifdef TARGET_WINDOWS
extern "C" FILE* fopen_utf8(const char* _Filename, const char* _Mode);
#else
#define fopen_utf8 fopen
#endif

#define PY_PATH_SEP DELIM

// Time before ill-behaved scripts are terminated
#define PYTHON_SCRIPT_TIMEOUT 5000ms // ms

using namespace XFILE;
using namespace std::chrono_literals;

static const std::string getListOfAddonClassesAsString(
    XBMCAddon::AddonClass::Ref<XBMCAddon::Python::PythonLanguageHook>& languageHook)
{
  std::string message;
  std::unique_lock l(*(languageHook.get()));
  const auto& acs = languageHook->GetRegisteredAddonClasses();
  bool firstTime = true;
  for (const auto& iter : acs)
  {
    if (!firstTime)
      message += ",";
    else
      firstTime = false;
    message += StringUtils::Format("{} (registrations: {})",
                                   iter.first->GetClassname(), iter.second);
  }

  return message;
}

CPythonInvoker::CPythonInvoker(ILanguageInvocationHandler* invocationHandler)
  : ILanguageInvoker(invocationHandler),
    m_threadState(NULL)
{
}

CPythonInvoker::~CPythonInvoker()
{
  // nothing to do for the default invoker used for registration with the
  // CScriptInvocationManager
  if (GetId() < 0)
    return;

  if (GetState() < InvokerStateExecutionDone)
    CLog::Log(LOGDEBUG, "CPythonInvoker({}): waiting for python thread \"{}\" to stop", GetId(),
              (!m_sourceFile.empty() ? m_sourceFile : "unknown script"));
  Stop(true);
  pulseGlobalEvent();

  onExecutionFinalized();
}

bool CPythonInvoker::Execute(
    const std::string& script,
    const std::vector<std::string>& arguments /* = std::vector<std::string>() */)
{
  if (script.empty())
    return false;

  if (!CFileUtils::Exists(script))
  {
    CLog::Log(LOGERROR, "CPythonInvoker({}): python script \"{}\" does not exist", GetId(),
              CSpecialProtocol::TranslatePath(script));
    return false;
  }

  if (!onExecutionInitialized())
    return false;

  return ILanguageInvoker::Execute(script, arguments);
}

bool CPythonInvoker::execute(const std::string& script, const std::vector<std::string>& arguments)
{
  std::vector<std::wstring> w_arguments;
  for (const auto& argument : arguments)
  {
    std::wstring w_argument;
    g_charsetConverter.utf8ToW(argument, w_argument, false);
    w_arguments.push_back(w_argument);
  }
  return execute(script, w_arguments);
}

bool CPythonInvoker::execute(const std::string& script, std::vector<std::wstring>& arguments)
{
  PYFlight::Scope flight(GetId(), PYFlight::Phase::Execute);
  PYFlight::Mark(PYFlight::Event::ExecuteBegin, 0, 0, 0, 0, m_addon ? std::string_view(m_addon->ID()) : std::string_view{});
  // copy the code/script into a local string buffer
  {
    std::unique_lock lock(m_critical);
    m_sourceFile = script;
  }
  std::set<std::string> pythonPath;

  CLog::Log(LOGDEBUG, "CPythonInvoker({}, {}): start processing", GetId(), m_sourceFile);

  // Useful for add-on performance metrics, and the counterpart to the "script
  // termination took {}ms" line in stop(): this covers sub-interpreter creation,
  // sys.path setup and the script body, i.e. what a user perceives as the time
  // taken for an add-on to start.
  const auto startTime = std::chrono::steady_clock::now();

  std::string realFilename(CSpecialProtocol::TranslatePath(m_sourceFile));
  std::string scriptDir = URIUtils::GetDirectory(realFilename);
  URIUtils::RemoveSlashAtEnd(scriptDir);

  // set m_threadState if it's not set.
  PyThreadState* l_threadState = nullptr;
  bool newInterp = false;
  {
    if (!m_threadState)
    {
      PYFlight::Scope creating(PYFlight::Phase::InterpreterCreate);
      PYFlight::Mark(PYFlight::Event::InterpreterBegin);
      m_mainThreadState =
          PyThreadState_New(CServiceBroker::GetXBPython().GetMainThreadState()->interp);

      if (m_mainThreadState == nullptr)
      {
        CLog::LogF(LOGERROR, "({}, {}) PyThreadState_New failed", GetId(), m_sourceFile);
        setState(InvokerStateFailed);
        PYFlight::Mark(PYFlight::Event::ExecuteEnd, 0, 0, 0, static_cast<uint64_t>(InvokerStateFailed));
        return false;
      }

      PYFlight::Mark(PYFlight::Event::ThreadStateNew, PYFlight::Encoded(m_mainThreadState));
      PYFlight::Mark(PYFlight::Event::GilWait, PYFlight::Encoded(m_mainThreadState));
      PyEval_RestoreThread(m_mainThreadState);
      PYFlight::ObserveCurrent();
      PYFlight::Mark(PYFlight::Event::GilAcquired, PYFlight::Encoded(m_mainThreadState));
      l_threadState = Py_NewInterpreter();

      if (!l_threadState)
      {
        // Interpreter creation failed; the calling state is
        // restored by CPython. Do not acquire the GIL again.
        PyThreadState_Swap(m_mainThreadState);
        PyErr_Clear();

        PyThreadState_Clear(m_mainThreadState);
        PYFlight::Mark(PYFlight::Event::ThreadStateDelete, PYFlight::Encoded(m_mainThreadState));
        PyThreadState_DeleteCurrent();
        m_mainThreadState = nullptr;

        setState(InvokerStateFailed);
        PYFlight::Mark(PYFlight::Event::ExecuteEnd, 0, 0, 0, static_cast<uint64_t>(InvokerStateFailed));

        CLog::Log(LOGERROR, "CPythonInvoker({}, {}): FAILED to create interpreter",
                  GetId(), m_sourceFile);
        return false;
      }

      // A successful Py_NewInterpreter leaves its new
      // thread state attached to this execution owner.
      newInterp = true;
      PYFlight::ObserveThreads();
      PYFlight::Mark(PYFlight::Event::InterpreterReady, PYFlight::Encoded(l_threadState));
    }
    else
    {
      l_threadState = m_threadState;
      PYFlight::Mark(PYFlight::Event::Reuse, PYFlight::Encoded(l_threadState));
      PYFlight::Mark(PYFlight::Event::GilWait, PYFlight::Encoded(l_threadState));
      PyEval_RestoreThread(l_threadState);
      PYFlight::ObserveThreads();
      PYFlight::Mark(PYFlight::Event::GilAcquired, PYFlight::Encoded(l_threadState));
    }
  }

  // Every exit from this execution scope releases the GIL.
  // This guard detaches the state; final retirement owns
  // destruction of the interpreter.
  const auto detach = [](PyThreadState* state)
  {
    PYFlight::Mark(PYFlight::Event::GilRelease, PYFlight::Encoded(state));
    PyEval_ReleaseThread(state);
  };

  std::unique_ptr<PyThreadState, decltype(detach)> gil(l_threadState);
  InvokerState stateToSet = InvokerStateFailed;

  try
  {
    if (newInterp)
    {
      {
        std::unique_lock lock(m_critical);
        m_threadState = l_threadState;
      }

      m_languageHook = new XBMCAddon::Python::PythonLanguageHook(l_threadState->interp);
      m_languageHook->RegisterMe();

      PYFlight::Mark(PYFlight::Event::PreambleBegin);
      onInitialization();
      PYFlight::Mark(PYFlight::Event::PreambleEnd);
      setState(InvokerStateInitialized);

      if (realFilename == m_sourceFile)
        CLog::Log(LOGDEBUG, "CPythonInvoker({}, {}): the source file to load is \"{}\"", GetId(),
                  m_sourceFile, m_sourceFile);
      else
        CLog::Log(LOGDEBUG, "CPythonInvoker({}, {}): the source file to load is \"{}\" (\"{}\")",
                  GetId(), m_sourceFile, m_sourceFile, realFilename);

      // get path from script file name and add python path's
      // this is used for python so it will search modules from script path first
      pythonPath.emplace(scriptDir);

      // add all addon module dependencies to path
      if (m_addon)
      {
        std::set<std::string> paths;
        getAddonModuleDeps(m_addon, paths);
        for (const auto& it : paths)
          pythonPath.emplace(it);
      }
      else
      { // for backwards compatibility.
        // we don't have any addon so just add all addon modules installed
        CLog::Log(
            LOGWARNING,
            "CPythonInvoker({}): Script invoked without an addon. Adding all addon "
            "modules installed to python path as fallback. This behaviour will be removed in future "
            "version.",
            GetId());
        ADDON::VECADDONS addons;
        CServiceBroker::GetAddonMgr().GetAddons(addons, ADDON::AddonType::SCRIPT_MODULE);
        for (unsigned int i = 0; i < addons.size(); ++i)
          pythonPath.emplace(CSpecialProtocol::TranslatePath(addons[i]->LibPath()));
      }

      PyObject* sysPath = PySys_GetObject("path");

      std::for_each(pythonPath.crbegin(), pythonPath.crend(),
                    [&sysPath](const auto& path)
                    {
                      PyObject* pyPath = PyUnicode_FromString(path.c_str());
                      PyList_Insert(sysPath, 0, pyPath);

                      Py_DECREF(pyPath);
                    });

      CLog::Log(LOGDEBUG, "CPythonInvoker({}): full python path:", GetId());

      Py_ssize_t pathListSize = PyList_Size(sysPath);

      for (Py_ssize_t index = 0; index < pathListSize; index++)
      {
        if (index == 0 && !pythonPath.empty())
          CLog::Log(LOGDEBUG, "CPythonInvoker({}):   custom python path:", GetId());

        if (index == static_cast<ssize_t>(pythonPath.size()))
          CLog::Log(LOGDEBUG, "CPythonInvoker({}):   default python path:", GetId());

        PyObject* pyPath = PyList_GetItem(sysPath, index);
        CLog::Log(LOGDEBUG, "CPythonInvoker({}):     {}", GetId(), PyUnicode_AsUTF8(pyPath));
      }

    }

    PyObject* sysArgv = PyList_New(0);

    if (arguments.empty())
      arguments.emplace_back(L"");

    CLog::Log(LOGDEBUG, "CPythonInvoker({}): adding args:", GetId());

    for (const auto& arg : arguments)
    {
      PyObject* pyArg = PyUnicode_FromWideChar(arg.c_str(), arg.length());
      PyList_Append(sysArgv, pyArg);
      CLog::Log(LOGDEBUG, "CPythonInvoker({}):  {}", GetId(), PyUnicode_AsUTF8(pyArg));

      Py_DECREF(pyArg);
    }

    PySys_SetObject("argv", sysArgv);
    Py_DECREF(sysArgv);

    CLog::Log(LOGDEBUG, "CPythonInvoker({}, {}): entering source directory {}", GetId(), m_sourceFile,
              scriptDir);
    PyObject* module = PyImport_AddModule("__main__");
    PyObject* moduleDict = PyModule_GetDict(module);

    // we need to check if we was asked to abort before we had inited
    bool stopping = false;
    {
      GilSafeSingleLock lock(m_critical);
      stopping = m_stop;
    }

    bool failed = false;
    std::string exceptionType, exceptionValue, exceptionTraceback;
    if (!stopping)
    {
      try
      {
        // run script from file
        // We need to have python open the file because on Windows the DLL that python
        //  is linked against may not be the DLL that xbmc is linked against so
        //  passing a FILE* to python from an fopen has the potential to crash.

        PyObject* pyRealFilename = Py_BuildValue("s", realFilename.c_str());
  #if PY_VERSION_HEX >= 0x030e0000
        FILE* fp = Py_fopen(pyRealFilename, "rb");
  #else
        FILE* fp = _Py_fopen_obj(pyRealFilename, "rb");
  #endif
        Py_DECREF(pyRealFilename);

        if (fp != NULL)
        {
          PyObject* f = PyUnicode_FromString(realFilename.c_str());
          PyDict_SetItemString(moduleDict, "__file__", f);

          onPythonModuleInitialization(moduleDict);

          Py_DECREF(f);

          bool admitted = false;
          {
            GilSafeSingleLock lock(m_critical);
            if (!m_stop && !m_stopAdmissionClosed)
            {
              setState(InvokerStateRunning);
              admitted = true;
            }
          }

          if (admitted)
          {
            PYFlight::Scope scriptFlight(PYFlight::Phase::Script);
            XBMCAddon::Python::PyContext pycontext;
            executeScript(fp, realFilename, moduleDict);
          }
          else
          {
            // executeScript normally consumes the file handle.
            // No script execution was admitted in this case.
            fclose(fp);
          }
        }
        else
          CLog::Log(LOGERROR, "CPythonInvoker({}, {}): {} not found!", GetId(), m_sourceFile,
                    m_sourceFile);
      }
      catch (const XbmcCommons::Exception& e)
      {
        e.LogThrowMessage();
        failed = true;
      }
      catch (...)
      {
        CLog::Log(LOGERROR, "CPythonInvoker({}, {}): failure in script", GetId(), m_sourceFile);
        failed = true;
      }
    }

    if (!failed && !PyErr_Occurred())
    {
      CLog::Log(LOGDEBUG, "CPythonInvoker({}, {}): script successfully run in {}ms", GetId(),
                m_sourceFile,
                std::chrono::duration_cast<std::chrono::milliseconds>(
                    std::chrono::steady_clock::now() - startTime)
                    .count());
      stateToSet = InvokerStateScriptDone;
      onSuccess();
    }
    else if (PyErr_ExceptionMatches(PyExc_SystemExit))
    {
      CLog::Log(LOGDEBUG, "CPythonInvoker({}, {}): script aborted after {}ms", GetId(), m_sourceFile,
                std::chrono::duration_cast<std::chrono::milliseconds>(
                    std::chrono::steady_clock::now() - startTime)
                    .count());
      stateToSet = InvokerStateFailed;
      onAbort();
    }
    else
    {
      stateToSet = InvokerStateFailed;

      // if it failed with an exception we already logged the details
      if (!failed)
      {
        PythonBindings::PythonToCppException* e = NULL;
        if (PythonBindings::PythonToCppException::ParsePythonException(exceptionType, exceptionValue,
                                                                       exceptionTraceback))
          e = new PythonBindings::PythonToCppException(exceptionType, exceptionValue,
                                                       exceptionTraceback);
        else
          e = new PythonBindings::PythonToCppException();

        e->LogThrowMessage();
        delete e;
      }

      onError(exceptionType, exceptionValue, exceptionTraceback);
    }
  }
  catch (...)
  {
    // Initialization and error-reporting callbacks can
    // also throw. Keep the published interpreter under
    // the same execution and retirement ownership.
    stateToSet = InvokerStateFailed;

    CLog::Log(LOGERROR,
              "CPythonInvoker({}, {}): exceptional script execution",
              GetId(), m_sourceFile);
  }

  // A pending Python exception must not prevent the
  // thread join or callback cleanup machinery from running.
  if (stateToSet == InvokerStateFailed)
    PyErr_Clear();

  std::unique_lock lock(m_critical);

  // Failed execution is not proof that script-owned
  // threads or queued callbacks have retired.
  if (m_threadState)
  {
    // Wait on the threads themselves: each sub-thread state below belongs to a
    // threading.Thread whose completion join() observes. The scan then normally finds nothing
    // left; it remains for sub-threads the threading module does not track.
    lock.unlock();
    {
      PYFlight::Scope joining(PYFlight::Phase::ThreadJoin);
      PYFlight::ObserveThreads();
      PYFlight::Mark(PYFlight::Event::ThreadJoinBegin);
      JoinScriptThreads();
      PYFlight::ObserveThreads();
      PYFlight::Mark(PYFlight::Event::ThreadJoinEnd);
    }
    lock.lock();

    // make sure all sub threads have finished
    for (PyThreadState* old = nullptr; m_threadState != nullptr;)
    {
      PyThreadState* s = PyInterpreterState_ThreadHead(m_threadState->interp);
      for (; s && s == m_threadState;)
        s = PyThreadState_Next(s);

      if (!s)
        break;

      if (old != s)
      {
        CLog::Log(LOGINFO, "CPythonInvoker({}, {}): waiting on thread {}", GetId(), m_sourceFile,
                  (uint64_t)s->thread_id);
        old = s;
      }

      lock.unlock();
      CPyThreadState pyState;
      KODI::TIME::Sleep(100ms);
      pyState.Restore();
      lock.lock();
    }
  }

  // Callback reference destruction can enter other systems.
  // The execution owner retains interpreter lifetime, so
  // this cleanup does not require the invoker mutex.
  lock.unlock();

  XBMCAddon::RetardedAsyncCallbackHandler::clearPendingCalls(l_threadState);

  // Publish execution completion only after detaching the
  // Python state and relinquishing the GIL.
  gil.reset();

  setState(stateToSet);
  PYFlight::Mark(PYFlight::Event::ExecuteEnd, 0, 0, 0, static_cast<uint64_t>(stateToSet));

  return true;
}

void CPythonInvoker::executeScript(FILE* fp, const std::string& script, PyObject* moduleDict)
{
  if (fp == NULL || script.empty() || moduleDict == NULL)
    return;

  int m_Py_file_input = Py_file_input;
  PyRun_FileExFlags(fp, script.c_str(), m_Py_file_input, moduleDict, moduleDict, 1, NULL);
}

FILE* CPythonInvoker::PyFile_AsFileWithMode(PyObject* py_file, const char* mode)
{
  PyObject* ret = PyObject_CallMethod(py_file, "flush", "");
  if (ret == NULL)
    return NULL;
  Py_DECREF(ret);

  int fd = PyObject_AsFileDescriptor(py_file);
  if (fd == -1)
    return NULL;

  FILE* f = fdopen(fd, mode);
  if (f == NULL)
  {
    PyErr_SetFromErrno(PyExc_OSError);
    return NULL;
  }

  return f;
}

bool CPythonInvoker::RunStopAction(
    std::unique_lock<CCriticalSection>& lock,
    bool notification,
    const std::function<void(PyThreadState*)>& action)
{
  PYFlight::Scope flight(GetId(), PYFlight::Phase::Stop);
  assert(lock.owns_lock());

  if (!m_threadState || m_stopAdmissionClosed)
    return true;

  // Interpreter destruction cannot begin while the mutex
  // protects acquisition of this temporary thread state.
  PyThreadState* ts = nullptr;

  {
    std::unique_lock identities(m_stopStateIdentityMutex);

    // Reserve before allocating the Python state, so recording
    // its identity cannot fail through vector growth afterwards.
    m_stopStateIdentities.reserve(m_stopStateIdentities.size() + 1);

    ts = PyThreadState_New(m_threadState->interp);
    if (ts)
      m_stopStateIdentities.push_back(ts);
  }

  if (!ts)
  {
    CLog::LogF(LOGERROR, "({}, {}) PyThreadState_New failed", GetId(), m_sourceFile);
    return false;
  }

  ++m_stopThreadStates;
  PYFlight::Mark(PYFlight::Event::ThreadStateNew, PYFlight::Encoded(ts), PYFlight::Encoded(m_threadState), m_stopThreadStates);
  PYFlight::Mark(PYFlight::Event::StopActionBegin, PYFlight::Encoded(ts), 0, 0, notification);

  if (notification)
    setState(InvokerStateStopping);

  // Never acquire the GIL while holding the invoker mutex.
  lock.unlock();

  PYFlight::Mark(PYFlight::Event::GilWait, PYFlight::Encoded(ts));
  PyEval_RestoreThread(ts);
  PYFlight::ObserveCurrent();
  PYFlight::Mark(PYFlight::Event::GilAcquired, PYFlight::Encoded(ts));

  const auto retire = [this](PyThreadState* state)
  {
    PyThreadState_Clear(state);

    // Retain identity throughout Python finalizer execution.
    // Remove it immediately before deleting the thread state,
    // while the current thread still holds the GIL.
    {
      std::unique_lock identities(m_stopStateIdentityMutex);
      const auto it = std::find(m_stopStateIdentities.begin(),
                                m_stopStateIdentities.end(), state);
      assert(it != m_stopStateIdentities.end());
      if (it != m_stopStateIdentities.end())
        m_stopStateIdentities.erase(it);
    }

    PYFlight::Mark(PYFlight::Event::ThreadStateDelete, PYFlight::Encoded(state));
    PyThreadState_DeleteCurrent();
    PYFlight::Mark(PYFlight::Event::StopActionEnd);

    // DeleteCurrent releases the GIL. The lifetime operation
    // is complete only after the Python thread state is gone.
    std::unique_lock guard(m_critical);
    assert(m_stopThreadStates > 0);
    --m_stopThreadStates;
    m_stopThreadStatesChanged.notify_all();
  };

  std::unique_ptr<PyThreadState, decltype(retire)> ownedState(ts, retire);

  // Scoped retirement also handles C++ exceptions from
  // notification or escalation.
  action(ts);

  return true;
}

bool CPythonInvoker::IsStopThreadState(PyThreadState* state)
{
  std::unique_lock identities(m_stopStateIdentityMutex);
  return std::find(m_stopStateIdentities.begin(),
                   m_stopStateIdentities.end(), state) !=
         m_stopStateIdentities.end();
}

bool CPythonInvoker::NotifyStop(
    std::unique_lock<CCriticalSection>& lock,
    const std::string& sourceFile)
{
  return RunStopAction(
      lock, true,
      [this, sourceFile](PyThreadState*)
      {
        if (m_addon)
        {
          CLog::Log(LOGDEBUG,
                    "CPythonInvoker({}, {}): trigger Monitor abort request",
                    GetId(), sourceFile);
          AbortNotification();
        }
      });
}

void CPythonInvoker::CloseStopAdmission(
    std::unique_lock<CCriticalSection>& lock)
{
  assert(lock.owns_lock());

  m_stopAdmissionClosed = true;
  PYFlight::Mark(PYFlight::Event::StopAdmissionClosed, 0, 0, m_stopThreadStates);
  m_stopThreadStatesChanged.notify_all();

  // A notification may still be waiting to acquire the GIL.
  // The retirement owner must hold neither the GIL nor the
  // invoker mutex while waiting for that operation to settle.
  m_stopThreadStatesChanged.wait(
      lock, [this] { return m_stopThreadStates == 0; });
  PYFlight::Mark(PYFlight::Event::StopAdmissionSettled);
}

void CPythonInvoker::requestStop()
{
  PYFlight::Scope flight(GetId(), PYFlight::Phase::Stop);
  PYFlight::Mark(PYFlight::Event::StopRequest);
  std::unique_lock lock(m_critical);

  if (m_stopAdmissionClosed || GetState() >= InvokerStateScriptDone)
    return;

  // Preserve stop intent even if initialization has not yet
  // published an interpreter or admitted script execution.
  m_stop = true;

  if (m_threadState && IsRunning())
    NotifyStop(lock, m_sourceFile);
}

void CPythonInvoker::JoinScriptThreads()
{
  PyObject* threading = PyImport_ImportModule("threading");
  if (!threading)
  {
    PyErr_Clear();
    return;
  }

  // Join only what the scan below would wait for: threads that own a thread state in this
  // interpreter, other than the invoker's own. The threading module also lists entries that
  // are not such threads. The invoker itself appears as a _DummyThread, and the sub-interpreter
  // has a _MainThread record that names no live thread of its own: its completion is only
  // signalled when the interpreter ends, so joining it never returns.
  // Each thread is joined once; a pass that joins nothing ends the wait here.
  std::set<unsigned long> alreadyJoined;
  for (bool joined = true; joined;)
  {
    joined = false;

    std::set<unsigned long> subThreads;
    for (PyThreadState* s = PyInterpreterState_ThreadHead(m_threadState->interp); s;
         s = PyThreadState_Next(s))
    {
      if (s != m_threadState && !IsStopThreadState(s))
        subThreads.insert(static_cast<unsigned long>(s->thread_id));
    }
    if (subThreads.empty())
      break;

    PyObject* threads = PyObject_CallMethod(threading, "enumerate", nullptr);
    if (!threads || !PyList_Check(threads))
    {
      PyErr_Clear();
      Py_XDECREF(threads);
      break;
    }

    for (Py_ssize_t i = 0; i < PyList_GET_SIZE(threads); ++i)
    {
      PyObject* thread = PyList_GET_ITEM(threads, i);
      PyObject* ident = PyObject_GetAttrString(thread, "ident");
      const unsigned long threadId =
          ident && PyLong_Check(ident) ? PyLong_AsUnsignedLong(ident) : 0;
      Py_XDECREF(ident);
      PyErr_Clear();
      if (threadId == 0 || subThreads.count(threadId) == 0 || !alreadyJoined.insert(threadId).second)
        continue;

      // Shutdown diagnostics: which thread the script's end waited on, and for how long.
      std::string threadName = "?";
      if (CServiceBroker::GetLogging().CanLogComponent(LOGSHUTDOWN))
      {
        PyObject* name = PyObject_GetAttrString(thread, "name");
        const char* utf8 = name && PyUnicode_Check(name) ? PyUnicode_AsUTF8(name) : nullptr;
        if (utf8)
          threadName = utf8;
        Py_XDECREF(name);
        PyErr_Clear();
      }
      const auto joinStart = std::chrono::steady_clock::now();

      PYFlight::Detail(PYFlight::Event::ThreadJoinBegin, ~static_cast<uint64_t>(threadId));
      PyObject* result = PyObject_CallMethod(thread, "join", nullptr);
      PYFlight::Detail(PYFlight::Event::ThreadJoinEnd, ~static_cast<uint64_t>(threadId), 0, 0, result != nullptr);
      if (result)
      {
        Py_DECREF(result);
        joined = true;
      }
      else
        PyErr_Clear();

      CLog::Log(LOGINFO, LOGSHUTDOWN, "PYTHON-THREAD-JOIN({}, {}) thread='{}' ident={} ms={}",
                GetId(), m_sourceFile, threadName, threadId,
                std::chrono::duration_cast<std::chrono::milliseconds>(
                    std::chrono::steady_clock::now() - joinStart)
                    .count());
    }
    Py_DECREF(threads);
  }

  Py_DECREF(threading);
}

bool CPythonInvoker::stop(bool abort)
{
  PYFlight::Scope flight(GetId(), PYFlight::Phase::Stop);
  PYFlight::Mark(PYFlight::Event::StopRequest, 0, 0, 0, abort);
  std::unique_lock lock(m_critical);
  const std::string sourceFile = m_sourceFile;

  KODI::APPLICATION::ApplicationProcessTrace operation(
      KODI::APPLICATION::ProcessOperation::PYTHON_INVOKER_STOP,
      static_cast<uint64_t>(GetId()),
      static_cast<uint64_t>(abort), sourceFile);

  m_stop = true;

  if (!IsRunning() && !m_threadState)
  {
    operation.SetResult(1);
    return false;
  }

  if (!m_threadState)
    return true;

  if (IsRunning() && !m_stopAdmissionClosed)
  {
    if (!NotifyStop(lock, sourceFile))
      return false;
  }

  if (lock.owns_lock())
    lock.unlock();

  XbmcThreads::EndTime<> timeout(PYTHON_SCRIPT_TIMEOUT);
  bool stopped = false;

  while (!(stopped = m_stoppedEvent.Wait(15ms)))
  {
    if (timeout.IsTimePast())
    {
      CLog::Log(LOGERROR,
                "CPythonInvoker({}, {}): script didn't stop in {} seconds - let's kill it",
                GetId(), sourceFile,
                std::chrono::duration_cast<std::chrono::seconds>(PYTHON_SCRIPT_TIMEOUT).count());
      break;
    }

    // Python dialogs depend on application message processing.
    if (CServiceBroker::GetAppMessenger()->IsProcessThread())
      CServiceBroker::GetAppMessenger()->ProcessMessages();
  }

  operation.SetResult(stopped ? 1 : 2);

  if (stopped)
  {
    CLog::Log(LOGDEBUG,
              "CPythonInvoker({}, {}): script termination took {}ms",
              GetId(), sourceFile,
              (PYTHON_SCRIPT_TIMEOUT - timeout.GetTimeLeft()).count());
    return true;
  }

  lock.lock();

  // A timeout does not grant authority to access an interpreter
  // whose retirement has already closed stop admission.
  if (!m_threadState || m_stopAdmissionClosed)
    return true;

  return RunStopAction(
      lock, false,
      [this](PyThreadState* temporary)
      {
        PYFlight::Mark(PYFlight::Event::StopEscalate);
        // Use the admitted temporary thread state's interpreter,
        // never an unprotected read of m_threadState.
        PyThreadState* state =
            PyInterpreterState_ThreadHead(temporary->interp);

        while (state)
        {
          // Stop machinery must never target another admitted
          // stop operation with a script termination exception.
          if (!IsStopThreadState(state))
          {
            Py_XDECREF(state->async_exc);
            state->async_exc = PyExc_SystemExit;
            Py_XINCREF(state->async_exc);
          }

          state = PyThreadState_Next(state);
        }

        // Wake Python dialogs to observe their exception.
        pulseGlobalEvent();

        setState(InvokerStateFailed);
      });
}

// Always called from Invoker thread
void CPythonInvoker::onExecutionDone()
{
  PYFlight::Scope flight(GetId(), PYFlight::Phase::Retire);
  PYFlight::Mark(PYFlight::Event::RetireBegin);
  std::unique_lock lock(m_critical);

  CloseStopAdmission(lock);

  PyThreadState* retiringState = m_threadState;
  lock.unlock();

  if (retiringState)
  {
    CLog::Log(LOGDEBUG, "{}({}, {})", __FUNCTION__, GetId(), m_sourceFile);

    // Shutdown diagnostics: wall time of each teardown step. Measurement only; logged under
    // the "shutdown" debug log component, so it is silent unless that component is enabled.
    auto stepStart = std::chrono::steady_clock::now();
    const auto timedStep = [&](const char* step)
    {
      const auto now = std::chrono::steady_clock::now();
      CLog::Log(LOGINFO, LOGSHUTDOWN, "PYTHON-TEARDOWN({}, {}) step={} ms={}", GetId(), m_sourceFile,
                step,
                std::chrono::duration_cast<std::chrono::milliseconds>(now - stepStart).count());
      stepStart = now;
    };

    PYFlight::Mark(PYFlight::Event::GilWait, PYFlight::Encoded(retiringState));
    PyEval_RestoreThread(retiringState);
    PYFlight::ObserveThreads();
    PYFlight::Mark(PYFlight::Event::GilAcquired, PYFlight::Encoded(retiringState));
    timedStep("acquire-gil");

    if (m_languageHook.isNotNull())
    {
      m_languageHook->CloseCallbackAdmission();
      timedStep("close-callback-admission");

      onDeinitialization();
      timedStep("deinitialization");
    }

    // Clear any lingering Python error state early, so it cannot affect
    // garbage collection or interpreter finalization below.
    PyErr_Clear();

    // Force a full GC cycle unconditionally before teardown.
    {
      PYFlight::Scope collecting(PYFlight::Phase::GC);
      PYFlight::Mark(PYFlight::Event::GCBefore);
      const auto count = PyGC_Collect();
      PYFlight::Mark(PYFlight::Event::GCAfter, 0, 0, 0, static_cast<uint64_t>(count));
    }
    timedStep("gc-before-end");

    // Preserve the module registry until Py_EndInterpreter performs
    // CPython's ordered module finalization. Clearing the registry here
    // can strand imported object graphs beyond interpreter retirement.
    // Keep the language hook registered throughout native destruction.

    // Complete the existing pre-finalization GC checkpoints.
    {
      PYFlight::Scope collecting(PYFlight::Phase::GC);
      PYFlight::Mark(PYFlight::Event::GCBefore);
      const auto count = PyGC_Collect();
      PYFlight::Mark(PYFlight::Event::GCAfter, 0, 0, 0, static_cast<uint64_t>(count));
    }
    timedStep("gc-before-end-second");

    // Clear any Python error that may have been set by finalizers or
    // the previous GC, to avoid debug asserts inside Py_EndInterpreter.
    PyErr_Clear();

    {
      PYFlight::Scope ending(PYFlight::Phase::InterpreterEnd);
      const auto identity = PYFlight::Encoded(retiringState);
      PYFlight::ObserveThreads();
      PYFlight::Mark(PYFlight::Event::InterpreterEndBegin, identity);
      Py_EndInterpreter(retiringState);
      PYFlight::Mark(PYFlight::Event::InterpreterEndEnd, identity);
    }
    timedStep("end-interpreter");

    // If objects remain, log them. The language hook is still registered,
    // so destructor callbacks during cleanup unregister from this hook,
    // avoiding false positives.
    if (m_languageHook.isNotNull() &&
        m_languageHook->HasRegisteredAddonClasses())
      CLog::Log(LOGWARNING,
                "CPythonInvoker({}, {}): the python script \"{}\" has left several "
                "classes in memory that we couldn't clean up. The classes include: {}",
                GetId(), m_sourceFile, m_sourceFile, getListOfAddonClassesAsString(m_languageHook));

    // An initialization failure may precede hook creation.
    if (m_languageHook.isNotNull())
      m_languageHook->UnregisterMe();

    PyThreadState_Swap(m_mainThreadState);
    PyThreadState_Clear(m_mainThreadState);
    PYFlight::Mark(PYFlight::Event::ThreadStateDelete, PYFlight::Encoded(m_mainThreadState));
    PyThreadState_DeleteCurrent();
    m_mainThreadState = nullptr;

  }

  // Publish final interpreter retirement before notifying
  // observers. Neither m_critical nor the GIL is held while
  // publishing completion to the invocation handler.
  lock.lock();
  m_threadState = nullptr;
  setState(InvokerStateExecutionDone);
  lock.unlock();

  m_stoppedEvent.Set();

  PYFlight::Mark(PYFlight::Event::RetireEnd);
  ILanguageInvoker::onExecutionDone();
}

void CPythonInvoker::onExecutionFailed()
{
  PYFlight::Scope flight(GetId(), PYFlight::Phase::Retire);
  PYFlight::Mark(PYFlight::Event::Abandoned);
  {
    std::unique_lock lock(m_critical);
    m_stopAdmissionClosed = true;
    m_stopThreadStatesChanged.notify_all();
  }

  if (m_languageHook.isNotNull())
    m_languageHook->CloseCallbackAdmission();

  PyEval_SaveThread();

  setState(InvokerStateFailed);
  CLog::Log(LOGERROR, "CPythonInvoker({}, {}): abnormally terminating python thread", GetId(),
            m_sourceFile);

  {
    std::unique_lock lock(m_critical);
    CloseStopAdmission(lock);
    m_threadState = nullptr;
  }

  m_stoppedEvent.Set();

  ILanguageInvoker::onExecutionFailed();
}

void CPythonInvoker::onInitialization()
{
  XBMC_TRACE;

  // get a possible initialization script
  const char* runscript = getInitializationScript();
  if (runscript != NULL && strlen(runscript) > 0)
  {
    // redirecting default output to debug console
    if (PyRun_SimpleString(runscript) == -1)
      CLog::Log(LOGFATAL, "CPythonInvoker({}, {}): initialize error", GetId(), m_sourceFile);
  }
}

void CPythonInvoker::onPythonModuleInitialization(void* moduleDict)
{
  if (m_addon.get() == NULL || moduleDict == NULL)
    return;

  PyObject* moduleDictionary = (PyObject*)moduleDict;

  PyDict_SetItemString(moduleDictionary, "__xbmcaddonid__",
                       PyObjectPtr(PyUnicode_FromString(m_addon->ID().c_str())).get());

  ADDON::CAddonVersion version = m_addon->GetDependencyVersion("xbmc.python");
  PyDict_SetItemString(moduleDictionary, "__xbmcapiversion__",
                       PyObjectPtr(PyUnicode_FromString(version.asString().c_str())).get());

  PyDict_SetItemString(moduleDictionary, "__xbmcinvokerid__",
                       PyObjectPtr(PyLong_FromLong(GetId())).get());

  CLog::Log(LOGDEBUG,
            "CPythonInvoker({}, {}): instantiating addon using automatically obtained id of \"{}\" "
            "dependent on version {} of the xbmc.python api",
            GetId(), m_sourceFile, m_addon->ID(), version.asString());
}

void CPythonInvoker::onDeinitialization()
{
  XBMC_TRACE;
}

void CPythonInvoker::onError(const std::string& exceptionType /* = "" */,
                             const std::string& exceptionValue /* = "" */,
                             const std::string& exceptionTraceback /* = "" */)
{
  CPyThreadState releaseGil;
  std::unique_lock gc(CServiceBroker::GetWinSystem()->GetGfxContext());

  CGUIDialogKaiToast* pDlgToast =
      CServiceBroker::GetGUI()->GetWindowManager().GetWindow<CGUIDialogKaiToast>(
          WINDOW_DIALOG_KAI_TOAST);
  if (pDlgToast != NULL)
  {
    std::string message;
    if (m_addon && !m_addon->Name().empty())
      message = StringUtils::Format(
          CServiceBroker::GetResourcesComponent().GetLocalizeStrings().Get(2102), m_addon->Name());
    else
      message = CServiceBroker::GetResourcesComponent().GetLocalizeStrings().Get(2103);
    pDlgToast->QueueNotification(
        CGUIDialogKaiToast::Error, message,
        CServiceBroker::GetResourcesComponent().GetLocalizeStrings().Get(2104));
  }
}

void CPythonInvoker::getAddonModuleDeps(const ADDON::AddonPtr& addon, std::set<std::string>& paths)
{
  for (const auto& it : addon->GetDependencies())
  {
    //Check if dependency is a module addon
    ADDON::AddonPtr dependency;
    if (CServiceBroker::GetAddonMgr().GetAddon(it.id, dependency, ADDON::AddonType::SCRIPT_MODULE,
                                               ADDON::OnlyEnabled::CHOICE_YES))
    {
      std::string path = CSpecialProtocol::TranslatePath(dependency->LibPath());
      if (!paths.contains(path))
      {
        // add it and its dependencies
        paths.insert(path);
        getAddonModuleDeps(dependency, paths);
      }
    }
  }
}

void CPythonInvoker::PyObjectDeleter::operator()(PyObject* p) const
{
  // Release only the reference owned by PyObjectPtr.
  // Other owners and immortal objects may have arbitrary
  // reference counts.
  Py_DECREF(p);
}
