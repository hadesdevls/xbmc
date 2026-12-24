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
#include <optional>
#include <string>
#include <string_view>
#include <vector>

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

  static bool Can(); //!< whether what is on the screen is drawn by Hades: nothing can be measured elsewhere
  //! Opens the guide, or its window if it was open. The application thread. \param first CGuide::Run()
  bool Open(std::optional<Pressed> first = std::nullopt);
  bool IsOpen() const;
  //! What is seen now (CLOSED if it is not open); any thread
  State Now() const;
  static Sheet InWords(const State& state);
  bool Do(const Pressed& pressed, unsigned int screen);

  //! What a page says while the guide is closed: its first screen, that is not opened for it. The application thread
  Sheet Offer() const;
  //! ... and what is pressed there: what needs nobody at the TV is done, and the rest opens the guide
  bool Begin(const Pressed& pressed);
  std::vector<std::string> Plugged() const; //!< the meters that there are, for people; any thread
  unsigned int Changes() const { return m_changes; } //!< another number where Offer(), or one of its files, is another

  /*!
   * \name What there is of the guide with the files of calibration (any thread): the corrections of a meter that somebody
   *        gives (.ccss, .ccmx), and its reports (.txt)
   */
  //!@{
  static std::vector<std::string> Corrections();
  static std::vector<std::string> Reports();
  static std::string Report(const std::string& name); //!< its text; empty: there is none
  //! `name`: the one that it came with, and then the one that it has. Empty, or "read", "many", "write"
  std::string GiveCorrection(std::string& name, std::string_view text);
  bool Remove(const std::string& name);
  //!@}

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
  void Poke(); //!< the guide, if it is open, looks again

  mutable std::mutex m_lock; //!< of m_run and m_names
  std::shared_ptr<Run> m_run;
  std::vector<std::string> m_names; //!< Plugged()
  std::atomic<unsigned int> m_changes{0};
  std::atomic<bool> m_stopping{false};
  std::atomic<bool> m_covered{false};
  std::atomic<bool> m_moving{false}; //!< its window is closed by the guide, that opens it again
  std::atomic<bool> m_ours{false}; //!< what plays is the video of the guide
  // (the thread of the USB devices)
  MetersInUsb m_plugged;
  bool m_looked = false;
};

} // namespace KODI::WINDOWING::GBM::MEASURE
