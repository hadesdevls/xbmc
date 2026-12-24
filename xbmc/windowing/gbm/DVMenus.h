/*
 *  Copyright (C) 2026 Hades
 *  This file is part of LibreELEC Hades. It is not in Kodi as Team Kodi publishes it.
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include <algorithm>
#include <cmath>
#include <cstdint>

namespace KODI
{
namespace WINDOWING
{
namespace GBM
{

/*!
 * \brief Hades: Dolby Vision for the menus (videoscreen.hadesdvmenus, off by default)
 *
 * While no video plays, Kodi's GUI goes out in the transport of native Dolby Vision output: each frame
 * that Kodi draws is the GUI made PQ at the white of "GUI and subtitle brightness in HDR" (the LUTs that
 * compose it over HDR video), over black, with static metadata (dvbridge_graphics.h), and frames are sent
 * only when Kodi draws one. A native Dolby Vision video then takes the output over (CDVModeMove::HandsOver()):
 * the TV does not change its picture mode, and a change of refresh rate goes out with the next frame of the
 * transport; at its end the output goes back to the menus the same way. Any other video (SDR, HDR10, HDR10+,
 * HLG, Dolby Vision that does not go out natively) ends the menus' transport with its change of mode, or
 * before its picture, and the menus go out in Dolby Vision again once nothing is left of it. That is two
 * changes of the TV's picture mode more for each such video: why it is a setting.
 *
 * Hades: they go out in the Dolby Vision signal that a video would go out in now (NativeDVSignal()):
 * Standard, and the HDMI 1.4b signalling (the same tunnel, which the TV maps), with the metadata above;
 * Low-Latency, which the display shows as it is sent, with none: the GUI as it is drawn, its white within
 * the peak of the display's Low-Latency target (LowLatencyWhite()). A video, or an SDR video that they
 * carry, takes the output from them only in the signal that they hold it in; one in another signal (its
 * settings are read again as it starts) ends them, and they come back in its signal after it. The user is
 * asked to keep them in each signal the first time that they go out in it (CDVMenusKeep); in one where the
 * answer was not yes they do not go out (Why::NOT_KEPT).
 *
 * An SDR video (no HDR, not 3D, not of BT.2020 primaries) may go out with them as well
 * (videoscreen.hadesdvsdrvideo, Expert, off by default; CarriesSdr()): Kodi's GLES renderer draws its pictures
 * under their GUI, into a framebuffer of 10 bits a component, and each frame of the menus converts that as it
 * converts the GUI (the white of "GUI and subtitle brightness in HDR", its tone curve, BT.709 into BT.2020),
 * with their static metadata: the TV keeps its picture mode at the start and at the end of the video, and the
 * brightness does not change when the GUI is opened over it. A change of mode for it moves their transport
 * into the mode that Kodi chose for it (CDVModeMove, sdrOpens), never into another one; a mode that cannot carry
 * it ends them, as for any other video.
 *
 * This class decides only: Start() whether they may start now, Stays() whether they go on, AfterVideo()
 * whether a native video that ends hands the output back to them; and the wait after a failure. Fail closed:
 * anything that is not known to be right keeps the ordinary output (SDR menus, as without the setting).
 */
class CDVMenus
{
public:
  //! Why the menus do not go out in Dolby Vision (NONE: they can), in the order Start() asks
  enum class Why
  {
    NONE,
    SETTING, //!< the setting is off
    NATIVE_OFF, //!< native Dolby Vision output is turned off (videoscreen.hadesdvnative)
    DISABLED, //!< native output is disabled after a failure of a video, until a later video
    SIGNAL, //!< the display is sent Low-Latency, and its Low-Latency target cannot be used for them
    WINDOW, //!< the menus are not 3840x2160 in an 8-bit surface with OpenGL ES 3
    DISPLAY, //!< native output is not possible here now (display, output, mode, rate, range)
    VIDEO, //!< a video or a game plays, or one opens
    BUSY, //!< the output carries more than the menus (HDR signalling, a hold of a change of mode...)
    ASLEEP, //!< the display is put to sleep, or the system has just woken
    REGIONS, //!< advancedsettings.xml asks for partial redraws (algorithmdirtyregions 1 or 2)
    STEREO, //!< the GUI is drawn in stereoscopic 3D
    LOOK, //!< a hot-plug event of the display came, and it has not been looked at since
    FAILED, //!< they failed, and the wait before they are tried again is not over
    SDR_OFF, //!< an SDR video goes out with them, and the setting for that is turned off
    //! Hades: the user did not keep them in the signal that they go out in (CDVMenusKeep::Refused())
    NOT_KEPT,
  };

  struct State
  {
    bool setting = false;
    bool nativeOff = false;
    bool disabled = false;
    //! the signal that a video would go out in now carries them: Standard, the HDMI 1.4b signalling, or
    //! Low-Latency with a target that can be used
    bool signal = false;
    bool window = false; //!< 3840x2160, an 8-bit surface, OpenGL ES 3
    bool possible = false; //!< native output is possible in the mode on the output now
    bool video = false;
    bool busy = false;
    bool asleep = false;
    bool regions = false;
    bool stereo = false;
    bool looked = true; //!< the display was looked at since the last hot-plug event of its device
    //! an SDR video goes out with them (CarriesSdr()), and whether the setting for that is on
    bool sdrVideo = false;
    bool sdrSetting = false;
    //! the user did not keep them in the signal that they hold the output in (while they go out) or that a
    //! video would go out in now (before they start)
    bool refused = false;
  };

  //! Whether they may start now (asked while they are off), and else the first reason
  static Why Start(const State& s, bool waiting)
  {
    if (!s.setting)
      return Why::SETTING;
    if (s.nativeOff)
      return Why::NATIVE_OFF;
    if (s.disabled)
      return Why::DISABLED;
    if (s.video)
      return Why::VIDEO;
    if (s.asleep)
      return Why::ASLEEP;
    if (!s.looked)
      return Why::LOOK;
    if (s.busy)
      return Why::BUSY;
    if (s.regions)
      return Why::REGIONS;
    if (s.stereo)
      return Why::STEREO;
    if (!s.window)
      return Why::WINDOW;
    if (!s.signal)
      return Why::SIGNAL;
    if (s.refused)
      return Why::NOT_KEPT;
    if (!s.possible)
      return Why::DISPLAY;
    if (waiting)
      return Why::FAILED;
    return Why::NONE;
  }

  /*!
   * \brief What ends them while they go out (asked with every frame, cheaply): the setting, native output
   *        turned off, the display put to sleep, a hot-plug event (the display may have dropped Dolby Vision:
   *        it is looked at again before they start again), a game, the GUI in 3D; and, while an SDR video goes
   *        out with them, the setting for that turned off (the video goes out in SDR then). A video's own changes
   *        of the output and of the mode are handled where they happen (SetVideoOutput(), SetFullScreen()).
   * \param hotplug a hot-plug event came since they started
   * \param game a game plays (RetroPlayer draws it as GUI)
   */
  static Why Stays(const State& s, bool hotplug, bool game)
  {
    if (!s.setting)
      return Why::SETTING;
    if (s.nativeOff)
      return Why::NATIVE_OFF;
    if (s.refused)
      return Why::NOT_KEPT;
    if (s.sdrVideo && !s.sdrSetting)
      return Why::SDR_OFF;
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

  struct After
  {
    bool setting = false;
    bool nativeOff = false;
    //! the video's output was in the signal that they go out in now (Low-Latency: with a target that can be
    //! used for them), not HDR over the tunnel
    bool signal = false;
    bool refused = false; //!< the user did not keep them in that signal (State::refused)
    bool live = false; //!< its transport is on the output
    bool window = false; //!< 3840x2160 in an 8-bit surface: the video's, which the menus keep
    //! the mode that Kodi goes back to after the video (or the mode on the output, where none is set)
    //! is a mode of the transport at a rate that the display takes for native output
    bool modeAfter = false;
    bool asleep = false;
    bool regions = false;
    bool hotplug = false; //!< a hot-plug event came during the video
  };

  //! Whether a native video that ends hands the output back to the menus, instead of restoring it
  static bool AfterVideo(const After& a, bool waiting)
  {
    return a.setting && !a.nativeOff && a.signal && !a.refused && a.live && a.window && a.modeAfter &&
           !a.asleep &&
           !a.regions && !a.hotplug && !waiting;
  }

  //! An SDR video that goes out with them (videoscreen.hadesdvsdrvideo): what is asked of its picture, of its
  //! renderer and of the output
  struct Sdr
  {
    bool open = false; //!< they go out, and videoscreen.hadesdvsdrvideo is on
    //! the video goes out in the signal that they hold the output in, as the settings read when it started say
    //! (another one ends them: the video goes out on its own)
    bool signal = false;
    //! the picture is SDR: no HDR type, neither PQ nor HLG, and it does not ask for Dolby Vision
    bool sdr = false;
    //! ... of primaries that Kodi's shaders draw in BT.709 as they are (not BT.2020: such a video goes out as
    //! before, in BT.2020 where "SDR video gamut" asks for it)
    bool primaries = false;
    bool mono = false; //!< ... not 3D (their GUI is never drawn in 3D: Stays())
    //! its renderer draws it under their GUI (Kodi's GLES renderer, which asks for it): another one ends them
    bool drawn = false;
    bool surface = false; //!< the output keeps its surface for it (the 8-bit buffers of the transport)
  };

  /*!
   * \brief Hades: the white of the GUI ("GUI and subtitle brightness in HDR", percent of 203 cd/m2) in Dolby
   *        Vision Low-Latency, which the display shows as it is sent, mapping nothing: never above the peak of
   *        its Low-Latency target (peakNits), the menus' and the GUI's over a video alike. The whole GUI is
   *        scaled, as a display shows SDR at its own white, never clipped; within the 25 % that the composite
   *        takes. A peak that is not known leaves the white as it is.
   */
  static int LowLatencyWhite(int white, double peakNits)
  {
    if (!(peakNits > 0.0) || !std::isfinite(peakNits))
      return white;
    const int most = static_cast<int>(std::floor(100.0 * peakNits / 203.0));
    return std::max(25, std::min(white, most));
  }
  //! Whether a picture may go out with them, as its renderer asks before its output is set up
  static bool SdrPicture(const Sdr& v) { return v.open && v.sdr && v.primaries && v.mono && v.signal; }

  //! Whether they carry an SDR video whose output is set up now (SetVideoOutput()): else they end, as for any
  //! other video
  static bool CarriesSdr(const Sdr& v) { return SdrPicture(v) && v.drawn && v.surface; }

  //! The wait after a failure: 30 s after the first, 5 minutes after the second; after the third, until the
  //! display changes, the setting is turned off and on again, or Kodi starts again (Forgive()).
  static constexpr int64_t FIRST_WAIT_MS = 30000;
  static constexpr int64_t SECOND_WAIT_MS = 300000;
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

  //! A reason is told in the log when it is another one than the last told (NONE included: it is told
  //! that they start)
  bool Tell(Why why)
  {
    if (m_told == why && m_toldOnce)
      return false;
    m_told = why;
    m_toldOnce = true;
    return true;
  }
  void TellAgain() { m_toldOnce = false; }

  static const char* Text(Why why)
  {
    switch (why)
    {
      case Why::NONE:
        return "they can";
      case Why::SETTING:
        return "the setting is off";
      case Why::NATIVE_OFF:
        return "native Dolby Vision output is turned off (System > Dolby Vision)";
      case Why::DISABLED:
        return "native Dolby Vision output is disabled after a failure of a video";
      case Why::SIGNAL:
        return "the display is sent Dolby Vision Low-Latency, and the peak and primaries of its Low-Latency "
               "target (the display's, or those set by hand) cannot be used";
      case Why::WINDOW:
        return "the menus are not at 3840x2160 (System > Display > Resolution), in an 8-bit window with "
               "OpenGL ES 3";
      case Why::DISPLAY:
        return "native Dolby Vision output is not possible in the mode of the menus (the line of native "
               "output above says why)";
      case Why::VIDEO:
        return "a video or a game plays, or one opens";
      case Why::BUSY:
        return "the output still carries what a video left (HDR signalling, a change of mode that waits)";
      case Why::ASLEEP:
        return "the display is put to sleep, or the system has just woken";
      case Why::REGIONS:
        return "advancedsettings.xml asks for partial redraws of the GUI (algorithmdirtyregions 1 or 2), "
               "which the menus in Dolby Vision cannot take";
      case Why::STEREO:
        return "the GUI is drawn in stereoscopic 3D";
      case Why::LOOK:
        return "the display sent a hot-plug event: it is looked at again first";
      case Why::FAILED:
        return "they failed, and are tried again later (after 30 s, then after 5 minutes, then when the "
               "display changes or the setting is turned off and on)";
      case Why::NOT_KEPT:
        return "the user did not keep them in Dolby Vision in this signal (the answer to the question for it "
               "was not yes); turning the setting off and on asks again";
      case Why::SDR_OFF:
        return "SDR videos in Dolby Vision was turned off while an SDR video went out with them: the video "
               "goes out in SDR";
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
