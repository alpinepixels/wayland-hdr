/*
 *  Copyright (C) 2005-2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

//! @todo upstream PR swig/swig#3540 makes Lib/linkruntime.c return this same
//! self-linked sentinel; once the required SWIG release has it, drop this file
//! and compile linkruntime.c against the -external-runtime header instead.

#include <Python.h>

#include "swigpyrun.h"

// self-linked empty ring head; modules attach at init, so under SWIG_LINK_RUNTIME type sharing needs no Python objects and works from any sub-interpreter
static swig_module_info sentinel = {0, 0, &sentinel, 0, 0, 0};

void* SWIG_ReturnGlobalTypeList(void*)
{
  return &sentinel;
}


#if PY_VERSION_HEX >= 0x030C0000
// The linked SWIG table is process-wide, but its Python heap types belong to
// Kodi's single main-interpreter lifetime. Keep the owning references visible
// to CPython; static clientdata entries only borrow these references.
// Main-interpreter preloading is already required by the binding contract.
int KodiSwig_RetainSharedType(PyTypeObject* type)
{
  PyInterpreterState* interpreter = PyInterpreterState_Get();
  if (interpreter != PyInterpreterState_Main())
  {
    PyErr_SetString(PyExc_RuntimeError,
                    "SWIG shared types must be created in the main interpreter");
    return -1;
  }

  PyObject* state = PyInterpreterState_GetDict(interpreter);
  if (!state)
  {
    if (!PyErr_Occurred())
      PyErr_SetString(PyExc_RuntimeError, "No main-interpreter state dictionary");
    return -1;
  }

  PyObject* key = PyUnicode_FromString("kodi.swig.shared_types");
  if (!key)
    return -1;

  PyObject* owner = PyDict_GetItemWithError(state, key);
  if (!owner)
  {
    if (PyErr_Occurred())
    {
      Py_DECREF(key);
      return -1;
    }

    PyObject* list = PyList_New(0);
    if (!list)
    {
      Py_DECREF(key);
      return -1;
    }

    if (PyDict_SetItem(state, key, list) != 0)
    {
      Py_DECREF(list);
      Py_DECREF(key);
      return -1;
    }

    owner = list;
    Py_DECREF(list); // state now owns the list
  }
  Py_DECREF(key);

  if (!PyList_CheckExact(owner))
  {
    PyErr_SetString(PyExc_RuntimeError, "Invalid SWIG shared-type owner");
    return -1;
  }

  // The caller still owns its creation reference; this adds exactly one
  // interpreter-owned reference. CPython retires the list at interpreter clear.
  return PyList_Append(owner, reinterpret_cast<PyObject*>(type));
}
#endif
