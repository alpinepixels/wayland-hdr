# Python add-ons

Add-ons are small Python programs that run inside Kodi, such as video sources and library services. This chapter explains how Kodi runs them, keeps track of what they own, and cleans up after them.

This chapter covers:

- interpreters and runs, and why they're tracked separately;
- reusing an interpreter;
- who owns the Kodi objects an add-on uses;
- callbacks;
- waiting without spinning;
- talking to the menus;
- stopping and shutting down;
- recording what add-ons do.

## Interpreters and runs

Each add-on runs in its own Python **interpreter**. It's a separate Python environment, so one add-on can't interfere with another's variables. Each time the add-on is started inside that interpreter is a **run**.

Kodi tracks interpreters and runs separately. Everything an add-on creates or registers is tied to the interpreter and thread it came from. So when a run ends, Kodi knows exactly what belonged to it. Nothing drifts across to another add-on.

## Reusing an interpreter

Starting an interpreter takes time. So when a plugin finishes, Kodi can keep its interpreter for the plugin's next run.

It's only reused if:

- the last run has finished;
- it's the same script and plugin;
- it isn't being stopped.

Otherwise Kodi starts a fresh one and retires the old one. At most one interpreter waits for reuse.

## Who owns the Kodi objects

When an add-on creates a list item, window or player, it gets a Python wrapper around a real Kodi object. The wrapper and the object have to agree on when they're finished with.

- **Counted references.** Each wrapper holds a reference to its Kodi object. The object stays alive while the add-on can reach it, and is released when the add-on lets go.
- **Clear return rules.** Each function that hands an object to Python says whether Python owns it or is only borrowing it. So nothing is released twice, or never.
- **Garbage collection.** Python's garbage collector frees groups of objects that point at each other. Kodi's wrappers take part in this, so those groups don't leak.
- **Batched updates.** Setting lots of properties or artwork on a list item is one update, not one per property.

## Callbacks

Add-ons register callbacks, for example to hear when playback starts. Each callback is tied to its add-on and handler. It's only delivered while that add-on is still running.

When an add-on stops, its waiting callbacks are removed first. So a callback can't fire into an add-on that's gone. And a slow callback can't hold up other add-ons' callbacks.

## Waiting without spinning

Add-ons spend a lot of time waiting: for a dialog to close, for Kodi to quit, or just sleeping.

While an add-on waits, it lets go of Python's lock and goes to sleep. It wakes when the thing it's waiting for happens. It doesn't keep waking up to check. Other add-ons carry on in the meantime.

A few older paths still check every so often. They're used by add-ons that don't go through Kodi's own wait functions.

## Talking to the menus

Add-ons often ask about windows and controls, such as what's focused. Kodi answers without locking the menus where it can. Some questions, and all changes, still need the lock.

Locks are always taken in the same order. That stops an add-on and the menus each waiting for the other.

## Stopping and shutdown

Stopping an add-on happens in a fixed order:

1. It stops accepting new work and callbacks, and its waiting callbacks are removed.
2. Python's garbage collector runs.
3. The interpreter is closed.
4. Kodi clears its own records for that interpreter.
5. Kodi announces the add-on has finished.

At shutdown, every add-on goes through these steps before Python itself is closed. Nothing an add-on owns outlives its interpreter.

## Recording what add-ons do

Python has its own flight recorder, separate from the main one. It records interpreter, run and callback events, and in its deeper mode, memory allocation as well. It can also record how long each call from Python into Kodi takes.

With the collector script:

```bash
KODI_PYTHON_FLIGHT=1 KODI_BUILD=~/kodi-wayland-hdr-build KODI_FLIGHT_SKIP_BUILD=1 ~/kodi-wayland-hdr/tools/vulkan-flight/collect-fedora-wayland.sh --renderer=vulkan
```

| Variable | What it does |
|---|---|
| `KODI_PYTHON_FLIGHT_MODE=lifecycle` | Interpreter, run and callback events only. Lighter. |
| `KODI_PYTHON_FLIGHT_MODE=deep` | Adds memory allocation. The default. |
| `KODI_PYTHON_API_FLIGHT=1` | In lifecycle mode, also times calls into Kodi. |

The analysis tools are `python_lifecycle_analyze.py`, `python_flight_analyze.py` and `python_api_analyze.py` in `tools/vulkan-flight/`. See [Logs and the flight recorder](Kodi-Diagnostics.md) for the main recorder.

## For developers

- Interpreters and runs: `xbmc/interfaces/python/PythonInvoker.cpp`, `XBPython.cpp`, `xbmc/interfaces/generic/ScriptInvocationManager.cpp`.
- Object ownership: `xbmc/interfaces/python/LanguageHook.cpp`, `xbmc/interfaces/legacy/AddonClass.h`, `xbmc/interfaces/swig/`.
- Callbacks: `xbmc/interfaces/legacy/CallbackHandler.cpp`, `xbmc/interfaces/python/CallbackHandler.cpp`.
- Windows and list items: `xbmc/interfaces/legacy/Window.cpp`, `ListItem.cpp`.
- Python recording: `xbmc/interfaces/python/PythonFlightRecorder.cpp`.
- Tests: `xbmc/interfaces/python/test/`.
- Building needs SWIG 4.5.0 or 4.5.1.
