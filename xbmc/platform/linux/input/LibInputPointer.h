/*
 *  Copyright (C) 2005-2018 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "LibInputPointerAxis.h"

#include <libinput.h>

struct pos
{
  int X;
  int Y;
};

class CLibInputPointer
{
public:
  CLibInputPointer() = default;
  ~CLibInputPointer() = default;

  void ProcessButton(libinput_event_pointer *e);
  void ProcessMotion(libinput_event_pointer *e);
  void ProcessMotionAbsolute(libinput_event_pointer *e);
  void ProcessAxis(libinput_event_pointer *e);

private:
  struct pos m_pos = { 0, 0 };
  // (Hades: the fraction of a pixel of each report, carried to the next one)
  CPointerAxis m_axisX;
  CPointerAxis m_axisY;
};
