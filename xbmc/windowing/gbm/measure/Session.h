/*
 *  Copyright (C) 2026 Hades
 *  This file is part of LibreELEC Hades. It is not in Kodi as Team Kodi publishes it.
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "Guide.h"
#include "GuideWords.h"
#include "Plugged.h"

#include <atomic>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <string_view>

/*!
 * \file
 * \brief Hades: the guide (Guide.h) in the player: its thread, the video that it is measured on, the settings and the
 *        files that it leaves, and its window on the TV (CGUIDialogHadesMeter)
 *
 * There is one guide for the TV and for the page of the phones: whoever opens it finds it where it was. Nothing of it
 * exists while it is closed: neither a thread nor a connection with the meter.
 */
namespace KODI::WINDOWING::GBM::MEASURE
{

class CSession
{
public:
  static CSession& Get();

  //! Opens the guide, or its window if it was open. The application thread. false: this build, or this screen, cannot
  bool Open();
  bool IsOpen() const;
  //! What is seen now (CLOSED if it is not open); any thread
  State Now() const;
  Sheet NowInWords() const;
  bool Do(const Pressed& pressed, unsigned int screen);

  //! The USB devices are others (any thread, one at a time): a meter that was not there is said on the TV, or opens the
  //! guide where nothing is on its way
  void LookAtUsb();

  //! The application stops, or its window was closed by something else (the application thread)
  void Stop();
  void WindowClosed();
  //! Every frame of its window (the application thread): what is over it, and what plays
  void Frame();

  //! What a calibration of this display left in the middle goes back (the application thread, with its settings on)
  static void Recover(const std::string& display);

  //! The codes that some meters ask for, from the file that Debian publishes. Empty, or "bad", "write"
  std::string GiveCodes(std::string_view archive);
  static bool HasCodes();
  bool ForgetCodes();

private:
  class CWorld;
  class CMeter;
  struct Run;

  CSession() = default;
  ~CSession();

  void Follow(); //!< its window is there, or not, as the guide says (the application thread)
  void Later(std::function<void()> what);

  mutable std::mutex m_lock; //!< of m_run
  std::shared_ptr<Run> m_run;
  std::atomic<bool> m_stopping{false};
  std::atomic<bool> m_covered{false};
  std::atomic<bool> m_moving{false}; //!< its window is closed by the guide, that opens it again
  std::atomic<bool> m_ours{false}; //!< what plays is the video of the guide
  // (the thread of the USB devices)
  MetersInUsb m_plugged;
  bool m_looked = false;
};

} // namespace KODI::WINDOWING::GBM::MEASURE
