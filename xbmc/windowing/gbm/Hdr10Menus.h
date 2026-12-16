/*
 *  Copyright (C) 2026 Hades
 *  This file is part of LibreELEC Hades. It is not in Kodi as Team Kodi publishes it.
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "DVMenus.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <optional>

namespace KODI
{
namespace WINDOWING
{
namespace GBM
{

/*!
 * \brief Hades: HDR10 for the menus (videoscreen.hadeshdr10menus, off by default)
 *
 * While no video plays, Kodi's GUI goes out in HDR10: each frame is the GUI made PQ in BT.2020 at the white of
 * "GUI and subtitle brightness in HDR", with its tone curve (the LUTs that compose it over HDR video), over black,
 * and the display is told HDR10 with static metadata that describe that picture (MetadataOf()). A video that goes
 * out in HDR10 (PQ with HDR signalling: HDR10 and HDR10+; not as SDR, not 3D, not through native Dolby Vision
 * output) takes the output over from them (VideoTakes()): the display is told the video's metadata in place of
 * theirs, and the TV keeps its picture mode; at the video's end the output comes back to them the same way
 * (AfterVideo()). Any other video ends them before its output is set up, and they come back after it, once
 * nothing is left of it on the output: two changes of the TV's picture mode more for such a video, as with Dolby
 * Vision for the menus. That is why it is a setting.
 *
 * With Dolby Vision for the menus (videoscreen.hadesdvmenus) on as well, Dolby Vision comes first: the menus go
 * out in HDR10 only where they cannot go out in Dolby Vision for a reason that lasts (GivesWay()), never for one
 * that passes by itself, so that the TV does not go into HDR10 for a moment before it goes into Dolby Vision; and
 * where they can go out in Dolby Vision again, HDR10 ends first. What Dolby Vision for the menus does is not
 * changed by this setting.
 *
 * Turning the setting on is kept only if the user says so, as for Dolby Vision for the menus (CDVMenusKeep, with
 * one signal); a setting that is on when Kodi starts is not asked about.
 *
 * This class decides only, with nothing of Kodi in it, so that it can be tested by itself. Fail closed: anything
 * that is not known to be right keeps the ordinary output (SDR menus, as without the setting).
 */
class CHdr10Menus
{
public:
  //! the setting (named here rather than in Settings.h: only the window system of GBM reads it)
  static constexpr const char* SETTING = "videoscreen.hadeshdr10menus";

  //! Why the menus do not go out in HDR10 (NONE: they can), in the order Start() asks
  enum class Why
  {
    NONE,
    SETTING, //!< the setting is off
    HDR_OFF, //!< Kodi's HDR output is turned off ("Use HDR display capabilities")
    AS_SDR, //!< HDR10 videos are sent as SDR ("Play HDR videos as SDR"): a video would switch the TV anyway
    DOLBY_VISION, //!< the menus go out in Dolby Vision, or are to (GivesWay())
    VIDEO, //!< a video or a game plays, or one opens
    ASLEEP, //!< the display is put to sleep, or the system has just woke
    LOOK, //!< a hot-plug event of the display came less than SETTLE_MS ago
    BUSY, //!< the output carries more than the menus (what a video left, native output, a change of mode held...)
    REGIONS, //!< advancedsettings.xml asks for partial redraws (algorithmdirtyregions 1 or 2)
    STEREO, //!< the GUI is drawn in stereoscopic 3D
    DISPLAY, //!< the display does not declare HDR10 (static metadata, PQ), or the output cannot tell it
    FAILED, //!< they failed, and the wait before they are tried again is not over
  };

  struct State
  {
    bool setting = false;
    bool hdrOn = false; //!< Kodi's HDR output is on
    bool asSdr = false; //!< an HDR10 picture would be sent as SDR
    bool dolbyVision = false; //!< Dolby Vision for the menus holds the output, or does not give way (GivesWay())
    bool video = false;
    bool busy = false;
    bool asleep = false;
    bool settled = true; //!< no hot-plug event of the display in the last SETTLE_MS
    bool regions = false;
    bool stereo = false;
    //! the connector takes HDR_OUTPUT_METADATA, and the display declares static metadata of type 1 and PQ
    bool display = false;
  };

  //! how long a display that sent a hot-plug event is left to settle before they start
  static constexpr int64_t SETTLE_MS = 3000;

  //! Whether they may start now (asked while they are off), and else the first reason
  static Why Start(const State& s, bool waiting)
  {
    if (!s.setting)
      return Why::SETTING;
    if (!s.hdrOn)
      return Why::HDR_OFF;
    if (s.asSdr)
      return Why::AS_SDR;
    if (s.dolbyVision)
      return Why::DOLBY_VISION;
    if (s.video)
      return Why::VIDEO;
    if (s.asleep)
      return Why::ASLEEP;
    if (!s.settled)
      return Why::LOOK;
    if (s.busy)
      return Why::BUSY;
    if (s.regions)
      return Why::REGIONS;
    if (s.stereo)
      return Why::STEREO;
    if (!s.display)
      return Why::DISPLAY;
    if (waiting)
      return Why::FAILED;
    return Why::NONE;
  }

  /*!
   * \brief What ends them while they go out (asked with every frame, cheaply): the setting, Kodi's HDR output
   *        turned off, HDR10 sent as SDR, the display put to sleep, a hot-plug event (the display may be another
   *        one: they start again once it has settled), a game, the GUI in 3D. A video's own output is handled
   *        where it is set up (VideoTakes()), and Dolby Vision for the menus ends them itself where it can go out.
   * \param hotplug a hot-plug event came since they started
   * \param game a game plays (RetroPlayer draws it as GUI)
   */
  static Why Stays(const State& s, bool hotplug, bool game)
  {
    if (!s.setting)
      return Why::SETTING;
    if (!s.hdrOn)
      return Why::HDR_OFF;
    if (s.asSdr)
      return Why::AS_SDR;
    if (s.asleep)
      return Why::ASLEEP;
    if (hotplug)
      return Why::LOOK;
    if (game)
      return Why::VIDEO;
    if (s.stereo)
      return Why::STEREO;
    return Why::NONE;
  }

  /*!
   * \brief Whether a video whose output is set up while they go out takes the output over from them, with
   *        nothing restored and the TV in its picture mode (else they end first, and its output is set up from
   *        SDR, as without the setting): a picture of PQ that goes out with HDR signalling, not as SDR, not 3D,
   *        and not drawn for native Dolby Vision output (Dolby Vision, or HDR over its tunnel).
   */
  static bool VideoTakes(bool pq, bool asSdr, bool native, bool stereo)
  {
    return pq && !asSdr && !native && !stereo;
  }

  struct After
  {
    bool setting = false;
    bool hdrOn = false;
    bool asSdr = false;
    bool dolbyVision = false; //!< as in State: Dolby Vision for the menus does not give way
    bool signalled = false; //!< the video went out in HDR10: its picture of PQ was told to the display
    bool composite = false; //!< the GUI is composed into PQ, which they keep
    bool native = false; //!< native Dolby Vision output holds the output
    bool asleep = false;
    bool regions = false;
    bool stereo = false;
    bool hotplug = false; //!< a hot-plug event came during the video
    bool display = false; //!< as in State
  };

  //! Whether a video that went out in HDR10 and ends hands the output back to them, instead of restoring SDR
  static bool AfterVideo(const After& a, bool waiting)
  {
    return a.setting && a.hdrOn && !a.asSdr && !a.dolbyVision && a.signalled && a.composite && !a.native &&
           !a.asleep && !a.regions && !a.stereo && !a.hotplug && a.display && !waiting;
  }

  /*!
   * \brief Whether the reason why the menus do not go out in Dolby Vision (CDVMenus::Start(), asked by
   *        Dolby Vision for the menus twice a second) lets them go out in HDR10: one that lasts does (its setting
   *        is off, native output is turned off or disabled, the signal, the mode, the display, partial redraws,
   *        the GUI in 3D, the user did not keep them in this signal, or they failed a third time); NONE (they go
   *        out in Dolby Vision, or can now) does not. One that passes by itself (a video, what it left, the display
   *        asleep or looked at again, the wait after a first or a second failure) says nothing new: the answer
   *        before it stays.
   */
  static std::optional<bool> GivesWay(CDVMenus::Why why, unsigned int failures)
  {
    using DV = CDVMenus::Why;
    switch (why)
    {
      case DV::NONE:
        return false;
      case DV::VIDEO:
      case DV::BUSY:
      case DV::ASLEEP:
      case DV::LOOK:
        return std::nullopt;
      case DV::FAILED:
        return failures >= 3 ? std::optional<bool>(true) : std::nullopt;
      default:
        return true;
    }
  }

  /*!
   * \brief The static metadata that the display is told with them (CTA-861.3 type 1, as Kodi tells a video's):
   *        what the picture is, and nothing measured. Its colours are those of the GUI, sRGB drawn in BT.709 and
   *        carried in BT.2020: the mastering display has the primaries of BT.709 and the white point D65. Its
   *        white is the GUI's (whitePercent of 203 cd/m2, BT.2408), and nothing in it is brighter: MaxCLL is
   *        that white, and so is MaxFALL (a frame of the GUI may be white all over). The peak of the mastering
   *        display is that white, at least 100 cd/m2, and its black 0.0001 cd/m2: the source display of Dolby
   *        Vision for the menus (dvbridge_graphics.h: PQ codes 2081 and 7).
   * \param whitePercent "GUI and subtitle brightness in HDR" (25 to 300 %), as the composite uses it
   */
  struct Metadata
  {
    //! red, green, blue (x, y), in units of 0.00002
    std::array<std::array<uint16_t, 2>, 3> primaries{};
    std::array<uint16_t, 2> whitePoint{}; //!< (x, y), in units of 0.00002
    uint16_t maxLuminance = 0; //!< cd/m2
    uint16_t minLuminance = 0; //!< 0.0001 cd/m2
    uint16_t maxCll = 0; //!< cd/m2
    uint16_t maxFall = 0; //!< cd/m2
  };
  static constexpr int WHITE_MIN = 25;
  static constexpr int WHITE_MAX = 300;
  static Metadata MetadataOf(int whitePercent)
  {
    const int percent = std::clamp(whitePercent, WHITE_MIN, WHITE_MAX);
    const auto white = static_cast<uint16_t>(std::lround(2.03 * percent));
    Metadata m;
    m.primaries = {{{32000, 16500}, {15000, 30000}, {7500, 3000}}};
    m.whitePoint = {15635, 16450};
    m.maxLuminance = std::max<uint16_t>(white, 100);
    m.minLuminance = 1;
    m.maxCll = white;
    m.maxFall = white;
    return m;
  }

  //! The wait after a failure: 30 s after the first, 5 minutes after the second; after the third, until the
  //! setting is turned off and on again, or Kodi starts again (Forgive()), as for Dolby Vision for the menus
  static constexpr int64_t FIRST_WAIT_MS = CDVMenus::FIRST_WAIT_MS;
  static constexpr int64_t SECOND_WAIT_MS = CDVMenus::SECOND_WAIT_MS;
  void Failed(int64_t nowMs)
  {
    m_failures++;
    m_failedAt = nowMs;
  }
  bool Waiting(int64_t nowMs) const
  {
    if (m_failures == 0)
      return false;
    if (m_failures >= 3)
      return true;
    const int64_t wait = m_failures == 1 ? FIRST_WAIT_MS : SECOND_WAIT_MS;
    return nowMs - m_failedAt < wait;
  }
  void Forgive() { m_failures = 0; }
  unsigned int Failures() const { return m_failures; }

  //! A reason is told in the log when it is another one than the last told (NONE included: it is told that they
  //! start)
  bool Tell(Why why)
  {
    if (m_told == why && m_toldOnce)
      return false;
    m_told = why;
    m_toldOnce = true;
    return true;
  }
  void TellAgain() { m_toldOnce = false; }

  //! a reason that lasts is told as information; one that passes by itself, only for debugging
  static bool Lasts(Why why)
  {
    return why != Why::NONE && why != Why::SETTING && why != Why::DOLBY_VISION && why != Why::VIDEO &&
           why != Why::ASLEEP && why != Why::LOOK && why != Why::BUSY;
  }

  static const char* Text(Why why)
  {
    switch (why)
    {
      case Why::NONE:
        return "they can";
      case Why::SETTING:
        return "the setting is off";
      case Why::HDR_OFF:
        return "Kodi's HDR output is turned off (\"Use HDR display capabilities\")";
      case Why::AS_SDR:
        return "HDR10 videos are sent as SDR (\"Play HDR videos as SDR\"), so a video would switch the TV anyway";
      case Why::DOLBY_VISION:
        return "the menus go out in Dolby Vision, or are about to (Dolby Vision for the menus comes first)";
      case Why::VIDEO:
        return "a video or a game plays, or one opens";
      case Why::ASLEEP:
        return "the display is put to sleep, or the system has just woken";
      case Why::LOOK:
        return "the display sent a hot-plug event: it is left to settle first";
      case Why::BUSY:
        return "the output still carries what a video left (HDR signalling, native output, a change of mode "
               "that waits)";
      case Why::REGIONS:
        return "advancedsettings.xml asks for partial redraws of the GUI (algorithmdirtyregions 1 or 2), "
               "which a composed GUI cannot take";
      case Why::STEREO:
        return "the GUI is drawn in stereoscopic 3D";
      case Why::DISPLAY:
        return "the display does not declare HDR10 (static metadata with PQ), or its connector cannot be told "
               "HDR metadata";
      case Why::FAILED:
        return "they failed, and are tried again later (after 30 s, then after 5 minutes, then when the "
               "setting is turned off and on or Kodi starts again)";
    }
    return "";
  }

private:
  unsigned int m_failures = 0;
  int64_t m_failedAt = 0;
  Why m_told = Why::NONE;
  bool m_toldOnce = false;
};

} // namespace GBM
} // namespace WINDOWING
} // namespace KODI
