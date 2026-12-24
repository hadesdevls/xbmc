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
#include <string_view>
#include <vector>

namespace KODI
{
namespace WINDOWING
{
namespace GBM
{

/*!
 * \brief Hades: the modes of the display in use, read again while Kodi runs when the display's
 *        EDID changed (CWinSystemGbm::RefreshModes()): whether that is done, and with what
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
 * RecreateWindow() sets the resolution again), Wayland (an output hot-plug: UpdateResolutions()),
 * Android (CWinSystemAndroid::UpdateDisplayModes()) and Windows (WM_DISPLAYCHANGE:
 * UpdateResolutions(), then the desktop resolution). GBM does the same:
 * - only after a hot-plug event of the device in use (the display watch hears them), once there
 *   has been none for a while and no video for a while, and only while nothing is in the way
 *   (InTheWay()): nothing plays, the output carries the interface alone (no video plane, no HDR
 *   signalling, no native Dolby Vision, no change of mode that waits or is pending), no dialog is
 *   open, nothing is calibrated, no slideshow and no 3D (the side by side drawn for AR glasses
 *   switched to 3D is none: it goes out in a mode of their list). Without such an event nothing
 *   is done at all (WhenToLook());
 * - the display is probed then, as when a video starts after such an event (CDisplayLook). Not
 *   connected, or no EDID that can be read: nothing is done (Of()). The same EDID with the same
 *   modes: nothing either. The same EDID does not mean the same modes: nvidia-drm offers the modes
 *   that the link it assessed carries, and a display whose HDMI FRL link could not be assessed
 *   when the driver found it (a monitor that wakes up as the PC starts) has its modes of more than
 *   600 MHz (2560x1440 at 240 and 360 Hz on a Samsung Odyssey G60SD) only from the hot-plug event
 *   that assesses it again, with the same EDID. Those modes are taken as any other (OTHER_MODES);
 * - another EDID with the same modes in the same places, the same one preferred: nothing is
 *   done either (SameList()): a start would make the same choices;
 * - other modes: the resolutions are made again of them, and every choice is the one a start
 *   makes with the new list (MakePlan()). The desktop resolution is the mode that the display
 *   prefers (PreferredPlace(): CDRMUtils::FindPreferredMode(), what a start takes where the
 *   console left no mode; the console takes that one); the current resolution is the one of the
 *   settings, or the nearest (CDisplaySettings::GetDisplayResolution(): "desktop" names the
 *   desktop resolution); the interface is set in it. Where the mode on the screen is already
 *   that one, nothing changes on the screen (ScreenStays());
 * - a list that cannot be taken (no mode, two modes with one timing, no mode without a 3D
 *   layout) changes nothing (REFUSE): the resolutions stay as they were, and the user is told
 *   that a restart takes the display's new modes.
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
  //! the display shows two pictures side by side by itself (AR glasses switched to 3D): the
  //! interface is drawn side by side for it in one of the display's own modes, no 3D of the output
  bool twoPictures = false;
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
  // (side by side for a display that shows two pictures by itself is not in the way: AR glasses
  // switched back to 2D come back as a display of other modes, which only this look takes)
  if (busy.stereo && !busy.twoPictures)
    return "the interface is drawn in 3D";
  if (busy.dark)
    return "the display of Kodi sleeps";
  return nullptr;
}

//! Whether a dialog is all that stands in the way of a look at the modes (DialogSeen() then says
//! whether it is waited for)
inline bool OnlyDialogInTheWay(Busy busy)
{
  if (!busy.dialog || busy.stopping)
    return false;
  busy.dialog = false;
  return InTheWay(busy) == nullptr;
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
  SAME_EDID, //!< the EDID and the modes that the resolutions were made with: nothing is done
  SAME_MODES, //!< another EDID, with the same modes (SameList()): nothing is done
  OTHER_MODES, //!< other modes: MakePlan()
};

/*!
 * \param connected the display is connected
 * \param edidRead an EDID was read
 * \param sameEdid it is the one the resolutions were made with (the bytes are the same)
 * \param sameModes the display has the modes that the resolutions were made of (SameList()), with
 *        whichever EDID
 */
inline Found Of(bool connected, bool edidRead, bool sameEdid, bool sameModes)
{
  if (!connected)
    return Found::NOT_CONNECTED;
  if (!edidRead)
    return Found::NO_EDID;
  // (the same EDID with other modes: the driver assessed the link again, OTHER_MODES below)
  if (sameEdid && sameModes)
    return Found::SAME_EDID;
  return sameModes ? Found::SAME_MODES : Found::OTHER_MODES;
}

/*!
 * \brief Whether the driver holds the port of an output whose display went, while the output is
 *        on: i915 and xe, on a DisplayPort connector (their USB-C ports are such connectors)
 *
 * i915 and xe hold a USB-C port in its DisplayPort mode while a picture goes out of it. When the
 * display goes, the kernel puts the port in its Thunderbolt mode 2 s later
 * (intel_tc_port_link_reset(): "TypeC DP-alt sink disconnected, resetting link") and holds it
 * there while the output stays on: a display connected to it again in DisplayPort mode is not seen
 * (intel_tc_port_connected() looks only at the mode the port is held in), and no hot-plug event
 * comes. A desktop turns such an output off when its display goes; Kodi kept it on. AR glasses
 * switched to 3D, or back to 2D, go and come back as another display: they stayed dark, and so did
 * the panel of the laptop, which Kodi had turned off for them, until the PC was switched off.
 *
 * On such an output, Kodi turns the output off as it does when it puts its display to sleep, once
 * a look finds the display gone (Found::NOT_CONNECTED), and looks at it again (LookAgainMs()): the
 * probe of a look runs the kernel's detect, which takes the port in the mode of what is behind it.
 * Once the display is there with an EDID, the output is turned on again (TakesBack()), in the
 * display's new modes where it has others.
 */
inline bool HoldsGonePort(std::string_view driver, bool displayPort)
{
  return displayPort && (driver == "i915" || driver == "xe");
}

//! After the output was turned off for a display that went, how long until the next look, with
//! that many looks taken since: 0.5 s, 1 s, then every 2 s for about a minute; -1 after that, when
//! only a hot-plug event brings a look
inline int64_t LookAgainMs(unsigned int looks)
{
  if (looks == 0)
    return 500;
  if (looks == 1)
    return 1000;
  return looks < 32 ? 2000 : -1;
}

//! Whether the output that was turned off for a display that went is turned on again after a look
//! that found this
inline bool TakesBack(bool released, Found found)
{
  return released && found != Found::NOT_CONNECTED && found != Found::NO_EDID;
}

/*!
 * \brief Whether the user can still see a dialog that is open after a hot-plug event of the device
 *        in use, and so close it: a look at the modes waits for that (InTheWay()). Where nobody can,
 *        it waits for nothing.
 * \param released the output was turned off for a display that went (HoldsGonePort())
 * \param connected, \param edidRead, \param sameEdid what a look found, as for Of()
 * \param holdsPort HoldsGonePort()
 * \param modeListed the display takes the mode that the output sends
 *
 * A dialog that was open as AR glasses were switched from 3D to 2D, or unplugged, held back all
 * that gives the picture back: the look that turns the output off so that the driver finds the
 * glasses again, their new modes, and Kodi on the panel of the laptop. It could only be closed on a
 * display that no longer showed it, and the PC had to be switched off (issue #61, with the settings
 * of LibreELEC open, which are a dialog).
 *
 * It is waited for, as before, where the display is the one that shows it, or may be: the same EDID
 * (also with other modes, which the driver offers as it assesses the link again), no EDID that can
 * be read (a display that wakes up), another display that takes the mode of the output, and a
 * display that is not connected on any other output, for which a look does nothing.
 */
inline bool DialogSeen(
    bool released, bool connected, bool edidRead, bool sameEdid, bool holdsPort, bool modeListed)
{
  if (released)
    return false;
  if (!connected)
    return !holdsPort;
  return !edidRead || sameEdid || modeListed;
}

//! Two modes are one where they are the same timing (what the output sends)
template<typename Mode>
bool SameTiming(const Mode& a, const Mode& b)
{
  return CCommittedMode<Mode>::SameTiming(a, b);
}

//! The same modes in the same places, the same of them preferred by the display: every resolution
//! made of the one names the same mode in the other, and a start chooses the same of them. (Of
//! the type of a mode only that counts: a start takes the preferred one.)
template<typename Mode>
bool SameList(const std::vector<Mode>& a, const std::vector<Mode>& b)
{
  if (a.size() != b.size())
    return false;
  for (std::size_t i = 0; i < a.size(); ++i)
  {
    if (!SameTiming(a[i], b[i]) || (a[i].type & TYPE_PREFERRED) != (b[i].type & TYPE_PREFERRED))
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

/*!
 * \brief Whether two resolutions are one for the desktop resolution: the fields that
 *        CWinSystemGbm::MakeResolutions() compares (the size of the mode and of the interface in
 *        it, the refresh rate and the flags). Res is RESOLUTION_INFO, or a type with its fields.
 */
template<typename Res>
bool SameResolution(const Res& a, const Res& b)
{
  return a.iScreenWidth == b.iScreenWidth && a.iScreenHeight == b.iScreenHeight &&
         a.iWidth == b.iWidth && a.iHeight == b.iHeight && a.fRefreshRate == b.fRefreshRate &&
         a.dwFlags == b.dwFlags;
}

/*!
 * \brief Whether Kodi starts in the mode that the console (or a Kodi before) left the output in
 *        (CDRMUtils::FindCrtc()), rather than in the one the display prefers (PreferredPlace())
 * \param console the mode of the output when Kodi found it
 * \param modes the modes of the display
 * \param resolutionOf the resolution of a mode (CDRMUtils::GetResolutionInfo())
 *
 * Only where that mode is the one of a resolution (SameResolution()), which the desktop
 * resolution is then a copy of. A console that could not read the display's EDID lights the
 * output in a mode that the display does not list: AR glasses switched to 3D before the PC
 * started list one mode, 3840x1200, and the console lit them in 640x480. Kodi took that mode, no
 * resolution was the desktop one, the desktop resolution kept what it holds before any is made
 * (1280x720, of no mode), and the first mode of the list went out with an interface of that size:
 * nothing on the glasses, and the panel of the laptop turned off. A mode with a 3D layout (left by
 * a Kodi that ended while it showed 3D) is none of the resolutions either.
 */
template<typename Mode, typename ResolutionOf>
bool StartsInConsoleMode(const Mode& console,
                         const std::vector<Mode>& modes,
                         const ResolutionOf& resolutionOf)
{
  if ((console.flags & FLAG_3D_MASK) != 0)
    return false;
  const auto consoleResolution = resolutionOf(console);
  for (const Mode& listed : modes)
  {
    if ((listed.flags & FLAG_3D_MASK) == 0 &&
        SameResolution(resolutionOf(listed), consoleResolution))
      return true;
  }
  return false;
}

//! What becomes of the resolutions when the display has other modes
struct Plan
{
  enum class Kind
  {
    SAME, //!< the same modes, the same one preferred: nothing is done
    REMADE, //!< made again of the new modes; every choice is the one a start makes with them
    REFUSE, //!< nothing is done, and the user is told that a restart takes the new modes
  };
  Kind kind = Kind::REFUSE;
  //! REMADE: the place of the desktop resolution's mode in the new list (PreferredPlace())
  int desktop = -1;
  const char* why = ""; //!< REFUSE: why, for the log
};

/*!
 * \param before the modes that the resolutions were made of
 * \param now the modes of the display now
 */
template<typename Mode>
Plan MakePlan(const std::vector<Mode>& before, const std::vector<Mode>& now)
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
  // A mode is found by its timing (the mode on the screen, ScreenStays()): where two have one,
  // which of them is meant is not known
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
  plan.desktop = PreferredPlace(now);
  if (plan.desktop < 0)
  {
    plan.why = "the display has no mode without a 3D layout";
    return plan;
  }
  plan.kind = Plan::Kind::REMADE;
  return plan;
}

//! The mode on the screen is the mode of the resolution that is chosen (a start would set it):
//! nothing is set on the screen then, the resolution only takes the place it has now
template<typename Mode>
bool ScreenStays(const Mode* screen, const Mode* chosen)
{
  return screen && chosen && SameTiming(*screen, *chosen);
}

} // namespace MODELIST

} // namespace GBM
} // namespace WINDOWING
} // namespace KODI
