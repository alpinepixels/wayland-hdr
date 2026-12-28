/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

// python.h should always be included first before any other includes
#include <Python.h>

#include "filesystem/SpecialProtocol.h"
#include "interfaces/python/AddonPythonInvoker.h"
#include "interfaces/legacy/AddonCallback.h"
#include "interfaces/legacy/Monitor.h"
#include "interfaces/legacy/ModuleXbmc.h"
#include "interfaces/python/LanguageHook.h"

#include <gtest/gtest.h>

#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <future>
#include <stdexcept>
#include <string>
#include <thread>

class CTestPythonInvokerAccess
{
public:
  static void Install(CPythonInvoker& invoker, PyThreadState* state)
  {
    std::unique_lock lock(invoker.m_critical);
    invoker.m_threadState = state;
    invoker.setState(InvokerStateRunning);
  }

  static bool Run(CPythonInvoker& invoker,
                  const std::function<void(PyThreadState*)>& action)
  {
    std::unique_lock lock(invoker.m_critical);
    return invoker.RunStopAction(lock, false, action);
  }

  static void Close(CPythonInvoker& invoker)
  {
    std::unique_lock lock(invoker.m_critical);
    invoker.CloseStopAdmission(lock);
  }

  static bool WaitForClosure(CPythonInvoker& invoker)
  {
    std::unique_lock lock(invoker.m_critical);

    return invoker.m_stopThreadStatesChanged.wait_for(
        lock, std::chrono::seconds(5),
        [&invoker] { return invoker.m_stopAdmissionClosed; });
  }

  static std::size_t ActiveOperations(CPythonInvoker& invoker)
  {
    std::unique_lock lock(invoker.m_critical);
    return invoker.m_stopThreadStates;
  }

  static bool IsStopThreadState(CPythonInvoker& invoker,
                                PyThreadState* state)
  {
    return invoker.IsStopThreadState(state);
  }

  static void MarkScriptDone(CPythonInvoker& invoker)
  {
    invoker.setState(InvokerStateScriptDone);
  }

  static void InstallExecution(
      CPythonInvoker& invoker,
      PyThreadState* parent,
      PyThreadState* sub,
      XBMCAddon::Python::PythonLanguageHook* hook)
  {
    std::unique_lock lock(invoker.m_critical);
    invoker.m_mainThreadState = parent;
    invoker.m_threadState = sub;
    invoker.m_languageHook = hook;
  }

  static bool ExecutePrepared(
      CPythonInvoker& invoker, const std::string& script)
  {
    std::vector<std::wstring> args;
    return invoker.execute(script, args);
  }

  static void Retire(CPythonInvoker& invoker)
  {
    invoker.onExecutionDone();
  }

  static void Clear(CPythonInvoker& invoker)
  {
    std::unique_lock lock(invoker.m_critical);
    invoker.m_threadState = nullptr;
  }
};

namespace
{

// on failure the traceback goes to stderr
bool RunPy(const char* code)
{
  return PyRun_SimpleString(code) == 0;
}

class TestPythonBindings : public ::testing::Test
{
protected:
  static void SetUpTestSuite()
  {
    CAddonPythonInvoker::GlobalInitializeModules();

    PyConfig config;
    PyConfig_InitPythonConfig(&config);
#if defined(TARGET_WINDOWS)
    // same stdlib location init_emu_environ hands the running app
    const std::string home = CSpecialProtocol::TranslatePath("special://xbmc/system/python");
    PyConfig_SetBytesString(&config, &config.home, home.c_str());
#endif
    const PyStatus status = Py_InitializeFromConfig(&config);
    PyConfig_Clear(&config);

    // a failed init leaves no usable interpreter; the tests skip rather than run in that process state
    s_pythonUp = !PyStatus_Exception(status);
    // first import must run in the main interpreter: the binding types are created once per process and the main interpreter is the one never destroyed
    if (s_pythonUp)
      s_mainImportOk = RunPy("import xbmc, xbmcgui, xbmcplugin, xbmcaddon, xbmcvfs, xbmcdrm\n");
  }

  // The ordinary test runner retains process-wide binding types. In a dedicated
  // single-suite leak diagnostic, finalize the interpreter once after all its tests.
  static void TearDownTestSuite()
  {
    if (s_pythonUp && std::getenv("KODI_TEST_FINALIZE_PYTHON"))
    {
      ASSERT_TRUE(Py_IsInitialized());
      EXPECT_EQ(Py_FinalizeEx(), 0);
      s_pythonUp = false;
      s_mainImportOk = false;
    }
  }
  static bool s_pythonUp;
  static bool s_mainImportOk;
};

bool TestPythonBindings::s_pythonUp = false;
bool TestPythonBindings::s_mainImportOk = false;

TEST_F(TestPythonBindings, ImportModules)
{
  if (!s_pythonUp)
    GTEST_SKIP() << "python runtime not initialized";
  ASSERT_TRUE(s_mainImportOk);

  using OwnedObject = CPythonInvoker::PyObjectPtr;

  OwnedObject dictionary(PyDict_New());
  ASSERT_NE(dictionary.get(), nullptr);

  // Exercise the production invoker metadata ownership
  // pattern for cached and ordinarily allocated integers.
  for (long id : {0L, 1L, 42L, 256L, 1000000L})
  {
    SCOPED_TRACE(id);

    {
      OwnedObject value(PyLong_FromLong(id));
      ASSERT_NE(value.get(), nullptr);

      ASSERT_EQ(
          PyDict_SetItemString(dictionary.get(),
                               "__xbmcinvokerid__", value.get()),
          0);
    }

    PyObject* stored =
        PyDict_GetItemString(dictionary.get(), "__xbmcinvokerid__");

    ASSERT_NE(stored, nullptr);
    EXPECT_EQ(PyLong_AsLong(stored), id);
  }

  // An ordinary object can have multiple independent owners.
  OwnedObject shared(PyList_New(0));
  ASSERT_NE(shared.get(), nullptr);

  ASSERT_EQ(
      PyDict_SetItemString(dictionary.get(), "shared", shared.get()),
      0);

  const auto originalCount = Py_REFCNT(shared.get());

  {
    Py_INCREF(shared.get());
    OwnedObject additionalOwner(shared.get());
    EXPECT_EQ(Py_REFCNT(shared.get()), originalCount + 1);
  }

  EXPECT_EQ(Py_REFCNT(shared.get()), originalCount);

  ASSERT_EQ(PyDict_DelItemString(dictionary.get(), "shared"), 0);

  EXPECT_EQ(Py_REFCNT(shared.get()), originalCount - 1);

  // A standalone owned reference must also be releasable.
  OwnedObject standalone(PyList_New(0));
  ASSERT_NE(standalone.get(), nullptr);
}

// there is no window system in this environment, so every object a test calls methods on must be offscreen
TEST_F(TestPythonBindings, DirectConstructWithKwargs)
{
  if (!s_pythonUp)
    GTEST_SKIP() << "python runtime not initialized";
  ASSERT_TRUE(s_mainImportOk);
  EXPECT_TRUE(RunPy(R"py(
import xbmcgui
li = xbmcgui.ListItem('direct', offscreen=True)
assert li.getLabel() == 'direct', li.getLabel()
)py"));
}

// construction happens in tp_new, which drops keyword arguments when retrying for a subclass, so offscreen must be positional here
TEST_F(TestPythonBindings, SubclassExtraKwargs)
{
  if (!s_pythonUp)
    GTEST_SKIP() << "python runtime not initialized";
  ASSERT_TRUE(s_mainImportOk);
  EXPECT_TRUE(RunPy(R"py(
import xbmcgui
class Item(xbmcgui.ListItem):
    def __init__(self, label, label2, path, offscreen, extra=None):
        super().__init__(label, label2, path, offscreen)
        self.extra = extra
li = Item('sub', '', '', True, extra=7)
assert li.getLabel() == 'sub', li.getLabel()
assert li.extra == 7
)py"));
}

// the service addon idiom: an __init__ that never calls super() must still yield a constructed C++ object
TEST_F(TestPythonBindings, SubclassNeverCallsSuper)
{
  if (!s_pythonUp)
    GTEST_SKIP() << "python runtime not initialized";
  ASSERT_TRUE(s_mainImportOk);
  EXPECT_TRUE(RunPy(R"py(
import xbmcgui
class A(xbmcgui.Action):
    def __init__(self):
        pass
a = A()
assert a.getId() == -1, a.getId()
)py"));
}

TEST_F(TestPythonBindings, NoneInsideContainers)
{
  if (!s_pythonUp)
    GTEST_SKIP() << "python runtime not initialized";
  ASSERT_TRUE(s_mainImportOk);
  EXPECT_TRUE(RunPy(R"py(
import xbmcgui
li = xbmcgui.ListItem('none-in-containers', '', '', True)

li.setArt({'thumb': 'a.png', 'poster': None})
assert li.getArt('thumb') == 'a.png', li.getArt('thumb')
assert li.getArt('poster') == '', repr(li.getArt('poster'))

li.setProperties({'alpha': '1', 'beta': None})
assert li.getProperty('beta') == '', repr(li.getProperty('beta'))

li.setCast([{'name': 'A', 'role': 'B', 'thumbnail': None}])
li.setInfo('video', {'title': 'x', 'plot': None})

li.getVideoInfoTag().setStudios(['a', None])
)py"));
}

TEST_F(TestPythonBindings, BytesAsString)
{
  if (!s_pythonUp)
    GTEST_SKIP() << "python runtime not initialized";
  ASSERT_TRUE(s_mainImportOk);
  EXPECT_TRUE(RunPy(R"py(
import pickle
import xbmcgui
li = xbmcgui.ListItem('bytes-as-string', '', '', True)

li.setProperty('ascii', b'plain')
assert li.getProperty('ascii') == 'plain', repr(li.getProperty('ascii'))

li.setProperty('utf8', 'caf\u00e9'.encode('utf-8'))
assert li.getProperty('utf8') == 'caf\u00e9', repr(li.getProperty('utf8'))

# What add-ons storing a pickle actually pass: protocol 0 is text, which
# Python 3 hands back as bytes
blob = pickle.dumps({'a': 1}, protocol=0)
li.setProperty('pickle', blob)
assert pickle.loads(li.getProperty('pickle').encode('utf-8')) == {'a': 1}

# As a dict value, which goes through the same conversion
li.setProperties({'alpha': '1', 'beta': b'two'})
assert li.getProperty('beta') == 'two', repr(li.getProperty('beta'))

# Bytes that are not text are refused rather than stored
try:
    li.setProperty('binary', b'\xff\xfe')
except TypeError:
    pass
else:
    raise AssertionError('binary bytes were accepted')
)py"));
}

TEST_F(TestPythonBindings, FileContextManager)
{
  if (!s_pythonUp)
    GTEST_SKIP() << "python runtime not initialized";
  ASSERT_TRUE(s_mainImportOk);
  EXPECT_TRUE(RunPy(R"py(
import xbmcvfs
p = 'special://temp/swig-ctx.txt'
with xbmcvfs.File(p, 'w') as f:
    f.write('hello')
with xbmcvfs.File(p) as f:
    assert f.read() == 'hello', repr(f.read())
xbmcvfs.delete(p)
)py"));
}

// an xbmc type passed through an xbmcgui-obtained object crosses the shared type table
TEST_F(TestPythonBindings, CrossModule)
{
  if (!s_pythonUp)
    GTEST_SKIP() << "python runtime not initialized";
  ASSERT_TRUE(s_mainImportOk);
  EXPECT_TRUE(RunPy(R"py(
import xbmc, xbmcgui
li = xbmcgui.ListItem('cast', '', '', True)
tag = li.getVideoInfoTag()
assert isinstance(tag, xbmc.InfoTagVideo)
tag.setCast([xbmc.Actor('a', 'lead'), xbmc.Actor('b')])
)py"));
}

TEST_F(TestPythonBindings, VideoTagAliasOutlivesListItemWrapper)
{
  if (!s_pythonUp)
    GTEST_SKIP() << "python runtime not initialized";
  ASSERT_TRUE(s_mainImportOk);
  EXPECT_TRUE(RunPy(R"py(
import xbmcgui
li = xbmcgui.ListItem('owner', offscreen=True)
a = li.getVideoInfoTag()
b = li.getVideoInfoTag()
a.setTitle('first')
assert b.getTitle() == 'first'
del li
a.setTitle('second')
assert b.getTitle() == 'second'
del a
b.setPlot('still alive')
assert b.getPlot() == 'still alive'
del b
)py"));
}

// python owns each object in a returned list
TEST_F(TestPythonBindings, ListElementsAreOwned)
{
  if (!s_pythonUp)
    GTEST_SKIP() << "python runtime not initialized";
  ASSERT_TRUE(s_mainImportOk);
  EXPECT_TRUE(RunPy(R"py(
import xbmc, xbmcgui
li = xbmcgui.ListItem('owned', '', '', True)
tag = li.getVideoInfoTag()
assert tag.thisown
tag.setCast([xbmc.Actor('a', 'lead'), xbmc.Actor('b')])
actors = tag.getActors()
assert [a.getName() for a in actors] == ['a', 'b'], [a.getName() for a in actors]
assert all(a.thisown for a in actors), [a.thisown for a in actors]
del li, tag
assert actors[0].getRole() == 'lead', actors[0].getRole()
del actors
)py"));

  using XBMCAddon::AddonClass;
  using XBMCAddon::Python::PythonLanguageHook;

  PyThreadState* mainState = PyThreadState_Get();
  PyThreadState* sub = Py_NewInterpreter();

  ASSERT_NE(sub, nullptr);

  AddonClass::Ref<PythonLanguageHook> hook(
      new PythonLanguageHook(sub->interp));

  hook->RegisterMe();

  EXPECT_FALSE(hook->HasRegisteredAddonClasses());

  EXPECT_TRUE(RunPy(R"py(
import xbmc, xbmcgui
li = xbmcgui.ListItem('registry ownership', '', '', True)
tag = li.getVideoInfoTag()
tag.setCast([xbmc.Actor('a', 'lead'), xbmc.Actor('b')])
actors = tag.getActors()
assert len(actors) == 2
assert all(a.thisown for a in actors)
del li, tag
)py"));

  {
    std::unique_lock lock(*hook.get());

    // AddonClass consumes the construction hook once.
    // getActors creates two native values during one call.
    // Only the first has originating interpreter ownership.
    EXPECT_EQ(hook->GetRegisteredAddonClasses().size(), 1u);

    for (const auto& [object, registrations] :
         hook->GetRegisteredAddonClasses())
    {
      EXPECT_EQ(object->GetLanguageHook(), hook.get());
      EXPECT_EQ(registrations, 1u);
    }
  }

  EXPECT_TRUE(RunPy(R"py(
assert actors[0].getName() == 'a'
assert actors[1].getName() == 'b'
del actors
import gc
gc.collect()
)py"));

  EXPECT_FALSE(hook->HasRegisteredAddonClasses());

  // Close callback admission but preserve legitimate
  // wrapper cleanup until interpreter destruction.
  hook->CloseCallbackAdmission();

  Py_EndInterpreter(sub);

  EXPECT_FALSE(hook->HasRegisteredAddonClasses());

  hook->UnregisterMe();

  PyThreadState_Swap(mainState);

  EXPECT_TRUE(RunPy("assert 1 + 1 == 2\n"));
}

// PyType_Ready mirrors tp_init into the class dict as a wrapper_descriptor; autodoc's constructor docstring injection replaces it with a method_descriptor that runs a second construction
TEST_F(TestPythonBindings, NoInitInjection)
{
  if (!s_pythonUp)
    GTEST_SKIP() << "python runtime not initialized";
  ASSERT_TRUE(s_mainImportOk);
  EXPECT_TRUE(RunPy(R"py(
import xbmc, xbmcaddon, xbmcdrm, xbmcgui, xbmcvfs
for cls in (xbmcgui.ListItem, xbmcgui.Action, xbmcgui.Window, xbmcgui.Dialog,
            xbmc.Actor, xbmcvfs.File, xbmcvfs.Stat, xbmcaddon.Addon,
            xbmcdrm.CryptoSession):
    kind = type(vars(cls)['__init__']).__name__
    assert kind == 'wrapper_descriptor', (cls, kind)
assert xbmcgui.ListItem.setLabel.__doc__
)py"));
}

// two live sub-interpreters: unpatched SWIG re-creates the builtin types per interpreter and repoints the process-wide clientdata (swig/swig#3535)
TEST_F(TestPythonBindings, TwoSubInterpreters)
{
  if (!s_pythonUp)
    GTEST_SKIP() << "python runtime not initialized";
  ASSERT_TRUE(s_mainImportOk);
  PyThreadState* mainState = PyThreadState_Get();

  const auto variableLink = []() -> PyObject*
  {
    PyObject* module = PyImport_AddModule("xbmcgui");
    if (!module)
      return nullptr;

    return PyDict_GetItemString(PyModule_GetDict(module), "cvar");
  };

  PyObject* mainLink = variableLink();
  ASSERT_NE(mainLink, nullptr);

  // The variable list must contain each registration
  // exactly once, regardless of interpreter imports.
  const char* checkVariables = R"py(
import xbmcgui
names = str(xbmcgui.cvar).strip('()').split(', ')
assert len(names) == 248, len(names)
assert len(set(names)) == len(names)
for name in names:
    assert getattr(xbmcgui, name) == getattr(xbmcgui.cvar, name)
)py";

  EXPECT_TRUE(RunPy(checkVariables));

  PyThreadState* first = Py_NewInterpreter();
  ASSERT_NE(first, nullptr);
  EXPECT_TRUE(RunPy(R"py(
import xbmcgui
li = xbmcgui.ListItem('first', '', '', True)
assert li.getLabel() == 'first'
)py"));

  PyObject* firstLink = variableLink();
  EXPECT_NE(firstLink, nullptr);
  EXPECT_NE(firstLink, mainLink);
  EXPECT_TRUE(RunPy(checkVariables));

  PyThreadState_Swap(mainState);
  PyThreadState* second = Py_NewInterpreter();
  ASSERT_NE(second, nullptr);
  EXPECT_TRUE(RunPy(R"py(
import xbmcgui
li = xbmcgui.ListItem('second', '', '', True)
assert li.getLabel() == 'second'
del li
)py"));
  PyObject* secondLink = variableLink();
  EXPECT_NE(secondLink, nullptr);
  EXPECT_NE(secondLink, firstLink);
  EXPECT_NE(secondLink, mainLink);
  EXPECT_TRUE(RunPy(checkVariables));

  Py_EndInterpreter(second);

  PyThreadState_Swap(first);

  EXPECT_EQ(variableLink(), firstLink);
  EXPECT_TRUE(RunPy(checkVariables));
  EXPECT_TRUE(RunPy(R"py(
li2 = xbmcgui.ListItem('again', '', '', True)
assert li2.getLabel() == 'again'
assert type(li2) is type(li)
del li, li2
)py"));
  Py_EndInterpreter(first);

  PyThreadState_Swap(mainState);

  EXPECT_EQ(variableLink(), mainLink);
  EXPECT_TRUE(RunPy(checkVariables));

  EXPECT_TRUE(RunPy(R"py(
import xbmcgui
assert xbmcgui.ListItem('main', '', '', True).getLabel() == 'main'
)py"));
}

// shared types must take process-wide method-cache tags; Player.__init__ consults the metatype first, so base and metatype count too (xbmc/xbmc#29309)

TEST_F(TestPythonBindings, CallbackAdmissionClosesBeforeInterpreterDestruction)
{
  ASSERT_TRUE(s_pythonUp);
  ASSERT_TRUE(s_mainImportOk);

  using XBMCAddon::AddonClass;
  using XBMCAddon::AddonCallback;
  using XBMCAddon::Callback;
  using XBMCAddon::SetLanguageHookGuard;
  using XBMCAddon::Python::PythonLanguageHook;

  class Target final : public AddonCallback
  {
  public:
    Target() = default;
  };

  struct Counts
  {
    int retired{0};
    int executed{0};
  };

  class CallbackProbe final : public Callback
  {
  public:
    CallbackProbe(AddonClass* obj, Counts& counts)
      : Callback(obj), m_counts(counts)
    {
    }

    ~CallbackProbe() override
    {
      ++m_counts.retired;
    }

    void executeCallback() override
    {
      ++m_counts.executed;
    }

  private:
    Counts& m_counts;
  };

  Counts counts;

  PyThreadState* mainState = PyThreadState_Get();

  PyThreadState* sub = Py_NewInterpreter();
  ASSERT_NE(sub, nullptr);

  AddonClass::Ref<PythonLanguageHook> hook(
      new PythonLanguageHook(sub->interp));

  hook->RegisterMe();

  AddonClass::Ref<Target> target;

  {
    SetLanguageHookGuard guard(hook.get());
    target = new Target;
  }

  hook->RegisterAddonClassInstance(target.get());

  // Use the actual Python callback handler and current
  // CPython thread state, not the controlled registry fixture.
  target->invokeCallback(
      new CallbackProbe(target.get(), counts));

  hook->MakePendingCalls();

  EXPECT_EQ(counts.executed, 1);
  EXPECT_EQ(counts.retired, 1);

  target->invokeCallback(
      new CallbackProbe(target.get(), counts));

  hook->CloseCallbackAdmission();

  EXPECT_EQ(counts.executed, 1);
  EXPECT_EQ(counts.retired, 2);

  EXPECT_EQ(
      PythonLanguageHook::GetIfExists(sub->interp).get(),
      hook.get());

  EXPECT_TRUE(
      hook->HasRegisteredAddonClassInstance(target.get()));

  target->invokeCallback(
      new CallbackProbe(target.get(), counts));

  EXPECT_EQ(counts.retired, 3);

  hook->MakePendingCalls();

  EXPECT_EQ(counts.executed, 1);

  // Registered-object cleanup remains legal while closed.
  hook->UnregisterAddonClassInstance(target.get());

  EXPECT_FALSE(
      hook->HasRegisteredAddonClassInstance(target.get()));

  // Keep the closed hook registered across interpreter
  // destruction, matching the production teardown sequence.
  Py_EndInterpreter(sub);

  hook->UnregisterMe();

  PyThreadState_Swap(mainState);

  // The native target deliberately outlives the interpreter.
  // Its handler must reject late publication without touching
  // the destroyed CPython thread state.
  target->invokeCallback(
      new CallbackProbe(target.get(), counts));

  EXPECT_EQ(counts.retired, 4);
  EXPECT_EQ(counts.executed, 1);

  target.reset();
  hook.reset();

  EXPECT_TRUE(RunPy("assert 1 + 1 == 2\n"));
}


namespace
{
class MonitorWaitHook final : public XBMCAddon::Python::PythonLanguageHook
{
public:
  explicit MonitorWaitHook(PyInterpreterState* interpreter) : PythonLanguageHook(interpreter) {}

  void RegisterMonitorCallback(XBMCAddon::xbmc::Monitor*) override {}
  void UnregisterMonitorCallback(XBMCAddon::xbmc::Monitor*) override {}

  void DelayedCallOpen() override
  {
    ++opens;
    PythonLanguageHook::DelayedCallOpen();
    blocked.Set();
  }

  void DelayedCallClose() override
  {
    PythonLanguageHook::DelayedCallClose();
    ++closes;
  }

  unsigned int opens{0};
  unsigned int closes{0};
  CEvent blocked{true};
};

class MonitorWaitTarget final : public XBMCAddon::xbmc::Monitor
{
public:
  void onSettingsChanged() override
  {
    EXPECT_EQ(PyThreadState_Get(), expectedThread);
    ++callbacks;
    if (abortOnCallback)
      AbortNotify();
  }

  PyThreadState* expectedThread{nullptr};
  unsigned int callbacks{0};
  bool abortOnCallback{true};
};

// All objects and their handlers are retired before ending the interpreter.
class MonitorWaitContext
{
public:
  MonitorWaitContext() : parent(PyThreadState_Get()), state(Py_NewInterpreter())
  {
    if (!state)
      return;
    hook = new MonitorWaitHook(state->interp);
    hook->RegisterMe();
    XBMCAddon::SetLanguageHookGuard guard(hook.get());
    monitor = new MonitorWaitTarget;
    monitor->expectedThread = state;
    hook->RegisterAddonClassInstance(monitor.get());
  }

  ~MonitorWaitContext()
  {
    if (!state)
      return;
    hook->CloseCallbackAdmission();
    hook->UnregisterAddonClassInstance(monitor.get());
    monitor.reset();
    Py_EndInterpreter(state);
    hook->UnregisterMe();
    PyThreadState_Swap(parent);
    hook.reset();
  }

  PyThreadState* parent;
  PyThreadState* state;
  XBMCAddon::AddonClass::Ref<MonitorWaitHook> hook;
  XBMCAddon::AddonClass::Ref<MonitorWaitTarget> monitor;
};
} // namespace

TEST_F(TestPythonBindings, MonitorIdleWaitReleasesLanguageLockOnce)
{
  ASSERT_TRUE(s_pythonUp);
  MonitorWaitContext context;
  ASSERT_NE(context.state, nullptr);
  const auto start = std::chrono::steady_clock::now();
  EXPECT_FALSE(context.monitor->waitForAbort(0.25));
  EXPECT_GE(std::chrono::steady_clock::now() - start, std::chrono::milliseconds(250));
  EXPECT_EQ(context.hook->opens, 1u);
  EXPECT_EQ(context.hook->closes, 1u);
  EXPECT_EQ(context.monitor->callbacks, 0u);
}

TEST_F(TestPythonBindings, MonitorAlreadyAbortedDoesNotEnterLanguageWait)
{
  ASSERT_TRUE(s_pythonUp);
  MonitorWaitContext context;
  ASSERT_NE(context.state, nullptr);
  context.monitor->OnSettingsChanged();
  context.monitor->AbortNotify();
  EXPECT_TRUE(context.monitor->waitForAbort(-1));
  EXPECT_EQ(context.hook->opens, 0u);
  EXPECT_EQ(context.hook->closes, 0u);
  EXPECT_EQ(context.monitor->callbacks, 0u);
}

TEST_F(TestPythonBindings, MonitorQueuedCallbackServicesBeforeBlockingAgain)
{
  ASSERT_TRUE(s_pythonUp);
  MonitorWaitContext context;
  ASSERT_NE(context.state, nullptr);
  context.monitor->OnSettingsChanged();
  EXPECT_TRUE(context.monitor->waitForAbort(2));
  EXPECT_EQ(context.monitor->callbacks, 1u);
  EXPECT_EQ(context.hook->opens, 1u);
  EXPECT_EQ(context.hook->closes, 1u);
}

TEST_F(TestPythonBindings, MonitorPublicationWakesWaitOnOwningThread)
{
  ASSERT_TRUE(s_pythonUp);
  MonitorWaitContext context;
  ASSERT_NE(context.state, nullptr);
  std::thread producer([&context] {
    if (context.hook->blocked.Wait(std::chrono::seconds(2)))
      context.monitor->OnSettingsChanged();
  });
  const bool aborted = context.monitor->waitForAbort(2);
  producer.join();
  EXPECT_TRUE(aborted);
  EXPECT_EQ(context.monitor->callbacks, 1u);
  EXPECT_EQ(context.hook->opens, 1u);
  EXPECT_EQ(context.hook->closes, 1u);
}

TEST_F(TestPythonBindings, MonitorAbortWakesWithoutCallbackPublication)
{
  ASSERT_TRUE(s_pythonUp);
  MonitorWaitContext context;
  ASSERT_NE(context.state, nullptr);
  std::thread producer([&context] {
    if (context.hook->blocked.Wait(std::chrono::seconds(2)))
      context.monitor->AbortNotify();
  });
  const bool aborted = context.monitor->waitForAbort(2);
  producer.join();
  EXPECT_TRUE(aborted);
  EXPECT_EQ(context.monitor->callbacks, 0u);
  EXPECT_EQ(context.hook->opens, 1u);
  EXPECT_EQ(context.hook->closes, 1u);
}

TEST_F(TestPythonBindings, MonitorIgnoresCallbacksForOtherThreadStates)
{
  ASSERT_TRUE(s_pythonUp);
  MonitorWaitContext context;
  ASSERT_NE(context.state, nullptr);
  auto* other = PyThreadState_New(context.state->interp);
  ASSERT_NE(other, nullptr);
  PyThreadState_Swap(other);
  XBMCAddon::AddonClass::Ref<MonitorWaitTarget> target;
  {
    XBMCAddon::SetLanguageHookGuard guard(context.hook.get());
    target = new MonitorWaitTarget;
  }
  target->expectedThread = other;
  context.hook->RegisterAddonClassInstance(target.get());
  target->OnSettingsChanged();
  PyThreadState_Swap(context.state);
  EXPECT_FALSE(context.monitor->waitForAbort(0.25));
  EXPECT_EQ(context.hook->opens, 1u);
  EXPECT_EQ(context.hook->closes, 1u);
  EXPECT_EQ(target->callbacks, 0u);
  PyThreadState_Swap(other);
  context.hook->MakePendingCalls();
  EXPECT_EQ(target->callbacks, 1u);
  context.hook->UnregisterAddonClassInstance(target.get());
  target.reset();
  PyThreadState_Clear(other);
  PyThreadState_Swap(context.state);
  PyThreadState_Delete(other);
}

TEST_F(TestPythonBindings, MonitorStaleCallbackDoesNotRearmWait)
{
  ASSERT_TRUE(s_pythonUp);
  MonitorWaitContext context;
  ASSERT_NE(context.state, nullptr);
  context.hook->UnregisterAddonClassInstance(context.monitor.get());
  context.monitor->OnSettingsChanged();
  EXPECT_FALSE(context.monitor->waitForAbort(0.25));
  EXPECT_EQ(context.hook->opens, 2u);
  EXPECT_EQ(context.hook->closes, 2u);
  EXPECT_EQ(context.monitor->callbacks, 0u);
  context.hook->RegisterAddonClassInstance(context.monitor.get());
}

namespace
{
// Use the real Python hook, callback queue and GIL boundaries. A test-only
// shutdown watchdog bounds failures without introducing production polling.
class ModalEventProbe
{
public:
  explicit ModalEventProbe(MonitorWaitContext& context) : m_context(context) {}

  bool Run()
  {
    return m_context.hook->WaitForModal(action, shutdown, [this] {
      return active.load() && !m_context.monitor->abortRequested();
    });
  }

  template<typename Notify>
  void RunWithNotification(Notify notify)
  {
    std::thread producer([&] {
      XbmcThreads::CEventGroup ready{&m_context.hook->blocked, &finished};
      if (ready.wait(std::chrono::seconds(2)) == &m_context.hook->blocked)
        notify();
      if (!finished.Wait(std::chrono::seconds(2)))
      {
        timedOut = true;
        shutdown.Set();
        action.Set();
      }
    });
    const bool handled = Run();
    finished.Set();
    producer.join();
    EXPECT_TRUE(handled);
    EXPECT_FALSE(timedOut.load());
    EXPECT_EQ(m_context.hook->opens, m_context.hook->closes);
  }

  void Close()
  {
    active = false;
    action.Set();
  }

  CEvent action;
  CEvent shutdown{true};
  CEvent finished{true};
  std::atomic<bool> active{true};
  std::atomic<bool> timedOut{false};

private:
  MonitorWaitContext& m_context;
};
} // namespace

TEST_F(TestPythonBindings, ModalEventQueuedCallbackClosesWithoutLanguageWait)
{
  ASSERT_TRUE(s_pythonUp);
  MonitorWaitContext context;
  ASSERT_NE(context.state, nullptr);
  ModalEventProbe modal(context);
  context.monitor->OnSettingsChanged();
  // Bound even a failure to dispatch a preexisting callback.
  modal.RunWithNotification([] {});
  EXPECT_EQ(context.monitor->callbacks, 1u);
  EXPECT_EQ(context.hook->opens, 0u);
}

TEST_F(TestPythonBindings, ModalEventCallbackPublicationWakesOwningThread)
{
  ASSERT_TRUE(s_pythonUp);
  MonitorWaitContext context;
  ASSERT_NE(context.state, nullptr);
  ModalEventProbe modal(context);
  modal.RunWithNotification([&] { context.monitor->OnSettingsChanged(); });
  EXPECT_EQ(context.monitor->callbacks, 1u);
  EXPECT_EQ(context.hook->opens, 1u);
}

TEST_F(TestPythonBindings, ModalEventIdleWaitDoesNotPoll)
{
  ASSERT_TRUE(s_pythonUp);
  MonitorWaitContext context;
  ASSERT_NE(context.state, nullptr);
  ModalEventProbe modal(context);
  modal.RunWithNotification([&] {
    std::this_thread::sleep_for(std::chrono::milliseconds(350));
    modal.Close();
  });
  EXPECT_EQ(context.monitor->callbacks, 0u);
  EXPECT_EQ(context.hook->opens, 1u);
}

TEST_F(TestPythonBindings, ModalEventShutdownBeforeWaitIsLatched)
{
  ASSERT_TRUE(s_pythonUp);
  MonitorWaitContext context;
  ASSERT_NE(context.state, nullptr);
  ModalEventProbe modal(context);
  context.monitor->OnSettingsChanged();
  modal.shutdown.Set();
  modal.RunWithNotification([] {});
  EXPECT_EQ(context.monitor->callbacks, 0u);
  EXPECT_EQ(context.hook->opens, 0u);
}

TEST_F(TestPythonBindings, ModalEventShutdownWakesIdleWait)
{
  ASSERT_TRUE(s_pythonUp);
  MonitorWaitContext context;
  ASSERT_NE(context.state, nullptr);
  ModalEventProbe modal(context);
  modal.RunWithNotification([&] { modal.shutdown.Set(); });
  EXPECT_EQ(context.monitor->callbacks, 0u);
  EXPECT_EQ(context.hook->opens, 1u);
  EXPECT_TRUE(modal.shutdown.Signaled());
}

TEST_F(TestPythonBindings, ModalEventTerminationBeforeWaitIsLatched)
{
  ASSERT_TRUE(s_pythonUp);
  MonitorWaitContext context;
  ASSERT_NE(context.state, nullptr);
  ModalEventProbe modal(context);
  ASSERT_TRUE(XBMCAddon::Python::PythonLanguageHook::NotifyModalTermination(context.state->interp));
  context.monitor->OnSettingsChanged();
  modal.RunWithNotification([] {});
  EXPECT_EQ(context.monitor->callbacks, 0u);
  EXPECT_EQ(context.hook->opens, 0u);
}

TEST_F(TestPythonBindings, ModalEventTerminationWakesRegisteredInterpreter)
{
  ASSERT_TRUE(s_pythonUp);
  MonitorWaitContext context;
  ASSERT_NE(context.state, nullptr);
  ModalEventProbe modal(context);
  auto* interp = context.state->interp;
  bool delivered = false;
  modal.RunWithNotification([&] {
    delivered = XBMCAddon::Python::PythonLanguageHook::NotifyModalTermination(interp);
  });
  EXPECT_TRUE(delivered);
  EXPECT_EQ(context.monitor->callbacks, 0u);
  EXPECT_EQ(context.hook->opens, 1u);
}

TEST_F(TestPythonBindings, ModalEventCallbackRetirementWakesIdleWait)
{
  ASSERT_TRUE(s_pythonUp);
  MonitorWaitContext context;
  ASSERT_NE(context.state, nullptr);
  ModalEventProbe modal(context);
  modal.RunWithNotification([&] { context.hook->CloseCallbackAdmission(); });
  EXPECT_FALSE(context.hook->IsCallbackAdmissionOpen());
  EXPECT_EQ(context.hook->opens, 1u);
}

TEST_F(TestPythonBindings, ModalEventIgnoresOtherThreadAndInterpreterTermination)
{
  ASSERT_TRUE(s_pythonUp);
  MonitorWaitContext context;
  ASSERT_NE(context.state, nullptr);
  auto* other = PyThreadState_New(context.state->interp);
  ASSERT_NE(other, nullptr);
  PyThreadState_Swap(other);
  XBMCAddon::AddonClass::Ref<MonitorWaitTarget> target;
  {
    XBMCAddon::SetLanguageHookGuard guard(context.hook.get());
    target = new MonitorWaitTarget;
  }
  target->expectedThread = other;
  context.hook->RegisterAddonClassInstance(target.get());
  PyThreadState_Swap(context.state);

  auto* foreign = Py_NewInterpreter();
  // Restore the owning state even if interpreter creation fails.
  if (!foreign)
  {
    PyThreadState_Swap(other);
    context.hook->UnregisterAddonClassInstance(target.get());
    target.reset();
    PyThreadState_Clear(other);
    PyThreadState_Swap(context.state);
    PyThreadState_Delete(other);
    FAIL() << "Could not create foreign interpreter";
    return;
  }
  XBMCAddon::AddonClass::Ref<MonitorWaitHook> foreignHook(new MonitorWaitHook(foreign->interp));
  foreignHook->RegisterMe();
  auto* foreignInterp = foreign->interp;
  PyThreadState_Swap(context.state);

  ModalEventProbe modal(context);
  bool delivered = false;
  bool premature = false;
  modal.RunWithNotification([&] {
    target->OnSettingsChanged();
    delivered = XBMCAddon::Python::PythonLanguageHook::NotifyModalTermination(foreignInterp);
    std::this_thread::sleep_for(std::chrono::milliseconds(150));
    premature = modal.finished.Signaled();
    modal.Close();
  });
  EXPECT_TRUE(delivered);
  EXPECT_FALSE(premature);
  EXPECT_FALSE(modal.active.load());
  EXPECT_EQ(context.hook->opens, 1u);
  EXPECT_EQ(target->callbacks, 0u);

  PyThreadState_Swap(other);
  context.hook->MakePendingCalls();
  EXPECT_EQ(target->callbacks, 1u);
  context.hook->UnregisterAddonClassInstance(target.get());
  target.reset();
  PyThreadState_Clear(other);
  PyThreadState_Swap(context.state);
  PyThreadState_Delete(other);

  PyThreadState_Swap(foreign);
  foreignHook->CloseCallbackAdmission();
  Py_EndInterpreter(foreign);
  foreignHook->UnregisterMe();
  PyThreadState_Swap(context.state);
  foreignHook.reset();
}

TEST_F(TestPythonBindings, ModalEventStaleCallbackDoesNotRearmWait)
{
  ASSERT_TRUE(s_pythonUp);
  MonitorWaitContext context;
  ASSERT_NE(context.state, nullptr);
  ModalEventProbe modal(context);
  context.hook->UnregisterAddonClassInstance(context.monitor.get());
  context.monitor->OnSettingsChanged();
  modal.RunWithNotification([&] {
    std::this_thread::sleep_for(std::chrono::milliseconds(350));
    modal.Close();
  });
  EXPECT_EQ(context.monitor->callbacks, 0u);
  EXPECT_LE(context.hook->opens, 2u);
  EXPECT_GE(context.hook->opens, 1u);
  context.hook->RegisterAddonClassInstance(context.monitor.get());
}


// Exercise the actual xbmc.sleep entry point with the managed language hook.
TEST_F(TestPythonBindings, SleepIdleReleasesLanguageLockOnce)
{
  ASSERT_TRUE(s_pythonUp);
  MonitorWaitContext context;
  ASSERT_NE(context.state, nullptr);
  XBMCAddon::SetLanguageHookGuard guard(context.hook.get());
  const auto start = std::chrono::steady_clock::now();
  XBMCAddon::xbmc::sleep(350);
  EXPECT_GE(std::chrono::steady_clock::now() - start, std::chrono::milliseconds(350));
  EXPECT_EQ(context.hook->opens, 1u);
  EXPECT_EQ(context.hook->closes, 1u);
  EXPECT_EQ(context.monitor->callbacks, 0u);
}

TEST_F(TestPythonBindings, SleepNonpositiveDoesNotEnterLanguageWait)
{
  ASSERT_TRUE(s_pythonUp);
  MonitorWaitContext context;
  ASSERT_NE(context.state, nullptr);
  XBMCAddon::SetLanguageHookGuard guard(context.hook.get());
  XBMCAddon::xbmc::sleep(0);
  XBMCAddon::xbmc::sleep(-1);
  EXPECT_EQ(context.hook->opens, 0u);
  EXPECT_EQ(context.hook->closes, 0u);
}

TEST_F(TestPythonBindings, SleepQueuedCallbackPreservesDeadline)
{
  ASSERT_TRUE(s_pythonUp);
  MonitorWaitContext context;
  ASSERT_NE(context.state, nullptr);
  context.monitor->abortOnCallback = false;
  context.monitor->OnSettingsChanged();
  // Callback construction consumes a prepared TLS hook; install it only
  // at the actual module entry, as the generated Python binding does.
  XBMCAddon::SetLanguageHookGuard guard(context.hook.get());
  ASSERT_EQ(XBMCAddon::LanguageHook::GetLanguageHook(), context.hook.get());
  const auto start = std::chrono::steady_clock::now();
  XBMCAddon::xbmc::sleep(350);
  EXPECT_GE(std::chrono::steady_clock::now() - start, std::chrono::milliseconds(350));
  EXPECT_EQ(context.monitor->callbacks, 1u);
  EXPECT_EQ(context.hook->opens, 2u);
  EXPECT_EQ(context.hook->closes, 2u);
}

TEST_F(TestPythonBindings, SleepCallbackPublicationWakesOwningThread)
{
  ASSERT_TRUE(s_pythonUp);
  MonitorWaitContext context;
  ASSERT_NE(context.state, nullptr);
  XBMCAddon::SetLanguageHookGuard guard(context.hook.get());
  context.monitor->abortOnCallback = false;
  std::thread producer([&] {
    if (context.hook->blocked.Wait(std::chrono::seconds(2)))
      context.monitor->OnSettingsChanged();
  });
  const auto start = std::chrono::steady_clock::now();
  XBMCAddon::xbmc::sleep(700);
  producer.join();
  EXPECT_GE(std::chrono::steady_clock::now() - start, std::chrono::milliseconds(700));
  EXPECT_EQ(context.monitor->callbacks, 1u);
  EXPECT_EQ(context.hook->opens, 2u);
  EXPECT_EQ(context.hook->closes, 2u);
}

TEST_F(TestPythonBindings, SleepTerminationBeforeWaitIsLatched)
{
  ASSERT_TRUE(s_pythonUp);
  MonitorWaitContext context;
  ASSERT_NE(context.state, nullptr);
  ASSERT_TRUE(XBMCAddon::Python::PythonLanguageHook::NotifyModalTermination(context.state->interp));
  context.monitor->OnSettingsChanged();
  // Callback construction consumes a prepared TLS hook; install it only
  // at the actual module entry, as the generated Python binding does.
  XBMCAddon::SetLanguageHookGuard guard(context.hook.get());
  ASSERT_EQ(XBMCAddon::LanguageHook::GetLanguageHook(), context.hook.get());
  const auto start = std::chrono::steady_clock::now();
  XBMCAddon::xbmc::sleep(2000);
  EXPECT_LT(std::chrono::steady_clock::now() - start, std::chrono::milliseconds(1800));
  EXPECT_EQ(context.hook->opens, 0u);
  EXPECT_EQ(context.hook->closes, 0u);
  EXPECT_EQ(context.monitor->callbacks, 0u);
}

TEST_F(TestPythonBindings, SleepTerminationWakesRegisteredInterpreter)
{
  ASSERT_TRUE(s_pythonUp);
  MonitorWaitContext context;
  ASSERT_NE(context.state, nullptr);
  XBMCAddon::SetLanguageHookGuard guard(context.hook.get());
  auto* interp = context.state->interp;
  bool delivered = false;
  std::thread producer([&] {
    if (context.hook->blocked.Wait(std::chrono::seconds(2)))
      delivered = XBMCAddon::Python::PythonLanguageHook::NotifyModalTermination(interp);
  });
  const auto start = std::chrono::steady_clock::now();
  XBMCAddon::xbmc::sleep(2000);
  const auto elapsed = std::chrono::steady_clock::now() - start;
  producer.join();
  EXPECT_TRUE(delivered);
  EXPECT_LT(elapsed, std::chrono::milliseconds(1800));
  EXPECT_EQ(context.hook->opens, 1u);
  EXPECT_EQ(context.hook->closes, 1u);
  EXPECT_EQ(context.monitor->callbacks, 0u);
}

TEST_F(TestPythonBindings, SleepStaleCallbackDoesNotRearmWait)
{
  ASSERT_TRUE(s_pythonUp);
  MonitorWaitContext context;
  ASSERT_NE(context.state, nullptr);
  context.hook->UnregisterAddonClassInstance(context.monitor.get());
  context.monitor->OnSettingsChanged();
  // Callback construction consumes a prepared TLS hook; install it only
  // at the actual module entry, as the generated Python binding does.
  XBMCAddon::SetLanguageHookGuard guard(context.hook.get());
  ASSERT_EQ(XBMCAddon::LanguageHook::GetLanguageHook(), context.hook.get());
  XBMCAddon::xbmc::sleep(350);
  EXPECT_EQ(context.monitor->callbacks, 0u);
  EXPECT_EQ(context.hook->opens, 2u);
  EXPECT_EQ(context.hook->closes, 2u);
  context.hook->RegisterAddonClassInstance(context.monitor.get());
}

TEST_F(TestPythonBindings, SleepRetirementWakesIdleWait)
{
  ASSERT_TRUE(s_pythonUp);
  MonitorWaitContext context;
  ASSERT_NE(context.state, nullptr);
  XBMCAddon::SetLanguageHookGuard guard(context.hook.get());
  std::thread producer([&] {
    if (context.hook->blocked.Wait(std::chrono::seconds(2)))
      context.hook->CloseCallbackAdmission();
  });
  const auto start = std::chrono::steady_clock::now();
  XBMCAddon::xbmc::sleep(2000);
  const auto elapsed = std::chrono::steady_clock::now() - start;
  producer.join();
  EXPECT_FALSE(context.hook->IsCallbackAdmissionOpen());
  EXPECT_LT(elapsed, std::chrono::milliseconds(1800));
  EXPECT_EQ(context.hook->opens, 1u);
  EXPECT_EQ(context.hook->closes, 1u);
}


TEST_F(TestPythonBindings, SleepBindingUsesManagedWait)
{
  ASSERT_TRUE(s_pythonUp);
  ASSERT_TRUE(s_mainImportOk);
  MonitorWaitContext context;
  ASSERT_NE(context.state, nullptr);
  EXPECT_TRUE(RunPy("import xbmc\nxbmc.sleep(350)\n"));
  EXPECT_EQ(context.hook->opens, 1u);
  EXPECT_EQ(context.hook->closes, 1u);
}

TEST_F(TestPythonBindings, SleepIgnoresCallbacksForOtherThreadStates)
{
  ASSERT_TRUE(s_pythonUp);
  MonitorWaitContext context;
  ASSERT_NE(context.state, nullptr);
  auto* other = PyThreadState_New(context.state->interp);
  ASSERT_NE(other, nullptr);
  PyThreadState_Swap(other);
  XBMCAddon::AddonClass::Ref<MonitorWaitTarget> target;
  {
    XBMCAddon::SetLanguageHookGuard guard(context.hook.get());
    target = new MonitorWaitTarget;
  }
  target->expectedThread = other;
  context.hook->RegisterAddonClassInstance(target.get());
  target->OnSettingsChanged();
  PyThreadState_Swap(context.state);
  {
    XBMCAddon::SetLanguageHookGuard guard(context.hook.get());
    XBMCAddon::xbmc::sleep(350);
  }
  EXPECT_EQ(context.hook->opens, 1u);
  EXPECT_EQ(context.hook->closes, 1u);
  EXPECT_EQ(target->callbacks, 0u);
  PyThreadState_Swap(other);
  context.hook->MakePendingCalls();
  EXPECT_EQ(target->callbacks, 1u);
  context.hook->UnregisterAddonClassInstance(target.get());
  target.reset();
  PyThreadState_Clear(other);
  PyThreadState_Swap(context.state);
  PyThreadState_Delete(other);
}

TEST_F(TestPythonBindings, StopRequestRecordsIntentAndRetiresTemporaryState)
{
  ASSERT_TRUE(s_pythonUp);
  ASSERT_TRUE(s_mainImportOk);

  // A request arriving before interpreter publication must
  // retain stop intent for the later script admission check.
  CAddonPythonInvoker early(nullptr);

  early.RequestStop();
  EXPECT_TRUE(early.IsStopping());

  CTestPythonInvokerAccess::MarkScriptDone(early);
  EXPECT_FALSE(early.IsReusable());

  CAddonPythonInvoker normal(nullptr);
  CTestPythonInvokerAccess::MarkScriptDone(normal);
  EXPECT_TRUE(normal.IsReusable());

  CAddonPythonInvoker invoker(nullptr);

  PyThreadState* mainState = PyThreadState_Get();
  PyThreadState* sub = Py_NewInterpreter();

  ASSERT_NE(sub, nullptr);

  CTestPythonInvokerAccess::Install(invoker, sub);

  // External stop callers begin without the GIL.
  PyEval_SaveThread();

  std::thread requester([&]
  {
    invoker.RequestStop();
    invoker.RequestStop();
  });

  requester.join();

  EXPECT_TRUE(invoker.IsStopping());
  EXPECT_EQ(invoker.GetState(), InvokerStateStopping);

  EXPECT_EQ(
      CTestPythonInvokerAccess::ActiveOperations(invoker), 0u);

  CTestPythonInvokerAccess::Close(invoker);

  bool lateRan = false;

  EXPECT_TRUE(CTestPythonInvokerAccess::Run(
      invoker, [&](PyThreadState*) { lateRan = true; }));

  EXPECT_FALSE(lateRan);

  PyEval_RestoreThread(sub);
  Py_EndInterpreter(sub);
  PyThreadState_Swap(mainState);

  CTestPythonInvokerAccess::Clear(invoker);

  EXPECT_TRUE(RunPy("assert 1 + 1 == 2\n"));
}

TEST_F(TestPythonBindings, StopRetirementWaitsForAdmittedTemporaryState)
{
  ASSERT_TRUE(s_pythonUp);
  ASSERT_TRUE(s_mainImportOk);

  CAddonPythonInvoker invoker(nullptr);

  PyThreadState* mainState = PyThreadState_Get();
  PyThreadState* sub = Py_NewInterpreter();

  ASSERT_NE(sub, nullptr);

  CTestPythonInvokerAccess::Install(invoker, sub);

  std::promise<PyThreadState*> entered;
  std::promise<void> release;

  auto enteredFuture = entered.get_future();
  auto releaseFuture = release.get_future();

  std::atomic<bool> operationSucceeded{false};
  std::atomic<bool> retirementReturned{false};

  PyEval_SaveThread();

  std::thread notifier([&]
  {
    operationSucceeded.store(
        CTestPythonInvokerAccess::Run(
            invoker,
            [&](PyThreadState*)
            {
              // Keep the actual temporary Python state alive,
              // but allow the retirement caller to run.
              PyThreadState* saved = PyEval_SaveThread();

              entered.set_value(saved);
              releaseFuture.wait();

              PyEval_RestoreThread(saved);
            }));
  });

  const bool operationEntered =
      enteredFuture.wait_for(std::chrono::seconds(5)) ==
      std::future_status::ready;

  EXPECT_TRUE(operationEntered);

  if (operationEntered)
  {
    PyThreadState* first = enteredFuture.get();

    // Admit a second stop operation while the first still
    // owns its real CPython thread state.
    bool checked = false;

    EXPECT_TRUE(CTestPythonInvokerAccess::Run(
        invoker,
        [&](PyThreadState* second)
        {
          EXPECT_NE(first, second);

          EXPECT_TRUE(CTestPythonInvokerAccess::IsStopThreadState(
              invoker, first));

          EXPECT_TRUE(CTestPythonInvokerAccess::IsStopThreadState(
              invoker, second));

          EXPECT_FALSE(CTestPythonInvokerAccess::IsStopThreadState(
              invoker, sub));

          checked = true;
        }));

    EXPECT_TRUE(checked);
    EXPECT_EQ(
        CTestPythonInvokerAccess::ActiveOperations(invoker), 1u);
  }

  std::thread retirement([&]
  {
    CTestPythonInvokerAccess::Close(invoker);
    retirementReturned.store(true);
  });

  const bool admissionClosed =
      CTestPythonInvokerAccess::WaitForClosure(invoker);

  EXPECT_TRUE(admissionClosed);

  if (operationEntered && admissionClosed)
  {
    // Retirement cannot complete while the admitted stop
    // operation still owns its temporary Python state.
    EXPECT_FALSE(retirementReturned.load());

    EXPECT_EQ(
        CTestPythonInvokerAccess::ActiveOperations(invoker), 1u);

    bool lateRan = false;

    EXPECT_TRUE(CTestPythonInvokerAccess::Run(
        invoker, [&](PyThreadState*) { lateRan = true; }));

    EXPECT_FALSE(lateRan);
  }

  // Unconditionally release and join both worker threads,
  // including when a preceding expectation failed.
  release.set_value();

  notifier.join();
  retirement.join();

  EXPECT_TRUE(operationSucceeded.load());
  EXPECT_TRUE(retirementReturned.load());

  EXPECT_EQ(
      CTestPythonInvokerAccess::ActiveOperations(invoker), 0u);

  PyEval_RestoreThread(sub);
  Py_EndInterpreter(sub);
  PyThreadState_Swap(mainState);

  CTestPythonInvokerAccess::Clear(invoker);

  EXPECT_TRUE(RunPy("assert 1 + 1 == 2\n"));
}


TEST_F(TestPythonBindings, ExceptionalExecutionSettlesBeforeInterpreterRetirement)
{
  ASSERT_TRUE(s_pythonUp);
  ASSERT_TRUE(s_mainImportOk);

  class ThrowingInvoker final : public CAddonPythonInvoker
  {
  public:
    ThrowingInvoker() : CAddonPythonInvoker(nullptr) {}

  protected:
    void executeScript(FILE* fp,
                       const std::string&,
                       PyObject*) override
    {
      // This controlled override consumes the file instead
      // of passing ownership to PyRun_FileExFlags.
      fclose(fp);

      // Leave actual script-owned thread work outstanding.
      EXPECT_TRUE(RunPy(
          "import threading, time\n"
          "completed = False\n"
          "def worker():\n"
          "    global completed\n"
          "    time.sleep(0.03)\n"
          "    completed = True\n"
          "threading.Thread(target=worker).start()\n"));

      throw std::runtime_error("controlled execution failure");
    }

    void onError(const std::string&,
                 const std::string&,
                 const std::string&) override
    {
      // The regression runs without a GUI. Also verify that
      // a second exception during reporting converges on
      // ordinary interpreter settlement.
      throw std::runtime_error("controlled reporting failure");
    }
  };

  const std::string path = CSpecialProtocol::TranslatePath(
      "special://temp/python-exception-retirement.py");

  {
    std::ofstream file(path);
    ASSERT_TRUE(file.good());
    file << "pass\n";
  }

  PyThreadState* main = PyThreadState_Get();

  PyThreadState* parent = PyThreadState_New(main->interp);
  ASSERT_NE(parent, nullptr);

  PyThreadState_Swap(parent);

  PyThreadState* sub = Py_NewInterpreter();
  ASSERT_NE(sub, nullptr);

  using XBMCAddon::AddonClass;
  using XBMCAddon::Python::PythonLanguageHook;

  AddonClass::Ref<PythonLanguageHook> hook(
      new PythonLanguageHook(sub->interp));

  hook->RegisterMe();

  ThrowingInvoker invoker;

  CTestPythonInvokerAccess::InstallExecution(
      invoker, parent, sub, hook.get());

  // Match the normal execution owner's entry contract.
  PyEval_SaveThread();

  EXPECT_TRUE(
      CTestPythonInvokerAccess::ExecutePrepared(invoker, path));

  EXPECT_EQ(invoker.GetState(), InvokerStateFailed);
  EXPECT_FALSE(invoker.IsReusable());

  // If exceptional execution retained the GIL, this
  // acquisition would fail or hang. The CTest timeout
  // bounds that failure in the isolated test process.
  PyEval_RestoreThread(sub);

  EXPECT_TRUE(RunPy("assert completed is True\n"));

  EXPECT_EQ(
      PyInterpreterState_ThreadHead(sub->interp), sub);

  EXPECT_EQ(PyThreadState_Next(sub), nullptr);

  PyEval_SaveThread();

  // Use the real production interpreter retirement path.
  CTestPythonInvokerAccess::Retire(invoker);

  EXPECT_FALSE(hook->IsCallbackAdmissionOpen());

  EXPECT_EQ(
      CTestPythonInvokerAccess::ActiveOperations(invoker), 0u);

  // Retirement consumed the temporary parent state and
  // released the GIL. The original main state is intact.
  PyEval_RestoreThread(main);

  EXPECT_TRUE(RunPy("assert 1 + 1 == 2\n"));

  hook.reset();
  std::remove(path.c_str());
}


TEST_F(TestPythonBindings, SwigCyclicReferencesRetire)
{
  ASSERT_TRUE(s_pythonUp);
  ASSERT_TRUE(s_mainImportOk);

  using XBMCAddon::AddonClass;
  using XBMCAddon::Python::PythonLanguageHook;

  PyThreadState* main = PyThreadState_Get();
  PyThreadState* parent = PyThreadState_New(main->interp);

  ASSERT_NE(parent, nullptr);

  PyThreadState_Swap(parent);

  PyThreadState* sub = Py_NewInterpreter();

  ASSERT_NE(sub, nullptr);

  AddonClass::Ref<PythonLanguageHook> hook(
      new PythonLanguageHook(sub->interp));

  hook->RegisterMe();

  CAddonPythonInvoker invoker(nullptr);

  CTestPythonInvokerAccess::InstallExecution(
      invoker, parent, sub, hook.get());

  const auto registered = [&]()
  {
    std::unique_lock lock(*hook.get());
    return hook->GetRegisteredAddonClasses().size();
  };

  // Control: ordinary reference-counted destruction.
  EXPECT_TRUE(RunPy(R"py(
import xbmcgui
import gc
import sys
import types
import weakref

gc.disable()

item = xbmcgui.ListItem('control', '', '', True)
del item
gc.collect()
)py"));

  EXPECT_EQ(registered(), 0u)
      << "Ordinary wrapper destruction failed";

  // Control: cycles through ordinary Python objects,
  // without a reference back from the native wrapper.
  EXPECT_TRUE(RunPy(R"py(
module = types.ModuleType('cycle_control')
module.item = xbmcgui.ListItem('module cycle', '', '', True)
module.cycle = module
del module
gc.collect()
)py"));

  EXPECT_EQ(registered(), 0u)
      << "Ordinary Python module cycle was not collected";

  // A direct cycle through the native instance dictionary.
  EXPECT_TRUE(RunPy(R"py(
item = xbmcgui.ListItem('direct cycle', '', '', True)
print('GC direct wrapper tracked:', gc.is_tracked(item), flush=True)

direct_ref = weakref.ref(item)
item.__dict__['cycle'] = item

del item
gc.collect()

print('GC direct wrapper survived:',
      direct_ref() is not None, flush=True)
assert direct_ref() is None
)py"));

  EXPECT_EQ(registered(), 0u)
      << "Direct SWIG dictionary cycle was not collected";

  // Break any surviving controlled cycle explicitly, so
  // the next diagnostic is independent.
  EXPECT_TRUE(RunPy(R"py(
survivor = direct_ref()
if survivor is not None:
    survivor.__dict__.pop('cycle', None)
del survivor, direct_ref
gc.collect()
)py"));

  EXPECT_EQ(registered(), 0u)
      << "Direct cycle cleanup failed";

  // A Python subclass of a native SWIG type.
  EXPECT_TRUE(RunPy(R"py(
class Item(xbmcgui.ListItem):
    pass

item = Item('subclass cycle', '', '', True)
print('GC subclass tracked:', gc.is_tracked(item), flush=True)

subclass_ref = weakref.ref(item)
item.__dict__['cycle'] = item

del item
gc.collect()

print('GC subclass survived:',
      subclass_ref() is not None, flush=True)
assert subclass_ref() is None
)py"));

  EXPECT_EQ(registered(), 0u)
      << "SWIG subclass dictionary cycle was not collected";

  EXPECT_TRUE(RunPy(R"py(
survivor = subclass_ref()
if survivor is not None:
    survivor.__dict__.pop('cycle', None)
del survivor, subclass_ref
gc.collect()
)py"));

  EXPECT_EQ(registered(), 0u)
      << "Subclass cycle cleanup failed";

  // Returned native values must use the same GC allocation
  // and retirement contract as directly constructed values.
  EXPECT_TRUE(RunPy(R"py(
import xbmc

li = xbmcgui.ListItem('returned object', '', '', True)
tag = li.getVideoInfoTag()
tag.setCast([xbmc.Actor('first'), xbmc.Actor('second')])
actors = tag.getActors()

assert len(actors) == 2
assert all(gc.is_tracked(actor) for actor in actors)

returned_refs = [weakref.ref(actor) for actor in actors]

for actor in actors:
    actor.__dict__['cycle'] = actor

del actor, actors, tag, li
gc.collect()

assert all(ref() is None for ref in returned_refs)
del returned_refs
)py"));

  EXPECT_EQ(registered(), 0u)
      << "Returned native wrapper cycles were not collected";

  // Leave a module-owned object for the actual production
  // interpreter retirement mechanism, rather than manually
  // unregistering it in the test.
  EXPECT_TRUE(RunPy(R"py(
module = types.ModuleType('retirement_probe')
module.item = xbmcgui.ListItem('retirement', '', '', True)
module.item.__dict__['cycle'] = module
module.cycle = module
sys.modules['retirement_probe'] = module
del module
gc.enable()
)py"));

  EXPECT_EQ(registered(), 1u);

  PyEval_SaveThread();

  CTestPythonInvokerAccess::Retire(invoker);

  EXPECT_FALSE(hook->IsCallbackAdmissionOpen());

  EXPECT_EQ(registered(), 0u)
      << "Production interpreter retirement retained objects";

  PyEval_RestoreThread(main);

  EXPECT_TRUE(RunPy("assert 1 + 1 == 2\n"));

  hook.reset();
}


TEST_F(TestPythonBindings, SharedTypeOwnershipSurvivesModuleReimport)
{
#if PY_VERSION_HEX < 0x030C0000
  GTEST_SKIP() << "interpreter-owned SWIG heap types require Python 3.12+";
#else
  ASSERT_TRUE(s_pythonUp);
  ASSERT_TRUE(s_mainImportOk);
  PyThreadState* mainState = PyThreadState_Get();

  PyObject* state = PyInterpreterState_GetDict(PyInterpreterState_Get());
  ASSERT_NE(state, nullptr);
  PyObject* owner = PyDict_GetItemString(state, "kodi.swig.shared_types");
  ASSERT_NE(owner, nullptr);
  ASSERT_TRUE(PyList_CheckExact(owner));
  const Py_ssize_t count = PyList_Size(owner);
  EXPECT_GE(count, 42);

  const auto addonType = []() -> PyObject*
  {
    PyObject* module = PyImport_ImportModule("xbmcaddon");
    if (!module)
      return nullptr;
    // The interpreter's module dict owns the imported module.
    PyObject* type = PyDict_GetItemString(PyModule_GetDict(module), "Addon");
    Py_DECREF(module);
    return type;
  };

  PyObject* mainType = addonType();
  ASSERT_NE(mainType, nullptr);
  bool owned = false;
  for (Py_ssize_t i = 0; i < count; ++i)
    owned |= PyList_GET_ITEM(owner, i) == mainType;
  EXPECT_TRUE(owned);

  // Drop ordinary module ownership and collect, while keeping only the
  // interpreter-wide owner. Reimport must reuse the same native type.
  ASSERT_TRUE(RunPy("import sys, gc\n"
                    "globals().pop('xbmcaddon', None)\n"
                    "sys.modules.pop('xbmcaddon', None)\n"
                    "gc.collect()\n"));
  EXPECT_EQ(addonType(), mainType);
  EXPECT_EQ(PyList_Size(owner), count);

  PyThreadState* sub = Py_NewInterpreter();
  ASSERT_NE(sub, nullptr);
  EXPECT_EQ(addonType(), mainType);
  Py_EndInterpreter(sub);
  PyThreadState_Swap(mainState);

  EXPECT_EQ(addonType(), mainType);
  EXPECT_EQ(PyList_Size(owner), count);
#endif
}


TEST_F(TestPythonBindings, SharedTypesImmutable)
{
#if PY_VERSION_HEX < 0x030A0000
  GTEST_SKIP() << "Py_TPFLAGS_IMMUTABLETYPE is 3.10+";
#else
  if (!s_pythonUp)
    GTEST_SKIP() << "python runtime not initialized";
  ASSERT_TRUE(s_mainImportOk);
  PyThreadState* mainState = PyThreadState_Get();

  PyThreadState* sub = Py_NewInterpreter();
  ASSERT_NE(sub, nullptr);
  EXPECT_TRUE(RunPy(R"py(
import xbmc, xbmcgui
IMMUTABLE = 1 << 8
for cls in (xbmc.Player, xbmc.Monitor, xbmcgui.WindowXMLDialog):
    for t in (type(cls), *cls.__mro__):
        assert t.__flags__ & IMMUTABLE, t
)py"));
  Py_EndInterpreter(sub);
  PyThreadState_Swap(mainState);
#endif
}

} // namespace
