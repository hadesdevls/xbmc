/*
 *  Copyright (C) 2018-2024 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

namespace PERIPHERALS
{
/*!
 * \ingroup peripherals
 */
class IEventScannerCallback
{
public:
  virtual ~IEventScannerCallback(void) = default;

  virtual void ProcessEvents(void) = 0;

  /*!
   * \brief Whether ProcessEvents() has anything to poll now
   *
   * Hades: while it has nothing (no joystick of an add-on, no CEC adapter), the event scanner does
   * not poll 60 times a second for nothing, but waits until a device is registered.
   */
  virtual bool HasEventSources(void) = 0;
};
} // namespace PERIPHERALS
