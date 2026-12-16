/*
 *  Copyright (C) 2026 Hades
 *  This file is part of LibreELEC Hades. It is not in Kodi as Team Kodi publishes it.
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "drm/DRMCommittedMode.h"

#include <cstddef>
#include <cstdint>
#include <vector>

namespace KODI
{
namespace WINDOWING
{
namespace GBM
{

/*!
 * \brief Hades: the modes of the display in use, read again while Kodi runs when the display's
 *        EDID changed (CWinSystemGbm::RefreshModes()): whether that is done, and what becomes of
 *        the resolutions that Kodi made of the modes it read before
 *
 * Kodi made its resolutions of the modes of the display once, when it started
 * (CWinSystemGbm::UpdateResolutions()), and a resolution names its mode by its place in the list
 * of the connector (its strId). A TV input whose setting changes the EDID (HDMI Deep Colour, a
 * game mode), or another display on the same output, kept the modes of the start until Kodi
 * started again: a mode that the display no longer took stayed on the screen, and one that it
 * offered since was not offered.
 *
 * Kodi's other window systems make their resolutions again while it runs, when the system says
 * that the displays changed: X11 (CWinSystemX11::NotifyXRREvent(): UpdateResolutions(), then
 * RecreateWindow() finds the mode on the screen in the new list by its id, or takes the desktop
 * resolution), Wayland (an output hot-plug: UpdateResolutions()), Android
 * (CWinSystemAndroid::UpdateDisplayModes(): UpdateResolutions(false) keeps the desktop
 * resolution, found in the new list by its size, refresh rate and flags) and Windows
 * (WM_DISPLAYCHANGE: UpdateResolutions(), then the desktop resolution where the size changed).
 * GBM does the same:
 * - only after a hot-plug event of the device in use (the display watch hears them), once there
 *   has been none for a while and no video for a while, and only while nothing is in the way
 *   (InTheWay()): nothing plays, the output carries the interface alone (no video plane, no HDR
 *   signalling, no native Dolby Vision, no change of mode that waits or is pending), no dialog is
 *   open, nothing is calibrated, no slideshow and no 3D. Without such an event nothing is done
 *   at all (WhenToLook());
 * - the display is probed then, as when a video starts after such an event (CDisplayLook). Not
 *   connected, no EDID that can be read, or the same EDID: nothing is done (Of());
 * - another EDID with the same modes in the same places: nothing is done either (SameList());
 * - other modes: each mode that Kodi holds (the one on the screen, the desktop resolution's and
 *   the current resolution's) is found in the new list by its timing, never by its place
 *   (MakePlan()), and the resolutions are made again of the new list. A resolution whose mode is
 *   no longer offered becomes what a start takes for it: the desktop resolution the mode that
 *   the display prefers, as at a start where the console left no mode (PreferredPlace():
 *   CDRMUtils::FindPreferredMode()); the current resolution the one of the settings, or the
 *   nearest (CDisplaySettings::GetDisplayResolution()). Where the mode on the screen is still
 *   offered, nothing changes on the screen (RENUMBER); where it is not, the interface is set in
 *   the current resolution (FALLBACK), as Kodi sets it for its interface;
 * - a list that cannot be matched (no mode, two modes with one timing, no mode without a 3D
 *   layout, the mode on the screen with one) changes nothing (REFUSE): the resolutions stay as
 *   they were, and the user is told that a restart takes the display's new modes.
 *
 * Only what is decided is here, with nothing of DRM or of Kodi in it, so that it can be tested
 * by itself. Mode is drmModeModeInfo, or a type with its fields.
 */
namespace MODELIST
{

//! The values of drm_mode.h that matter here
inline constexpr uint32_t TYPE_PREFERRED = 1u << 3;
inline constexpr uint32_t FLAG_3D_MASK = 0x1fu << 14;

//! As the display watch waits after an event: a display that is plugged in or turned on is
//! announced several times while its driver reads it
inline constexpr int64_t SETTLE_MS = 3000;
//! ... and after a video was set up, played or ended (the end of Dolby Vision sets the output up
//! again, and a probe of the display may hold a frame up)
inline constexpr int64_t AFTER_VIDEO_MS = 10000;

//! What Kodi is doing, as the thread that draws sees it (CWinSystemGbm::ModesInTheWay())
struct Busy
{
  bool stopping = false; //!< Kodi is stopping
  bool noInterface = false; //!< the interface is not up yet (no skin)
  bool playing = false; //!< something plays, a video or not
  bool output = false; //!< the output does more than show the interface (OutputMoveBlocked())
  bool modeChange = false; //!< a change of mode is pending, or its reset of the display
  bool dialog = false; //!< a dialog is open (the question to keep a resolution among them)
  bool calibrating = false; //!< the screen calibration is open: it holds resolutions
  bool slideshow = false; //!< the slideshow is open: it holds the resolution it started in
  bool stereo = false; //!< the interface is drawn in 3D: its output is of a resolution
  bool dark = false; //!< Kodi has put its display to sleep
};

//! What stands in the way of a look at the modes now, for the log; nullptr: nothing
inline const char* InTheWay(const Busy& busy)
{
  if (busy.stopping)
    return "Kodi is stopping";
  if (busy.noInterface)
    return "the interface is not up yet";
  if (busy.playing)
    return "something plays";
  if (busy.output)
    return "the output does more than show the interface (a video, HDR, Dolby Vision)";
  if (busy.modeChange)
    return "a change of mode is being made";
  if (busy.dialog)
    return "a dialog is open";
  if (busy.calibrating)
    return "the screen calibration is open";
  if (busy.slideshow)
    return "a slideshow is open";
  if (busy.stereo)
    return "the interface is drawn in 3D";
  if (busy.dark)
    return "the display of Kodi sleeps";
  return nullptr;
}

//! When the display in use is looked at for its modes
enum class When
{
  NOT_DUE, //!< no hot-plug event of the device since the last look: nothing at all is done
  LATER, //!< one came: not yet
  NOW,
};

/*!
 * \param due a hot-plug event of the device in use came since the last look
 * \param sinceHotplugMs how long ago the last one came
 * \param sinceVideoMs how long ago a video was last set up, played or ended
 * \param inTheWay what InTheWay() says
 */
inline When WhenToLook(bool due, int64_t sinceHotplugMs, int64_t sinceVideoMs, const char* inTheWay)
{
  if (!due)
    return When::NOT_DUE;
  if (sinceHotplugMs < SETTLE_MS || sinceVideoMs < AFTER_VIDEO_MS || inTheWay)
    return When::LATER;
  return When::NOW;
}

//! What a look at the display found
enum class Found
{
  NOT_CONNECTED, //!< nothing is connected to the output now: the resolutions stay
  NO_EDID, //!< no EDID that can be read (a display that wakes up): the resolutions stay
  SAME_EDID, //!< the EDID that the resolutions were made with: nothing is done
  SAME_MODES, //!< another EDID, with the same modes in the same places: nothing is done
  OTHER_MODES, //!< other modes: MakePlan()
};

/*!
 * \param connected the display is connected
 * \param edidRead an EDID was read
 * \param sameEdid it is the one the resolutions were made with (the bytes are the same)
 * \param sameModes the display has the modes that the resolutions were made of (SameList())
 */
inline Found Of(bool connected, bool edidRead, bool sameEdid, bool sameModes)
{
  if (!connected)
    return Found::NOT_CONNECTED;
  if (!edidRead)
    return Found::NO_EDID;
  if (sameEdid)
    return Found::SAME_EDID;
  return sameModes ? Found::SAME_MODES : Found::OTHER_MODES;
}

//! Two modes are one where they are the same timing (what the output sends)
template<typename Mode>
bool SameTiming(const Mode& a, const Mode& b)
{
  return CCommittedMode<Mode>::SameTiming(a, b);
}

//! The same modes in the same places: every resolution made of the one names the same mode in the
//! other. (Their types are not compared: no resolution is made of them.)
template<typename Mode>
bool SameList(const std::vector<Mode>& a, const std::vector<Mode>& b)
{
  if (a.size() != b.size())
    return false;
  for (std::size_t i = 0; i < a.size(); ++i)
  {
    if (!SameTiming(a[i], b[i]))
      return false;
  }
  return true;
}

//! The place of a mode in a list, by its timing: -1 where it is not there, -2 where more than one
//! mode of the list has it
template<typename Mode>
int PlaceOf(const std::vector<Mode>& modes, const Mode& mode)
{
  int place = -1;
  for (std::size_t i = 0; i < modes.size(); ++i)
  {
    if (!SameTiming(modes[i], mode))
      continue;
    if (place >= 0)
      return -2;
    place = static_cast<int>(i);
  }
  return place;
}

//! The mode that a start takes where the console left none (CDRMUtils::FindPreferredMode()): the
//! one the display prefers, of the modes without a 3D layout, else the largest of them; -1 where
//! there is none
template<typename Mode>
int PreferredPlace(const std::vector<Mode>& modes)
{
  int place = -1;
  int area = 0;
  for (std::size_t i = 0; i < modes.size(); ++i)
  {
    const Mode& mode = modes[i];
    if (mode.flags & FLAG_3D_MASK)
      continue;
    if (mode.type & TYPE_PREFERRED)
      return static_cast<int>(i);
    const int modeArea = mode.hdisplay * mode.vdisplay;
    if (modeArea > area)
    {
      place = static_cast<int>(i);
      area = modeArea;
    }
  }
  return place;
}

//! What becomes of the resolutions when the display has other modes
struct Plan
{
  enum class Kind
  {
    SAME, //!< the same modes in the same places: nothing is done
    RENUMBER, //!< made again; the mode on the screen stays, with the place it has now
    FALLBACK, //!< made again; the mode on the screen is gone: the current resolution is set
    REFUSE, //!< nothing is done, and the user is told that a restart takes the new modes
  };
  Kind kind = Kind::REFUSE;
  int screen = -1; //!< the place of the mode on the screen in the new list (RENUMBER)
  //! ... of the desktop resolution's mode: its own where it is still offered, else the one that
  //! the display prefers (PreferredPlace())
  int desktop = -1;
  //! ... whether that is the desktop resolution's own mode
  bool desktopKept = false;
  //! ... of the current resolution's mode (CDisplaySettings::GetCurrentResolution()); -1: it is
  //! no longer offered, and the current resolution becomes the one a start takes (the settings)
  int current = -1;
  const char* why = ""; //!< REFUSE: why, for the log
};

/*!
 * \param before the modes that the resolutions were made of
 * \param now the modes of the display now
 * \param screen the mode on the screen; nullptr: none is known
 * \param desktop the desktop resolution's mode; nullptr: none is known
 * \param current the current resolution's mode; nullptr: none is known
 */
template<typename Mode>
Plan MakePlan(const std::vector<Mode>& before,
              const std::vector<Mode>& now,
              const Mode* screen,
              const Mode* desktop,
              const Mode* current)
{
  Plan plan;
  if (now.empty())
  {
    plan.why = "the display has no mode now";
    return plan;
  }
  if (SameList(before, now))
  {
    plan.kind = Plan::Kind::SAME;
    return plan;
  }
  // A mode is found by its timing: where two have one, which of them a resolution names is not
  // known
  for (std::size_t i = 0; i < now.size(); ++i)
  {
    for (std::size_t j = i + 1; j < now.size(); ++j)
    {
      if (SameTiming(now[i], now[j]))
      {
        plan.why = "two modes of the display have one timing";
        return plan;
      }
    }
  }

  const int preferred = PreferredPlace(now);
  if (preferred < 0)
  {
    plan.why = "the display has no mode without a 3D layout";
    return plan;
  }

  plan.desktop = desktop ? PlaceOf(now, *desktop) : -1;
  plan.desktopKept = plan.desktop >= 0;
  if (!plan.desktopKept)
    plan.desktop = preferred;

  plan.current = current ? PlaceOf(now, *current) : -1;
  if (plan.current < 0)
    plan.current = -1;

  plan.screen = screen ? PlaceOf(now, *screen) : -1;
  if (plan.screen >= 0 && (now[plan.screen].flags & FLAG_3D_MASK))
  {
    // (no resolution is made of such a mode: it is set only for what is drawn in 3D)
    plan.screen = -1;
    plan.why = "the mode on the screen has a 3D layout";
    return plan;
  }
  if (plan.screen < 0)
    plan.screen = -1;
  plan.kind = plan.screen >= 0 ? Plan::Kind::RENUMBER : Plan::Kind::FALLBACK;
  return plan;
}

/*!
 * \brief The resolution that names a mode of the new list, for one that named a mode before
 * \param place the place of that mode in the new list (Plan); -1: it is no longer offered
 * \param wasDesktop the resolution before was the desktop resolution
 * \param plan what was planned (its desktop: the place of the desktop resolution's mode now)
 * \param desktopRes the desktop resolution (RES_DESKTOP)
 * \param resOf the resolution made of a place of the new list (as CDRMUtils::GetModes() makes them:
 *        its strId is the place); -1 where none is
 * \return -1 where the mode is no longer offered
 */
template<typename ResOf>
int ResolutionFor(int place, bool wasDesktop, const Plan& plan, int desktopRes, ResOf resOf)
{
  if (place < 0)
    return -1;
  // The desktop resolution stays the desktop resolution where it is still the same mode (the
  // settings may name it so: "DESKTOP"); a resolution of the list stays one of the list
  if (wasDesktop && plan.desktopKept && place == plan.desktop)
    return desktopRes;
  return resOf(place);
}

} // namespace MODELIST

} // namespace GBM
} // namespace WINDOWING
} // namespace KODI
