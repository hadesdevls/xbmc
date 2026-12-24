/*
 *  Copyright (C) 2026 Hades
 *  This file is part of LibreELEC Hades. It is not in Kodi as Team Kodi publishes it.
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "DRMMonitorConfirm.h"
#include "DRMOutputChoice.h"
#include "threads/CriticalSection.h"
#include "threads/Thread.h"

#include <atomic>
#include <chrono>
#include <cstdint>
#include <functional>
#include <string>
#include <vector>

namespace KODI
{
namespace WINDOWING
{
namespace GBM
{

/*!
 * \brief Follows the displays that are connected after Kodi has started
 *
 * Kodi chooses its output when it starts (CDRMUtils::OpenDrm()) and stays on it. A TV that is
 * plugged in or turned on later was not there to be chosen: Kodi stayed on the panel of the
 * laptop, or on no display at all, until it was started again by hand.
 *
 * This listens for the hot-plug events of the graphics devices (udev) and, after one, looks at
 * the outputs of all of them the way the start does. When a display has appeared that the start
 * would have chosen over the output in use (DRMOutputChoice.h: only a display that was not there
 * before, and only one that ranks higher), the user is asked, and Kodi moves to it. A question
 * that nobody answers moves Kodi too, when nothing plays: the screen the question is on may be
 * one that nobody sees (a laptop with its lid closed). Where Kodi shows itself on no output, or
 * has put its display to sleep, there is nobody to ask.
 *
 * Hades: Kodi moves while it runs where the display is on an output of the graphics device in use
 * and a start would take that very output (HowToTake()): the way a change of the Monitor setting
 * moves it (CWinSystemGbm::MoveOutputTo(), fail-closed at each step). The interface stays where
 * the user was, and what plays after a "yes" goes on. Where that is not so (another graphics
 * device, Kodi on no output or with its display asleep), or the move cannot be made or is refused,
 * Kodi is started again, which is how a start takes another output, as it always was.
 *
 * An offer of which nothing comes (the question cannot be put now, or it was shown and what
 * came back was no answer to it, or something plays) is made again later, after a new look:
 * the display has to be there still. A question that was shown is not shown more than a few
 * times.
 *
 * It also tells, once, when Kodi is on the panel of the machine itself because nothing is seen
 * on any output for a TV: the first thing to know when the TV stays dark.
 *
 * What is kept out of the way:
 * - nothing is looked at while a video plays or is being opened, nor for a while after one
 *   (an output that is asked reads its display again, which its driver may hold a frame up
 *   for; the end of Dolby Vision sets the output up again), nor before the displays that Kodi
 *   does not use have been turned off (CDRMUtils::OtherDevicesPending());
 * - nothing is looked at, and nothing is asked of Kodi, where no other output could rank above
 *   the one in use (a TV that takes Dolby Vision, or the output named in the settings);
 * - Kodi is started again without anyone having said so twice at most in a run of the system,
 *   and once for an output: a display that comes and goes cannot keep Kodi starting.
 *
 * This thread asks nothing of Kodi itself. What it needs to know of it, and what is shown to
 * the user, is done by the application thread, which is posted a call and is never waited for
 * (a thread that waits for a dialog cannot be stopped until the dialog closes, and Kodi can be
 * told to stop from within one): the result is looked for now and then.
 */
class CDRMDisplayWatch : private CThread
{
public:
  /*!
   * \brief Hades: moves Kodi to an output of the device in use while it runs, on the application
   *        thread (CWinSystemGbm::MoveForDisplayWatch())
   * \param output the name of the output ("HDMI-A-1")
   * \param asked the user said to move (an answer, not the time of the question running out)
   * \param[out] why what kept it from moving, for the log
   */
  using LiveMover =
      std::function<DRMLiveMove(const std::string& output, bool asked, std::string& why)>;

  /*!
   * \param inUse the output that Kodi shows itself on; one without a name when it shows itself
   * on none
   * \param node the node of the device of that output
   * \param asked the output that the settings name
   * \param atStart the outputs of every graphics device as they were when the output was
   * chosen, or when none was found; empty when that is not known (they are looked at then)
   * \param confirm (Hades) what this start does with a monitor to be kept or not
   * (BeginMonitorConfirm()): the question, once the interface is up
   * \param moveLive (Hades) how Kodi moves to an output of its device while it runs; without it,
   * a start of Kodi takes every display
   */
  CDRMDisplayWatch(DRMOutput inUse,
                   std::string node,
                   std::string asked,
                   DRMLook atStart,
                   MONITOR_CONFIRM::Begin confirm = {},
                   LiveMover moveLive = {});
  ~CDRMDisplayWatch() override;

  //! The settings name another output now (from any thread)
  void SetAsked(const std::string& asked);
  //! A video is being set up, or has just ended (from the thread that draws)
  void VideoSeen() { m_videoSeen.store(Now(), std::memory_order_relaxed); }
  //! Hades: the hot-plug events of the device in use heard so far (from any thread): one since
  //! the last look at the display has it probed when the next video starts (CDisplayLook)
  unsigned int Hotplugs() const { return m_hotplugs.load(std::memory_order_acquire); }
  //! Hades: Kodi probed the outputs of its device after such an event and one of them changed
  //! (CDRMUtils::RefreshOtherOutputs()): the outputs are looked at again, as the kernel has them now,
  //! which a look taken before the probe did not find (issue #43; from any thread)
  void LookAgain() { m_lookAgain.store(true, std::memory_order_release); }
  //! Hades: how long ago, in milliseconds, the last of those events was heard, and a video was
  //! last set up, played or ended (VideoSeen()): what a look at the modes of the display waits
  //! for (CWinSystemGbm::LookAtModes(); from any thread)
  int64_t SinceHotplugMs() const { return Now() - m_lastHotplug.load(std::memory_order_relaxed); }
  int64_t SinceVideoMs() const { return Now() - m_videoSeen.load(std::memory_order_relaxed); }
  //! Hades: the display in use was looked at again (a video started), and does or does not take
  //! Dolby Vision Standard now: the rank of the output in use is that of what it has (from any
  //! thread; taken before the next look at the outputs)
  void SetInUseDolbyVision(bool dolbyVision)
  {
    m_inUseDolbyVision.store(dolbyVision ? 1 : 0, std::memory_order_relaxed);
  }
  //! Hades: Kodi shows itself on another output of the same device now, which it moved to while
  //! it runs (CWinSystemGbm::ChangeScreen()); its display does or does not take Dolby Vision
  //! Standard. Taken before the next look at the outputs (from any thread).
  void SetInUse(const DRMOutput& inUse);
  /*!
   * \brief Hades: the display of the output in use has gone and its output was turned off for it
   *        (CWinSystemGbm::ReleaseGoneOutput()), or it is there again (from any thread). Where it
   *        stays away, Kodi is started again on the panel of the machine (GoneToPanel()).
   */
  void InUseGone(bool gone)
  {
    if (!gone)
    {
      m_goneAt.store(0, std::memory_order_release);
      return;
    }
    int64_t none = 0;
    m_goneAt.compare_exchange_strong(none, Now(), std::memory_order_acq_rel);
  }

  /*!
   * \brief Hades: the settings name a monitor that the next start takes, not the one Kodi shows
   *        itself on (CWinSystemGbm::ChangeScreen()), and that start asks whether to keep it
   *        (DRMMonitorConfirm.h). Noted down where it outlasts Kodi and a start of the system
   *        (the user's data), written whole and synced.
   * \param previous the value of the setting that Kodi shows itself with, \param chosen the one
   *        the setting has now
   * \return whether it was noted down: without it nothing would undo a monitor that shows nothing
   */
  static bool ArmMonitorConfirm(const std::string& previous, const std::string& chosen);
  //! Hades: ... the settings name the monitor that Kodi shows itself on again: nothing is to be
  //! kept or not any more
  static void ForgetMonitorConfirm();
  /*!
   * \brief Hades: what this start does with what was noted down, decided before it chooses its
   *        output (DRMMonitorConfirm.h, AtBegin()): what the next start uses where this one keeps
   *        nothing is written first
   * \param setting the value of the Monitor setting
   */
  static MONITOR_CONFIRM::Begin BeginMonitorConfirm(const std::string& setting);

private:
  void Process() override;
  void Watch();
  //! Hades: what this start does, once its interface is up, with a monitor to be kept or not
  //! (m_confirm): the question, the setting, and a start of Kodi where that is decided
  void ConfirmMonitor();
  MONITOR_CONFIRM::Begin m_confirm;
  static int64_t Now();
  std::string Asked() const;
  //! Has the application thread do something, and looks for what it gave
  //! \param toStart how long it may take to get to it: after that it is not done any more
  //! \return what the work returned (0 or more), or -1 when it was not done
  int CallApp(std::function<int()> work, std::chrono::seconds toStart);
  //! The outputs for a TV with nothing connected, where Kodi is on the panel of the machine
  //! itself for it; none otherwise
  std::vector<std::string> NoDisplayNotice() const;
  //! Offers a display: asks the user, or starts Kodi again where there is nobody to ask
  //! \param take (Hades) how Kodi takes it (HowToTake()), and \param whyNot why not while it
  //! runs, where it is not so
  //! \return what became of it: settled, to be made again later, Kodi moved to it while it runs,
  //! or Kodi is being started again
  int Offer(const DRMOutput& output, DRMTake take, const char* whyNot);
  //! Hades: the display of the output in use has stayed away (InUseGone()): Kodi is started again
  //! on the panel of the machine where that is so (WhenInUseGone(), DRMOutputChoice.h)
  //! \return whether Kodi is being started again
  bool GoneToPanel();
  //! Hades: a USB device came or went and the graphics driver told of nothing (CUsbLook): the
  //! display in use is looked at, once no video plays and the display is awake
  //! \return whether it is other than Kodi knows it, which counts as a hot-plug event then
  bool LookForUsb();
  //! Hades: what tells the display in use from another, as a look found it
  void RememberInUseDisplay(const DRMLook& look);
  //! Hades: Kodi was started on the panel for a display that went (GoneToPanel()): what tells that
  //! display, for its way back (ReturnsUnasked()); forgotten where Kodi is on another output
  void TakeGoneNote();
  void ForgetGoneNote(const char* why);

  //! Hades: see LiveMover
  const LiveMover m_moveLive;
  DRMOutput m_inUse;
  const std::string m_node;
  DRMLook m_seen;
  std::vector<std::string> m_declined;
  std::string m_offered; //!< the output that is being offered (QualifiedOutputName()), if any
  int m_offerTries{0}; //!< how often its question was shown and nothing came of it
  bool m_awaitsScreen{false}; //!< its question waits for the display of Kodi to be awake

  mutable CCriticalSection m_section; //!< m_asked, m_movedTo
  std::string m_asked;
  //! Hades: the output that Kodi moved to (SetInUse()), not taken yet; one without a name: none
  DRMOutput m_movedTo;
  std::atomic<int64_t> m_videoSeen;
  std::atomic<unsigned int> m_hotplugs{0}; //!< see Hotplugs()
  std::atomic<bool> m_lookAgain{false}; //!< see LookAgain()
  std::atomic<int64_t> m_lastHotplug{0}; //!< see SinceHotplugMs()
  std::atomic<int> m_inUseDolbyVision{-1}; //!< see SetInUseDolbyVision(); -1: nothing new
  //! Hades: see InUseGone(); when the display went, 0 while it is not away
  std::atomic<int64_t> m_goneAt{0};
  CUsbLook m_usbLook; //!< see LookForUsb()
  int64_t m_goneFor{0}; //!< the m_goneAt that the following are of
  int64_t m_goneQuietFrom{0}; //!< what its time away counts from (nothing played, awake)
  int64_t m_goneCheckAt{0}; //!< when it is asked again
  bool m_goneSettled{false}; //!< Kodi stays on its output for this time away
  std::string m_goneWaitTold; //!< why it waits, as last told
  std::string m_inUseEdid; //!< EdidSum() of the display in use, as last seen
  DRMGoneNote m_goneNote; //!< see TakeGoneNote()
};

} // namespace GBM
} // namespace WINDOWING
} // namespace KODI
