/*
 *  Copyright (C) 2026 Hades
 *  This file is part of LibreELEC Hades. It is not in Kodi as Team Kodi publishes it.
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include <Python.h>

namespace KODI::PYTHON
{
/*!
 * \brief Sets the resolution delay of the name lookups of the interpreter that holds the GIL:
 * _socket._hades_resolution_delay of LibreELEC's Python (Python3-9927), in milliseconds.
 *
 * 50, the default of that patch: a lookup of a name for both families does not wait for an IPv6
 * answer that never comes. 0: names are looked up as Python itself does, with one call of
 * getaddrinfo(). Each interpreter has a _socket module of its own, so only this one changes, and
 * the socket module that an add-on imports afterwards takes it. On a Python without that patch
 * the value is set and nothing reads it.
 *
 * \return false, with no Python error left, when _socket cannot be imported or the value cannot be
 * set
 */
inline bool SetResolutionDelay(long milliseconds)
{
  PyObject* module = PyImport_ImportModule("_socket");
  PyObject* value = module ? PyLong_FromLong(milliseconds) : nullptr;
  const bool set = value && PyObject_SetAttrString(module, "_hades_resolution_delay", value) == 0;
  Py_XDECREF(value);
  Py_XDECREF(module);
  if (!set)
    PyErr_Clear();
  return set;
}
} // namespace KODI::PYTHON
