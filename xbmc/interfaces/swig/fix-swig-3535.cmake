# Rewrites SWIG-generated wrapper code to survive concurrent sub-interpreters
# (swig/swig#3535): as generated, every interpreter re-creates the builtin
# types and repoints the process-wide clientdata, so two live
# sub-interpreters corrupt each other. Each of the three rewrites below
# creates its object once per process and reuses it.

cmake_policy(SET CMP0007 NEW)

# Patched pattern verified against these exact releases only
set(_verified 4.5.0 4.5.1)
list(FIND _verified "${SWIG_VERSION}" _idx)
if(_idx EQUAL -1)
  message(FATAL_ERROR "fix-swig-3535.cmake: SWIG ${SWIG_VERSION} is unverified. "
                      "Re-verify the pattern, then add the version to _verified.")
endif()

file(READ "${FILE}" _content)

string(FIND "${_content}" "_clientdata.pytype) {" _already)
if(NOT _already EQUAL -1)
  return()
endif()

# rewrite #1: create each builtin type once per process and reuse it forever,
# as the Groovy bindings' static types did; re-creating per interpreter leaves
# clientdata.pytype pointing into whichever interpreter imported last
#
# BEFORE:
#   builtin_pytype = SwigPyBuiltin__XBMCAddon__xbmcvfs__File_type_create(metatype, builtin_bases, d);
#   if(!builtin_pytype) {
#     return -1;
#   }
#   SwigPyBuiltin__XBMCAddon__xbmcvfs__File_clientdata.pytype = builtin_pytype;
#
# AFTER:
#   if (SwigPyBuiltin__XBMCAddon__xbmcvfs__File_clientdata.pytype) {
#     SWIG_Py_DECREF(d);
#     builtin_pytype = SwigPyBuiltin__XBMCAddon__xbmcvfs__File_clientdata.pytype;
#   } else {
#   builtin_pytype = SwigPyBuiltin__XBMCAddon__xbmcvfs__File_type_create(metatype, builtin_bases, d);
#   if(!builtin_pytype) {
#     return -1;
#   }
#   SwigPyBuiltin__XBMCAddon__xbmcvfs__File_clientdata.pytype = builtin_pytype;
#   KodiSwig_freeze(builtin_pytype);
#   SWIG_Py_INCREF((PyObject *)builtin_pytype);
#   }
string(REGEX MATCHALL "SWIG_Py_INCREF\\(\\(PyObject \\*\\)builtin_pytype\\)" _increfs "${_content}")
list(LENGTH _increfs _nclasses)
string(REGEX REPLACE
"builtin_pytype = SwigPyBuiltin__([A-Za-z0-9_]+)_type_create\\(metatype, builtin_bases, d\\);\n  if\\(!builtin_pytype\\) {\n    return -1;\n  }\n  SwigPyBuiltin__([A-Za-z0-9_]+)_clientdata\\.pytype = builtin_pytype;"
"if (SwigPyBuiltin__\\1_clientdata.pytype) {
    SWIG_Py_DECREF(d);
    builtin_pytype = SwigPyBuiltin__\\1_clientdata.pytype;
  } else {
  builtin_pytype = SwigPyBuiltin__\\1_type_create(metatype, builtin_bases, d);
  if(!builtin_pytype) {
    return -1;
  }
  SwigPyBuiltin__\\2_clientdata.pytype = builtin_pytype;
  KodiSwig_freeze(builtin_pytype);
  SWIG_Py_INCREF((PyObject *)builtin_pytype);
  }"
_content "${_content}")
string(REGEX MATCHALL "SWIG_Py_INCREF\\(\\(PyObject \\*\\)builtin_pytype\\)" _increfs "${_content}")
list(LENGTH _increfs _nafter)
math(EXPR _expected "${_nclasses} * 2")
if(NOT _nafter EQUAL _expected)
  message(FATAL_ERROR "fix-swig-3535.cmake: type_create rewrite touched ${_nafter} of ${_expected} expected sites in ${FILE}")
endif()

# rewrite #2: create the SwigPyObject base type only when this process has
# none to adopt; unpatched output creates one per interpreter and discards
# all but the first
#
# BEFORE:
#   swigpyobject = SwigPyObject_TypeOnce();
#   SwigPyObject_stype = SWIG_MangledTypeQuery("_p_SwigPyObject");
#   assert(SwigPyObject_stype);
#   cd = (SwigPyClientData*) SwigPyObject_stype->clientdata;
#   if (!cd) {
#     SwigPyObject_stype->clientdata = &SwigPyObject_clientdata;
#     SwigPyObject_clientdata.pytype = swigpyobject;
#   } else if (swigpyobject->tp_basicsize != cd->pytype->tp_basicsize) {
#     PyErr_SetString(PyExc_RuntimeError, "Import error: attempted to load two incompatible swig-generated modules.");
#     return -1;
#   }
#
# AFTER:
#   SwigPyObject_stype = SWIG_MangledTypeQuery("_p_SwigPyObject");
#   assert(SwigPyObject_stype);
#   cd = (SwigPyClientData*) SwigPyObject_stype->clientdata;
#   if (!cd) {
#     swigpyobject = SwigPyObject_TypeOnce();
#     SwigPyObject_stype->clientdata = &SwigPyObject_clientdata;
#     SwigPyObject_clientdata.pytype = swigpyobject;
#   } else {
#     swigpyobject = cd->pytype;
#   }
string(FIND "${_content}" "  swigpyobject = SwigPyObject_TypeOnce();" _pos)
if(_pos EQUAL -1)
  message(FATAL_ERROR "fix-swig-3535.cmake: SwigPyObject creation line not found in ${FILE}")
endif()
string(REPLACE "  swigpyobject = SwigPyObject_TypeOnce();
" "" _content "${_content}")
set(_orig_base "  cd = (SwigPyClientData*) SwigPyObject_stype->clientdata;
  if (!cd) {
    SwigPyObject_stype->clientdata = &SwigPyObject_clientdata;
    SwigPyObject_clientdata.pytype = swigpyobject;
  } else if (swigpyobject->tp_basicsize != cd->pytype->tp_basicsize) {
    PyErr_SetString(PyExc_RuntimeError, \"Import error: attempted to load two incompatible swig-generated modules.\");
    return -1;
  }")
set(_fixed_base "  cd = (SwigPyClientData*) SwigPyObject_stype->clientdata;
  if (!cd) {
    swigpyobject = SwigPyObject_TypeOnce();
    SwigPyObject_stype->clientdata = &SwigPyObject_clientdata;
    SwigPyObject_clientdata.pytype = swigpyobject;
  } else {
    swigpyobject = cd->pytype;
  }")
string(FIND "${_content}" "${_orig_base}" _pos)
if(_pos EQUAL -1)
  message(FATAL_ERROR "fix-swig-3535.cmake: SwigPyObject adoption pattern not found in ${FILE}")
endif()
string(REPLACE "${_orig_base}" "${_fixed_base}" _content "${_content}")

# rewrite #3: create "this" and "thisown" descriptors once per process
# instead of once per interpreter
#
# BEFORE:
#   this_descr = PyDescr_NewGetSet(SwigPyObject_Type(), &this_getset_def);
#   (void)this_descr;
#
# AFTER:
#   static PyObject *this_descr_once = NULL;
#   if (!this_descr_once)
#     this_descr_once = PyDescr_NewGetSet(SwigPyObject_Type(), &this_getset_def);
#   this_descr = this_descr_once;
#   (void)this_descr;
foreach(_d this thisown)
  set(_orig_descr "  ${_d}_descr = PyDescr_NewGetSet(SwigPyObject_Type(), &${_d}_getset_def);
  (void)${_d}_descr;")
  set(_fixed_descr "  static PyObject *${_d}_descr_once = NULL;
  if (!${_d}_descr_once)
    ${_d}_descr_once = PyDescr_NewGetSet(SwigPyObject_Type(), &${_d}_getset_def);
  ${_d}_descr = ${_d}_descr_once;
  (void)${_d}_descr;")
  string(FIND "${_content}" "${_orig_descr}" _pos)
  if(_pos EQUAL -1)
    message(FATAL_ERROR "fix-swig-3535.cmake: ${_d}_descr pattern not found in ${FILE}")
  endif()
  string(REPLACE "${_orig_descr}" "${_fixed_descr}" _content "${_content}")
endforeach()


# Complete CPython cyclic GC participation for native
# wrappers, including their allocation and destruction.
#
# Keep this coupled to the verified SWIG runtime patterns.
function(_kodi_gc_replace old new)
  string(FIND "${_content}" "${old}" _pos)

  if(_pos EQUAL -1)
    message(FATAL_ERROR
      "SWIG GC rewrite pattern missing in ${FILE}: ${old}")
  endif()

  string(LENGTH "${old}" _length)
  math(EXPR _next "${_pos} + ${_length}")
  string(SUBSTRING "${_content}" ${_next} -1 _tail)
  string(FIND "${_tail}" "${old}" _duplicate)

  if(NOT _duplicate EQUAL -1)
    message(FATAL_ERROR
      "SWIG GC rewrite pattern duplicated in ${FILE}: ${old}")
  endif()

  string(REPLACE "${old}" "${new}" _content "${_content}")
  set(_content "${_content}" PARENT_SCOPE)
endfunction()

_kodi_gc_replace(
[===[SWIGRUNTIME void
SwigPyObject_dealloc(PyObject *v)
{]===]
[===[SWIGRUNTIME int
KodiSwig_GCTraverse(PyObject *v, visitproc visit, void *arg)
{
  SwigPyObject *sobj = (SwigPyObject *)v;

  Py_VISIT(sobj->swigdict);
  Py_VISIT(sobj->next);

#if defined(SWIG_HEAPTYPES) && PY_VERSION_HEX >= 0x03090000
  // The heap base implements this visit for its subclasses.
  Py_VISIT((PyObject *)Py_TYPE(v));
#endif

  return 0;
}

SWIGRUNTIME int
KodiSwig_GCClear(PyObject *v)
{
  SwigPyObject *sobj = (SwigPyObject *)v;

  Py_CLEAR(sobj->swigdict);
  Py_CLEAR(sobj->next);

  return 0;
}

SWIGRUNTIME void
KodiSwig_GCFree(PyObject *v)
{
  PyTypeObject *type = Py_TYPE(v);

  type->tp_free(v);

#ifdef SWIG_HEAPTYPES
  // Instance allocation retains its heap type.
  Py_DECREF(type);
#endif
}

SWIGRUNTIME void
SwigPyObject_dealloc(PyObject *v)
{]===]
)

_kodi_gc_replace(
[===[  PyObject *next = sobj->next;
  if (sobj->own == SWIG_POINTER_OWN) {]===]
[===[  PyObject_GC_UnTrack(v);

  if (sobj->weakreflist != NULL)
    PyObject_ClearWeakRefs(v);

  if (sobj->own == SWIG_POINTER_OWN) {]===]
)

_kodi_gc_replace(
[===[  SWIG_Py_XDECREF(next);
  SWIG_Py_XDECREF(sobj->swigdict);
  PyObject_Free(v);]===]
[===[  KodiSwig_GCClear(v);
  KodiSwig_GCFree(v);]===]
)

_kodi_gc_replace(
[===[      Py_TPFLAGS_DEFAULT,                   /* tp_flags */
      SwigPyObject_doc,                     /* tp_doc */
      0,                                    /* tp_traverse */
      0,                                    /* tp_clear */]===]
[===[      Py_TPFLAGS_DEFAULT|Py_TPFLAGS_HAVE_GC, /* tp_flags */
      SwigPyObject_doc,                     /* tp_doc */
      KodiSwig_GCTraverse,                  /* tp_traverse */
      KodiSwig_GCClear,                     /* tp_clear */]===]
)

_kodi_gc_replace(
[===[    { Py_tp_dealloc, (void *)SwigPyObject_dealloc },]===]
[===[    { Py_tp_dealloc, (void *)SwigPyObject_dealloc },
    { Py_tp_traverse, (void *)KodiSwig_GCTraverse },
    { Py_tp_clear, (void *)KodiSwig_GCClear },
    { Py_tp_free, (void *)PyObject_GC_Del },]===]
)

_kodi_gc_replace(
[===[    SWIG_RUNTIME_MODULE ".SwigPyObject",
    sizeof(SwigPyObject),
    0,
    Py_TPFLAGS_DEFAULT|Py_TPFLAGS_BASETYPE,]===]
[===[    SWIG_RUNTIME_MODULE ".SwigPyObject",
    sizeof(SwigPyObject),
    0,
    Py_TPFLAGS_DEFAULT|Py_TPFLAGS_BASETYPE|Py_TPFLAGS_HAVE_GC,]===]
)

_kodi_gc_replace(
[===[PyObject_New(SwigPyObject, SwigPyObject_Type())]===]
[===[PyObject_GC_New(SwigPyObject, SwigPyObject_Type())]===]
)

_kodi_gc_replace(
[===[  }
  return (PyObject *)sobj;
}

/* -----------------------------------------------------------------------------
 * Implements a simple Swig Packed type]===]
[===[    PyObject_GC_Track((PyObject *)sobj);
  }
  return (PyObject *)sobj;
}

/* -----------------------------------------------------------------------------
 * Implements a simple Swig Packed type]===]
)

_kodi_gc_replace(
[===[PyObject_New(SwigPyObject, clientdata->pytype)]===]
[===[PyObject_GC_New(SwigPyObject, clientdata->pytype)]===]
)

_kodi_gc_replace(
[===[      newobj->next = 0;
      return (PyObject*) newobj;]===]
[===[      newobj->next = 0;

      if (!(flags & SWIG_BUILTIN_TP_INIT))
        PyObject_GC_Track((PyObject *)newobj);

      return (PyObject*) newobj;]===]
)

_kodi_gc_replace(
[===[        PyObject *next_self = alloc(clientdata->pytype, 0);
        while (newobj->next)]===]
[===[        PyObject *next_self = alloc(clientdata->pytype, 0);
        if (!next_self)
          return NULL;

        while (newobj->next)]===]
)

_kodi_gc_replace(
[===[  sobj = (SwigPyObject *)a;
  if (sobj->weakreflist != NULL)
    PyObject_ClearWeakRefs(a);
  SWIG_Py_XDECREF(sobj->swigdict);]===]
[===[  sobj = (SwigPyObject *)a;

  PyObject_GC_UnTrack(a);

  if (sobj->weakreflist != NULL)
    PyObject_ClearWeakRefs(a);]===]
)

_kodi_gc_replace(
[===[  if (PyType_IS_GC(Py_TYPE(a))) {
    PyObject_GC_Del(a);
  } else {
    PyObject_Free(a);
  }]===]
[===[  KodiSwig_GCClear(a);
  KodiSwig_GCFree(a);]===]
)


# Complete variable-link instance ownership and reference
# publication. Binding types remain shared; instances do not.

_kodi_gc_replace(
[===[  while (var) {
    swig_globalvar *n = var->next;
    free(var->name);
    free(var);
    var = n;
  }
}]===]
[===[  while (var) {
    swig_globalvar *n = var->next;
    free(var->name);
    free(var);
    var = n;
  }

  PyTypeObject *type = Py_TYPE(o);
  const bool heapType = (type->tp_flags & Py_TPFLAGS_HEAPTYPE) != 0;

  PyObject_Free(o);

  if (heapType)
    Py_DECREF(type);
}]===]
)

_kodi_gc_replace(
[===[  swig_varlinkobject *result = PyObject_New(swig_varlinkobject, SwigVarLink_Type());]===]
[===[  PyTypeObject *type = SwigVarLink_Type();
  if (!type)
    return NULL;

  swig_varlinkobject *result = PyObject_New(swig_varlinkobject, type);]===]
)

set(_kodi_varlink_old
[===[SWIGINTERN void@KODI_SPACE@
SWIG_Python_addvarlink(PyObject *p, const char *name, PyObject *(*get_attr)(void), int (*set_attr)(PyObject *p)) {
  swig_varlinkobject *v = (swig_varlinkobject *) p;
  swig_globalvar *gv = (swig_globalvar *) malloc(sizeof(swig_globalvar));
  if (gv) {
    size_t size = strlen(name)+1;
    gv->name = (char *)malloc(size);
    if (gv->name) {
      memcpy(gv->name, name, size);
      gv->get_attr = get_attr;
      gv->set_attr = set_attr;
      gv->next = v->vars;
    }
  }
  v->vars = gv;
}]===])
string(REPLACE "@KODI_SPACE@" " " _kodi_varlink_old "${_kodi_varlink_old}")
_kodi_gc_replace(
"${_kodi_varlink_old}"
[===[SWIGINTERN int
SWIG_Python_addvarlink(PyObject *p, const char *name, PyObject *(*get_attr)(void), int (*set_attr)(PyObject *p)) {
  swig_varlinkobject *v = (swig_varlinkobject *) p;
  swig_globalvar *gv = (swig_globalvar *) malloc(sizeof(swig_globalvar));

  if (!gv) {
    PyErr_NoMemory();
    return -1;
  }

  size_t size = strlen(name)+1;
  gv->name = (char *)malloc(size);

  if (!gv->name) {
    free(gv);
    PyErr_NoMemory();
    return -1;
  }

  memcpy(gv->name, name, size);
  gv->get_attr = get_attr;
  gv->set_attr = set_attr;
  gv->next = v->vars;
  v->vars = gv;

  return 0;
}]===]
)


get_filename_component(_kodi_binding_name "${FILE}" NAME)

if(_kodi_binding_name STREQUAL "AddonModuleXbmcgui.i.cpp")

_kodi_gc_replace(
[===[  globals = SWIG_globals();
  if (!globals) {
    PyErr_SetString(PyExc_TypeError, "Failure to create SWIG globals.");
    return -1;
  }
  PyDict_SetItemString(md, "cvar", globals);]===]
[===[  globals = SWIG_newvarlink();
  if (!globals)
    return -1;

  const int kodiGlobalsResult = PyDict_SetItemString(md, "cvar", globals);
  Py_DECREF(globals);

  if (kodiGlobalsResult != 0)
    return -1;

  // The module dictionary now owns the variable-link instance.
  // The local pointer borrows that ownership during initialisation.]===]
)


string(REGEX MATCHALL "SWIG_addvarlink\\(globals," _kodi_registrations "${_content}")
list(LENGTH _kodi_registrations _kodi_registration_count)

string(REGEX MATCHALL "PyObject_GetAttrString\\(globals," _kodi_publications "${_content}")
list(LENGTH _kodi_publications _kodi_publication_count)

if(NOT _kodi_registration_count EQUAL 248 OR
   NOT _kodi_publication_count EQUAL _kodi_registration_count)
  message(FATAL_ERROR "Unexpected SWIG GUI variable publication inventory")
endif()

string(REGEX REPLACE
[===[  SWIG_addvarlink\(globals, ([^
]+)\);]===]
[===[  if (SWIG_addvarlink(globals, \1) != 0)
    return -1;]===]
_content "${_content}")

string(REGEX REPLACE
[===[  PyDict_SetItemString\(md, "([A-Za-z0-9_]+)", PyObject_GetAttrString\(globals, "([A-Za-z0-9_]+)"\)\);]===]
[===[  {
    PyObject *value = PyObject_GetAttrString(globals, "\2");
    if (!value)
      return -1;

    const int result = PyDict_SetItemString(md, "\1", value);
    Py_DECREF(value);

    if (result != 0)
      return -1;
  }]===]
_content "${_content}")

string(FIND "${_content}" "  SWIG_addvarlink(globals," _kodi_unchecked)
if(NOT _kodi_unchecked EQUAL -1)
  message(FATAL_ERROR "Unchecked SWIG variable registration remains")
endif()

endif()


# Opt-in Python ownership trace. This header precedes the generated runtime,
# since the ordinary user include block is emitted after SwigPyObject.
_kodi_gc_replace(
[===[#include <stdio.h>
#include <stdlib.h>]===]
[===[#include <stdio.h>
#include <stdlib.h>
#include "interfaces/python/PythonFlightRecorder.h"]===]
)

_kodi_gc_replace(
[===[  SwigPyObject *sobj = (SwigPyObject *) v;
  PyObject_GC_UnTrack(v);]===]
[===[  SwigPyObject *sobj = (SwigPyObject *) v;
  KODI::PYTHON::FLIGHT::Detail(KODI::PYTHON::FLIGHT::Event::WrapperDestroy,
      KODI::PYTHON::FLIGHT::Encoded(v), KODI::PYTHON::FLIGHT::Encoded(sobj->ptr), 0, sobj->own);
  PyObject_GC_UnTrack(v);]===]
)
_kodi_gc_replace(
[===[  Py_CLEAR(sobj->swigdict);
  Py_CLEAR(sobj->next);]===]
[===[  KODI::PYTHON::FLIGHT::Detail(KODI::PYTHON::FLIGHT::Event::WrapperClear,
      KODI::PYTHON::FLIGHT::Encoded(v));
  Py_CLEAR(sobj->swigdict);
  Py_CLEAR(sobj->next);]===]
)
_kodi_gc_replace(
[===[    PyObject_GC_Track((PyObject *)sobj);]===]
[===[    PyObject_GC_Track((PyObject *)sobj);
    KODI::PYTHON::FLIGHT::Detail(KODI::PYTHON::FLIGHT::Event::WrapperCreate,
        KODI::PYTHON::FLIGHT::Encoded(sobj), KODI::PYTHON::FLIGHT::Encoded(sobj->ptr), 0, sobj->own);]===]
)
string(REPLACE
[===[  KodiSwig_freeze(builtin_pytype);]===]
[===[  KODI::PYTHON::FLIGHT::Detail(KODI::PYTHON::FLIGHT::Event::TypeCreate,
      KODI::PYTHON::FLIGHT::Encoded(builtin_pytype), 0, 0, 0, builtin_pytype->tp_name);
  KodiSwig_freeze(builtin_pytype);]===]
_content "${_content}")
string(REGEX REPLACE
[===[    builtin_pytype = (SwigPyBuiltin__[A-Za-z0-9_]+_clientdata.pytype);]===]
[===[    builtin_pytype = \1;
    KODI::PYTHON::FLIGHT::Detail(KODI::PYTHON::FLIGHT::Event::TypeReuse,
        KODI::PYTHON::FLIGHT::Encoded(builtin_pytype), 0, 0, 0, builtin_pytype->tp_name);]===]
_content "${_content}")


# Bind heap type ownership to the main interpreter instead of an unbounded
# static reference. SWIG_LINK_RUNTIME has no Python capsule owner.
set(_kodi_old_create
[===[  PyTypeObject *pytype = (PyTypeObject *)PyType_FromSpecWithBases(&spec, tuple_bases);
  if (pytype) {
    if (PyDict_Merge(pytype->tp_dict, dict, 1) == 0) {
      SwigPyBuiltin_SetMetaType(pytype, type);
      PyType_Modified(pytype);
    } else {
      pytype = 0;
    }
  }
  Py_DECREF(dict);
  return pytype;]===])
set(_kodi_new_create
[===[  if (!tuple_bases) {
    Py_DECREF(dict);
    return NULL;
  }
#if PY_VERSION_HEX >= 0x030C0000
  PyTypeObject *pytype = (PyTypeObject *)PyType_FromMetaclass(type, NULL, &spec, tuple_bases);
#else
  PyTypeObject *pytype = (PyTypeObject *)PyType_FromSpecWithBases(&spec, tuple_bases);
#endif
  Py_DECREF(tuple_bases);
  if (pytype) {
    if (PyDict_Merge(pytype->tp_dict, dict, 1) == 0) {
#if PY_VERSION_HEX < 0x030C0000
      SwigPyBuiltin_SetMetaType(pytype, type);
#endif
      PyType_Modified(pytype);
    } else {
      Py_DECREF((PyObject *)pytype);
      pytype = NULL;
    }
  }
  Py_DECREF(dict);
  return pytype;]===])

string(REGEX MATCHALL "PyType_FromSpecWithBases\\(&spec, tuple_bases\\)" _kodi_create_sites "${_content}")
list(LENGTH _kodi_create_sites _kodi_create_count)
if(NOT _kodi_create_count EQUAL _nclasses)
  message(FATAL_ERROR "Unexpected SWIG heap-type creation inventory in ${FILE}")
endif()
string(REPLACE "${_kodi_old_create}" "${_kodi_new_create}" _content "${_content}")
string(FIND "${_content}" "${_kodi_old_create}" _kodi_old_left)
string(REGEX MATCHALL "PyType_FromMetaclass\\(type, NULL, &spec, tuple_bases\\)" _kodi_new_sites "${_content}")
list(LENGTH _kodi_new_sites _kodi_new_count)
if(NOT _kodi_old_left EQUAL -1 OR NOT _kodi_new_count EQUAL _nclasses)
  message(FATAL_ERROR "Incomplete SWIG heap-type creation rewrite in ${FILE}")
endif()

_kodi_gc_replace(
[===[#include <stdio.h>
#include <stdlib.h>
#include "interfaces/python/PythonFlightRecorder.h"]===]
[===[#include <stdio.h>
#include <stdlib.h>
#include "interfaces/python/PythonFlightRecorder.h"
#if PY_VERSION_HEX >= 0x030C0000
int KodiSwig_RetainSharedType(PyTypeObject* type);
#endif]===])

_kodi_gc_replace(
[===[  tuple = PyTuple_New(base_count);
  for (i = 0; i < base_count; ++i) {]===]
[===[  tuple = PyTuple_New(base_count);
  if (!tuple)
    return NULL;
  for (i = 0; i < base_count; ++i) {]===])

# Publish the borrowed clientdata pointer only after the interpreter
# has accepted the owning reference. Preserve the legacy static path.
string(REGEX REPLACE
[===[  (SwigPyBuiltin__[A-Za-z0-9_]+_clientdata.pytype) = builtin_pytype;]===]
[===[#if defined(SWIG_HEAPTYPES) && PY_VERSION_HEX >= 0x030C0000
  if (KodiSwig_RetainSharedType(builtin_pytype) != 0) {
    Py_DECREF((PyObject *)builtin_pytype);
    return -1;
  }
#endif
  \1 = builtin_pytype;]===]
_content "${_content}")

string(REPLACE
[===[  KodiSwig_freeze(builtin_pytype);
  SWIG_Py_INCREF((PyObject *)builtin_pytype);
  }]===]
[===[  KodiSwig_freeze(builtin_pytype);
#if defined(SWIG_HEAPTYPES) && PY_VERSION_HEX >= 0x030C0000
  // The interpreter owner now holds the type; clientdata borrows it.
  Py_DECREF((PyObject *)builtin_pytype);
#else
  SWIG_Py_INCREF((PyObject *)builtin_pytype);
#endif
  }]===]
_content "${_content}")

string(REGEX MATCHALL "KodiSwig_RetainSharedType\\(builtin_pytype\\)" _kodi_retain_sites "${_content}")
list(LENGTH _kodi_retain_sites _kodi_retain_count)
string(REGEX MATCHALL "The interpreter owner now holds the type" _kodi_release_sites "${_content}")
list(LENGTH _kodi_release_sites _kodi_release_count)
if(NOT _kodi_retain_count EQUAL _nclasses OR NOT _kodi_release_count EQUAL _nclasses)
  message(FATAL_ERROR "Incomplete SWIG shared type ownership rewrite in ${FILE}")
endif()

set(_kodi_static_bases_old
[===[  tuple_bases = SwigPyBuiltin_InitBases(bases);
  pytype->tp_base = bases[0];]===])
set(_kodi_static_bases_new
[===[  tuple_bases = SwigPyBuiltin_InitBases(bases);
  if (!tuple_bases)
    return NULL;
  pytype->tp_base = bases[0];]===])
string(REPLACE "${_kodi_static_bases_old}" "${_kodi_static_bases_new}" _content "${_content}")


file(WRITE "${FILE}" "${_content}")
