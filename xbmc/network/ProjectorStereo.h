/*
 *  Copyright (C) 2026 Hades
 *  This file is part of LibreELEC Hades. It is not in Kodi as Team Kodi publishes it.
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

/*!
 * \file
 * \brief Hades: a projector switched to 3D, and back, where the display is told nothing of a 3D picture: the two eyes
 *        go out side by side or one above the other in an ordinary 2D mode (2160p that the display takes in 3D only up to
 *        1080p; a 48 Hz mode that it does not announce), and somebody has to say so to it. What to ask of it and when; the
 *        talk is ProjectorControl.cpp's. No Kodi in it: the tests build it as it is.
 *
 * It is one setting of the projector ("HDMI 2D/3D", Item::STEREO). The documents say two things of every command that
 * matter here: one that is acknowledged may still be ignored, by the state of the projector (3.8), so what was set is
 * read again; and nothing is said of what happens to it when the signal changes. So what it had before is kept, in a
 * file, before anything is sent, and given back when the film ends: also if Kodi ends first, or the PC loses its power
 * (then at the next start). What somebody chose meanwhile, by hand, stays.
 */

#include "ProjectorPolicy.h"

#include <cstdint>
#include <string>
#include <string_view>

namespace PROJECTOR
{

//! How a 3D picture is drawn that the display is told nothing of
enum class UntoldStereo : uint8_t
{
  NONE, //!< no 3D, or one that the display is told of: it switches by itself
  SIDE_BY_SIDE,
  TOP_AND_BOTTOM,
};

//! The value of Item::STEREO for it; "" where there is nothing to say
constexpr std::string_view StereoCode(UntoldStereo stereo)
{
  return stereo == UntoldStereo::SIDE_BY_SIDE ? "3" : stereo == UntoldStereo::TOP_AND_BOTTOM ? "4" : "";
}

//! ... and in the words of the projector's menu, for the log
constexpr std::string_view StereoName(UntoldStereo stereo)
{
  return stereo == UntoldStereo::SIDE_BY_SIDE     ? "Side By Side"
         : stereo == UntoldStereo::TOP_AND_BOTTOM ? "Top and Bottom"
                                                  : "none";
}

//! Whether the projector that is chosen can be switched from here
enum class CanStereo : uint8_t
{
  NO,
  YES,
  UNKNOWN, //!< it was not asked yet
};

//! A value as it was kept in a file: "" where it is none
constexpr std::string_view StereoWord(std::string_view value)
{
  return value == "0" || value == "1" || value == "3" || value == "4" ? value : "";
}

//! Whether a value shows what arrives in 3D whatever the signal says: the menus cannot be read in it
constexpr bool ForcedStereo(std::string_view value)
{
  return value == "3" || value == "4";
}

//! What the projector had before Hades switched it, until that is given back: kept from one start of Kodi to the next
struct StereoHad
{
  std::string value; //!< "" where there is nothing to give back
  std::string address; //!< whose it is

  bool Any() const { return !value.empty(); }
  bool operator==(const StereoHad&) const = default;
};

//! What to do with a projector that says that it has the value now
struct StereoStep
{
  std::string send; //!< "" where nothing is to be sent
  std::string had; //!< what is to be given back from now on, "" for nothing: written before anything is sent
};

/*!
 * \param wanted StereoCode() of what goes out: "" once it is over
 * \param now what the projector says that it has
 * \param had what it had before Hades switched it ("": Hades did not)
 */
inline StereoStep NextStereoStep(std::string_view wanted, const std::string& now, const std::string& had)
{
  if (!wanted.empty())
  {
    // (somebody had it that way: it is theirs, and stays afterwards)
    if (now == wanted)
      return {"", had};
    return {std::string(wanted), had.empty() ? now : had};
  }
  // (2D or Auto already: it went back by itself, or somebody did it by hand)
  if (had.empty() || now == had || !ForcedStereo(now))
    return {"", ""};
  return {had, had};
}

//! What the output needs, once it has lasted as every change does (SIGNAL_SECONDS, its mode too: CSignalFollow)
class CStereoFollow
{
public:
  /*!
   * \param told what goes out was told lately; else what was taken stays
   * \param output the mode of the output (ProjectorFeed.h)
   * \return true: another one was taken
   */
  bool Update(double now, bool told, UntoldStereo stereo, const std::string& output)
  {
    if (!told)
      return false;
    if (stereo != m_seen || output != m_output)
    {
      m_seen = stereo;
      m_output = output;
      m_since = now;
    }
    if (m_seen == m_taken || now - m_since < SIGNAL_SECONDS)
      return false;
    m_taken = m_seen;
    m_done = false;
    m_tries = 0;
    m_at = 0.0;
    return true;
  }
  UntoldStereo Taken() const { return m_taken; }

  /*!
   * \brief Whether the projector is to be asked now
   * \param had there is something to give back
   * \param asked somebody wants to know whether it can be switched
   */
  bool Due(double now, bool had, bool asked) const
  {
    return now >= m_at && (asked || (m_taken == UntoldStereo::NONE ? had : !m_done));
  }
  //! It has what it needs, or it will not
  void Done() { m_done = true; }
  //! It took it and did not do it: once more in a moment. \return false: it was tried enough
  bool Again(double now)
  {
    m_at = now + SETTLE_RETRY_SECONDS;
    return ++m_tries < TRIES;
  }
  void Later(double at) { m_at = at; }
  static constexpr int TRIES = 5;

private:
  UntoldStereo m_seen = UntoldStereo::NONE;
  UntoldStereo m_taken = UntoldStereo::NONE;
  std::string m_output;
  double m_since = 0.0;
  double m_at = 0.0;
  int m_tries = 0;
  bool m_done = false;
};

} // namespace PROJECTOR
