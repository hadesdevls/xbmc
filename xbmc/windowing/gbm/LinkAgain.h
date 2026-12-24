/*
 *  Copyright (C) 2026 Hades
 *  This file is part of LibreELEC Hades. It is not in Kodi as Team Kodi publishes it.
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include <chrono>
#include <cstdint>

namespace KODI::WINDOWING::GBM::LINK_AGAIN
{

/*!
 * \brief Hades: the signal sent to the display again because somebody asks for it
 *        (ACTION_RESEND_SIGNAL), with what plays: the output off for OFF and on again, as when the
 *        cable is unplugged and plugged back.
 *
 * Issue #78: an AV receiver between the PC and the TV gave no picture after one change of mode in
 * many, while the driver and Kodi saw nothing wrong, and only another change of mode brought it
 * back. Nothing on the PC can tell that from a picture that is there, so who sees it asks for it.
 * Any driver stops its link while its output is off, HDMI or DisplayPort, so this is done with the
 * output alone, the same way with every graphics card.
 *
 * Native Dolby Vision, and HDR that goes over its transport, end and begin again around it, as for
 * a display that lost the link (HOTPLUG_RELINK::CNativeRelink): the output is off for OFF as they
 * leave (LeaveOff()), and for OFF again as they enter (EntryOff()), because that entry is the
 * signal that the display has to take in the end.
 *
 * Pure: a test runs it on the host (link_again_test.cpp). What it orders is done by
 * CWinSystemGbmGLESContext::LookForLinkAgain(), on the thread that draws, as everything here.
 */

//! The output is off for this long. 300 ms brought the picture of the receiver of issue #28 back
//! every time, and the off and on of a change of mode, some tens, only now and then
constexpr std::chrono::milliseconds OFF{500};
//! Two changes of the output are this far apart (as HOTPLUG_RELINK::REENTER_MS: two in a row have
//! hung the display engine of NVKMS)
constexpr int64_t APART_MS = 2000;
//! A request waits this long at most for what else is changing the output
constexpr int64_t WAIT_MS = 15000;
//! A request this soon after one that was done is that one: a key that is held asks again and again
constexpr int64_t SAME_MS = 3000;
//! Native output that enters this long after it left for a request enters with the output off first
constexpr int64_t ENTRY_MS = 30000;

//! The clock of the requests, in ms
inline int64_t NowMs()
{
  return std::chrono::duration_cast<std::chrono::milliseconds>(
             std::chrono::steady_clock::now().time_since_epoch())
      .count();
}

//! The output now
struct Facts
{
  bool on{false}; //!< it is meant to be on (not a display put to sleep)
  bool busy{false}; //!< a change of mode or of what the output carries is on its way
  bool native{false}; //!< native Dolby Vision, or HDR over its transport, has it
  int64_t sinceChangeMs{-1}; //!< since it was last set up; negative: never
};

enum class Step
{
  NOTHING, //!< nobody asked, or it waits
  ASLEEP, //!< the display sleeps: turning it on sets its link up
  GIVEN_UP, //!< something else was changing the output for WAIT_MS
  ORDINARY, //!< the output is turned off and on now
  NATIVE, //!< native output leaves now, with the output off, and enters again after it
};

class CLinkAgain
{
public:
  //! Somebody asked. \return false where that is the request that was just done, held down
  bool Ask(int64_t nowMs)
  {
    if (m_doneMs >= 0 && nowMs - m_doneMs < SAME_MS)
      return false;
    if (m_askedMs < 0)
      m_askedMs = nowMs;
    return true;
  }
  bool Asked() const { return m_askedMs >= 0; }

  //! What is done in this frame; any step but NOTHING ends the request
  Step Next(const Facts& facts, int64_t nowMs)
  {
    if (!Asked())
      return Step::NOTHING;
    if (!facts.on)
      return End(Step::ASLEEP);
    if (facts.busy || (facts.sinceChangeMs >= 0 && facts.sinceChangeMs < APART_MS))
      return nowMs - m_askedMs < WAIT_MS ? Step::NOTHING : End(Step::GIVEN_UP);
    m_doneMs = nowMs;
    m_leaves = facts.native;
    return End(facts.native ? Step::NATIVE : Step::ORDINARY);
  }

  //! It was done: the request of a key that is still held is counted from here
  void Done(int64_t nowMs) { m_doneMs = nowMs; }

  //! How long the output is off in the commits that give it back to the ordinary signal (0: as
  //! always). Until the driver takes them (Left()): a refusal is asked again
  std::chrono::milliseconds LeaveOff() const
  {
    return m_leaves ? OFF : std::chrono::milliseconds::zero();
  }
  void Left(int64_t nowMs)
  {
    if (m_leaves)
      m_leftMs = nowMs;
    m_leaves = false;
  }

  //! ... and before the commit with which native output enters again; once
  std::chrono::milliseconds EntryOff(int64_t nowMs)
  {
    const bool again = m_leftMs >= 0 && nowMs - m_leftMs < ENTRY_MS;
    m_leftMs = -1;
    return again ? OFF : std::chrono::milliseconds::zero();
  }

private:
  Step End(Step step)
  {
    m_askedMs = -1;
    return step;
  }

  int64_t m_askedMs{-1};
  int64_t m_doneMs{-1};
  bool m_leaves{false};
  int64_t m_leftMs{-1};
};

} // namespace KODI::WINDOWING::GBM::LINK_AGAIN
