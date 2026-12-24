/*
 *  Copyright (C) 2026 Hades
 *  This file is part of LibreELEC Hades. It is not in Kodi as Team Kodi publishes it.
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "windowing/WholeMultiple.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <optional>
#include <string_view>

namespace KODI::WINDOWING::GBM::VRR_VIDEO
{

/*!
 * \brief Hades: a video at its own rate with the display's variable refresh rate, in the mode of the
 *        menus (System > Display, "Video at its own rate with VRR": videoscreen.hadesvrrvideomode,
 *        Mode: off by default; where the display has no mode at the video's rate; always)
 *
 * Kodi changes the mode of the display to the frame rate of a video ("Adjust display refresh rate"),
 * and the display goes black for that change, when the video starts and when it stops. A display
 * with VRR starts a refresh when a picture arrives, within its VRR range: the mode of the menus can
 * stay, and each picture of the video be shown at its own time. Below the display's VRR minimum each
 * picture goes twice or more (a whole multiple k of the frame rate, so that no refresh waits longer
 * than the display allows): 23.976 fps goes at 47.952 Hz to a display whose VRR starts at 40 Hz.
 *
 * Kodi then presents at that rate (CWinSystemGbm: the window system, Kodi's clock and the frame
 * rate that the render manager sees are the rate's, as with a mode at that rate), and the time of
 * each picture is kept one of three ways (Pacing):
 *  - MEDIA: Media VRR of NVIDIA's Blackwell (NV_VRR_MEDIA, NV_VRR_MEDIA_TARGET of nvidia-drm,
 *    nvidia-open-kernel-modules-9076): the display engine keeps the rate, fractional, by itself;
 *  - FLIP_TIME: every flip carries its time (NV_FLIP_TIME_RAW_NS, same patch), and the display engine
 *    holds it until then (NVIDIA from Turing on);
 *  - TIMER: Kodi waits until the time of each flip and then commits it (amdgpu, and NVIDIA without
 *    the patch).
 * Each way is measured while it runs: the intervals between the refreshes against those asked for
 * (CIntervals), in kodi.log every 30 seconds and at the end. A FLIP_TIME that the driver does not
 * hold to goes on as TIMER, and the log says so. Whether VRR came on at all is measured in the first
 * second of the video (CStartCheck): where the refreshes stay at the mode's rate, the video plays in
 * the mode Kodi chose, as without this setting.
 *
 * The setting has three values (Mode):
 *  - OFF, the default: nothing of this; every mode set of Kodi as without it (and, on NVIDIA, HDMI VRR
 *    left off in all of them while "HDMI variable refresh rate (VRR)" is off: CHdmiVrrOff);
 *  - NO_MODE, only where the display leaves no other way (Automatic()): Kodi's own choice of a mode
 *    (its whitelist, the user's or its default) stays in the mode of the menus, whose refresh is no
 *    whole multiple of the frame rate, and no mode of the display, at any resolution, is at the frame
 *    rate or twice it (DisplayHasModeFor()). A display with a mode at the video's rate (the LG C5 at
 *    3840x2160 and 23.976 Hz) gets its change of mode, which shows the video exactly without VRR.
 *    AutoForDisplay() leaves VRR to the driver in the mode sets of the menus of a display without
 *    such modes;
 *  - ALWAYS, asked before Kodi's choice (TakesBeforeKodi()): on any display, wherever Decide() says
 *    yes, the mode of the menus stays and the screen does not go black when a video starts or stops;
 *    every mode set leaves VRR to the driver (VrrInModeSets()).
 * Whether a display applies the VRR that the source sends cannot be known: HDMI gives the sink no
 * register for it (its SCDC has none), and its EDID declares VRR whether its own VRR setting is on or
 * not (the LG C5). What the source sends is measured here (CStartCheck). With VRR on in the display,
 * its own information shows the rate of the flips: an LG C5 says 47 Hz for
 * 23.976 fps at 47.952 Hz and a Samsung Odyssey G60SD 72 Hz for 71.928 Hz (before,
 * with their VRR settings as they were then, 120 and 359.999 Hz, the rates of the modes). The player
 * information says the rate of the flips too, measured by their out-fences (CFlipRate, ShownRefresh()).
 *
 * On AMD direct HDMI, HDR10+ titles also need the user's permission and a matching display.
 * On NVIDIA, HDR10+ only where the driver sends its InfoFrame in a slot that the VRR packet does not take
 * (NV_HDR10PLUS_WITH_VRR of nvidia-drm, nvidia-open-kernel-modules-9082: Ada and Blackwell; on
 * Turing and Ampere the EMP of HDMI VRR takes the one slot of HDR10+). A Dolby Vision video that does
 * not go out as Dolby Vision (the display has none, or the user chose another output) goes out as
 * HDR10, HDR10+ or SDR: it is taken as HDR10+ is, where the driver has that slot, and not where it
 * could go out as HLG. Never for native Dolby Vision (NativeDolbyVisionWhy()), HDR10+ elsewhere, HLG,
 * 3D, a video not known to be progressive, or a video whose kind is not known: those change the mode
 * as before, and so does anything this cannot do exactly (Decide()). Nothing of Kodi is here: a test
 * runs it on the host.
 */

constexpr const char* SETTING = "videoscreen.hadesvrrvideomode";
//! The boolean that it took over (1.1 test builds: on was ALWAYS), kept hidden for those builds
constexpr const char* OLD_SETTING = "videoscreen.hadesvrrvideo";

//! The values of the setting (videoscreen.hadesvrrvideomode)
enum class Mode
{
  OFF = 0, //!< the default: nothing of this
  NO_MODE = 1, //!< where the display has no mode at the video's rate (Automatic())
  ALWAYS = 2, //!< wherever Decide() takes it, before Kodi's choice of a mode
};

//! The value of the setting (one that is none of the options is OFF)
constexpr Mode ModeOf(int value)
{
  return value == static_cast<int>(Mode::NO_MODE)  ? Mode::NO_MODE
         : value == static_cast<int>(Mode::ALWAYS) ? Mode::ALWAYS
                                                   : Mode::OFF;
}

//! The boolean of the builds before the setting had three values: on was "always", off was off
//! (TakeOver() of settings/SettingTakeOver.h, when the settings are loaded)
inline int ModeFromOld(bool on)
{
  return static_cast<int>(on ? Mode::ALWAYS : Mode::OFF);
}
inline bool ModeToOld(int mode)
{
  return ModeOf(mode) == Mode::ALWAYS;
}

//! The video is asked for before Kodi's choice of a mode: only with ALWAYS (with NO_MODE only after
//! it, Automatic())
constexpr bool TakesBeforeKodi(Mode mode)
{
  return mode == Mode::ALWAYS;
}

struct RefreshRange
{
  int minHz;
  int maxHz;
};

// Keep the rate decision and the search for another resolution on the same
// range. On native HDMI amdgpu falls back to the HDMI Forum block if the
// FreeSync span is at most 10 Hz. Do not invent an unreported upper bound.
constexpr RefreshRange PlaybackRange(bool nvidia,
                                     bool amdHdmi,
                                     RefreshRange freeSync,
                                     RefreshRange forum)
{
  if (nvidia || freeSync.minHz <= 0)
    return forum;
  if (amdHdmi && freeSync.maxHz - freeSync.minHz <= 10 && forum.minHz > 0)
    return forum;
  return freeSync;
}

//! nvidia-drm: the time of a flip, in ns of CLOCK_MONOTONIC_RAW (nvidia-open-kernel-modules-9076)
constexpr const char* FLIP_TIME_RAW_NS = "NV_FLIP_TIME_RAW_NS";
//! nvidia-drm: Media VRR for the mode set of the head, where the GPU has it (same patch)
constexpr const char* VRR_MEDIA = "NV_VRR_MEDIA";
//! nvidia-drm, read-only, of the connector: 1 where HDR10+ goes out over HDMI in a slot that the
//! EMP of HDMI VRR does not take (nvidia-open-kernel-modules-9082)
constexpr const char* HDR10PLUS_WITH_VRR = "NV_HDR10PLUS_WITH_VRR";

//! Read-only, on the HDMI connector. Separate slots, not a statement about the receiver.
constexpr const char* AMD_HDR10PLUS_VRR = "AMD_HDR10PLUS_VRR";

constexpr bool AmdPacketSlots(std::string_view driver,
                              std::string_view connector,
                              std::optional<uint64_t> slots,
                              bool vsif,
                              bool vrr)
{
  return driver == "amdgpu" && connector == "HDMI-A" && slots == 1 && vsif && vrr;
}

// An explicit choice for an HDR10+ title. Do not change how Dolby Vision
// titles are handled, even when they might be converted to HDR10+.
constexpr bool AmdHdr10PlusVrr(WholeMultipleVideo video, bool allowed, bool slots, bool receiver)
{
  return video == WholeMultipleVideo::HDR10PLUS && allowed && slots && receiver;
}

//! nvidia-drm: the rate of Media VRR that the flips ask for (Hz << 1, bit 0 for 1.001)
constexpr const char* MEDIA_TARGET = "NV_VRR_MEDIA_TARGET";
//! nvidia-drm, read-only: whether the last flip of the head went out with VRR active in NVKMS (bit 0),
//! and the VRR of the timings of its mode set (bits 8-15: 0 none, 1 gaming, 2 media)
//! (nvidia-open-kernel-modules-9079)
constexpr const char* VRR_ACTIVE = "NV_VRR_ACTIVE";
//! The rate is at least this much above the display's VRR minimum, so that no refresh comes as late
//! as the display's longest frame, where the driver would repeat the picture by itself
constexpr double MIN_MARGIN = 1.05;
//! The refresh rate of a mode that NVKMS gives VRR: 50 Hz and 720 lines (nvGetAllowedDpyVrrType()),
//! and 110 % of the display's VRR minimum (nvAdjustHwModeTimingsForVrrEvo())
constexpr double NVIDIA_VRR_MIN_REFRESH = 49.995;
constexpr int NVIDIA_VRR_MIN_LINES = 720;
constexpr double NVIDIA_VRR_MIN_FACTOR = 1.1;

//! How the time of each picture is kept
enum class Pacing
{
  NONE,
  MEDIA, //!< Media VRR: the display engine keeps the rate
  FLIP_TIME, //!< the display engine holds each flip until its time
  TIMER, //!< Kodi waits until the time of each flip
};

constexpr const char* PacingName(Pacing pacing)
{
  switch (pacing)
  {
    case Pacing::MEDIA:
      return "Media VRR: the display engine keeps the rate";
    case Pacing::FLIP_TIME:
      return "each flip held by the display engine until its time";
    case Pacing::TIMER:
      return "each flip committed at its time by Kodi";
    case Pacing::NONE:
      break;
  }
  return "none";
}

//! The target of Media VRR for a rate: the rate in Hz shifted left by one, with bit 0 for the
//! divider of 1.001; 0 where the rate is neither a whole number of Hz nor one divided by 1.001
inline unsigned int MediaTarget(double rate)
{
  if (!(rate > 0.0) || !std::isfinite(rate))
    return 0;
  for (unsigned int divider = 0; divider < 2; ++divider)
  {
    const double hz = divider ? rate * 1.001 : rate;
    const double whole = std::round(hz);
    if (whole >= 1.0 && whole <= 1023.0 && std::fabs(hz - whole) < 1e-3)
      return static_cast<unsigned int>(whole) << 1 | divider;
  }
  return 0;
}

/*!
 * \brief Whether a refresh rate is a whole multiple (1 to 16 times) of a frame rate, within 200 ppm:
 *        a mode that shows each picture the same number of refreshes. 1000/1001 apart is 999 ppm,
 *        so 119.999 Hz is no multiple of 23.976 fps (it is of 24), and the few ppm of a mode's own
 *        clock (23.975758 Hz for 23.976) are.
 */
inline bool WholeMultipleOf(double refresh, double fps)
{
  if (!(refresh > 0.0) || !(fps > 0.0) || !std::isfinite(refresh) || !std::isfinite(fps))
    return false;
  const double k = std::round(refresh / fps);
  return k >= 1.0 && k <= 16.0 && std::fabs(refresh - k * fps) <= refresh * 200e-6;
}

//! The frame rate of films, which the modes of a display are looked at for (AutoForDisplay())
constexpr double FILM_FPS = 24000.0 / 1001.0;

/*!
 * \brief Whether a display has a mode at a frame rate, or at twice it, at any resolution: the modes
 *        that Kodi changes to for a video ("Adjust display refresh rate": the rate itself, double;
 *        within 200 ppm, so 23.976 is not 24). The refresh rates are those of all the modes of the
 *        display, progressive and 2D. No mode known: taken as having one (nothing is done then).
 */
template<typename Rates>
bool DisplayHasModeFor(const Rates& refreshes, double fps)
{
  if (!(fps > 0.0) || !std::isfinite(fps))
    return true;
  bool any = false;
  for (const double refresh : refreshes)
  {
    any = true;
    for (const double k : {1.0, 2.0})
      if (refresh > 0.0 && std::fabs(refresh - k * fps) <= refresh * 200e-6)
        return true;
  }
  return !any;
}

/*!
 * \brief Whether a video goes at its own rate with VRR after Kodi's choice: "Video at its own rate
 *        with VRR" is "Where the display has no mode at the video's rate" (setting: Mode::NO_MODE),
 *        Kodi's own choice of a mode stays in the mode of the menus
 *        (kodiStays), whose refresh rate is no whole multiple of the frame rate, and the display has
 *        no mode at the frame rate or twice it at any resolution (hasMode: DisplayHasModeFor()).
 *        A Samsung Odyssey G60SD has no mode of 24, 48 or 72 Hz: 23.976 fps went at a
 *        fixed 359.999 Hz, a refresh more for one picture every 2.8 s. The LG C5 has 3840x2160 at
 *        23.976 Hz: never there, also with the menus in 2560x1440, where Kodi's default whitelist
 *        does not reach that mode for a video of 1920x1080. Decide() then says whether VRR can do
 *        it, and the first flips whether it came on (CStartCheck: where it did not, as before).
 */
inline bool Automatic(bool setting, bool kodiStays, double menusRefresh, double fps, bool hasMode)
{
  return setting && kodiStays && !hasMode && !WholeMultipleOf(menusRefresh, fps);
}

/*!
 * \brief Whether Kodi's choice counts as staying in the mode of the menus for Automatic() (kodiStays):
 *        it is the mode of the menus, or the video goes at its own rate in the mode of its size
 *        ("Adjust display resolution", VIDEO_SIZE::ChooseForVrr()) and the output is in that mode now.
 *        Kodi asks again once the first picture comes (CRenderManager::GetResolution()), from the mode
 *        on the output: from 1920x1080 at 359.986 Hz, on a monitor without modes at the rate of films
 *        (a Samsung Odyssey G60SD), its whitelist takes the 3:2 pulldown of 1920x1080 at 59.940 Hz,
 *        which is not the mode of the menus. Asked from the menus, the answer was VRR in the mode of
 *        the video's size; asked again, it was 1920x1080 at 59.940 Hz with a fixed refresh, a second
 *        change of mode, and 3:2 pulldown. Now the second answer is the first one.
 */
constexpr bool KodiStays(bool choiceIsMenus, bool sizedMode, bool outputInSizedMode)
{
  return choiceIsMenus || (sizedMode && outputInSizedMode);
}

/*!
 * \brief Whether CResolutionUtils::ChooseBestResolution() asks again after Kodi's choice (Automatic()):
 *        never for native Dolby Vision, whose mode is its transport mode at the rate Kodi chose
 *        (FindDVTransportResolution()), nor for 3D. With "Always" asked first and refused
 *        (NativeDolbyVisionWhy()), native Dolby Vision gets Kodi's choice: the change of mode to its
 *        rate, never the fixed refresh of the menus.
 */
constexpr bool AskedAfterKodi(bool nativeDV, bool is3D)
{
  return !nativeDV && !is3D;
}

/*!
 * \brief Whether the mode sets of the menus leave VRR to the driver for it (CHdmiVrrOff::Allowed()):
 *        the setting is Mode::NO_MODE, the display declares VRR, and it has no mode at the rate of
 *        films or twice it at any resolution (the refreshes of all its modes). A TV with modes of 24
 *        Hz (the LG C5) has them: its mode sets stay as they are.
 */
template<typename Rates>
bool AutoForDisplay(bool setting, bool displayVrr, const Rates& refreshes)
{
  return setting && displayVrr && !DisplayHasModeFor(refreshes, FILM_FPS);
}

/*!
 * \brief Whether Kodi's mode sets leave HDMI VRR to the driver for a video at its own rate
 *        (CHdmiVrrOff::Allowed(), and Media VRR in the mode sets of the menus on Blackwell): every
 *        one with ALWAYS, as the 1.1 test builds did with their setting on; with NO_MODE only on a
 *        display where it applies (AutoForDisplay()); never with OFF, the default, so that every mode
 *        set is as without the setting.
 */
template<typename Rates>
bool VrrInModeSets(Mode mode, bool displayVrr, const Rates& refreshes)
{
  return mode == Mode::ALWAYS ||
         (mode == Mode::NO_MODE && AutoForDisplay(true, displayVrr, refreshes));
}

//! What Decide() is told
struct Query
{
  //! the setting takes this video: ALWAYS, or NO_MODE where Automatic() says so
  bool setting = false;
  float fps = 0.0f; //!< the frame rate that Kodi chooses the mode for
  bool progressive = false; //!< CDVDStreamInfo::progressive, as the render manager keeps it
  bool is3D = false;
  bool nativeDV = false; //!< the video goes out as native Dolby Vision
  WholeMultipleVideo video = WholeMultipleVideo::UNKNOWN;
  bool vrrCapable = false; //!< the connector's vrr_capable is 1
  bool crtcVrrEnabled = false; //!< the CRTC has VRR_ENABLED
  bool nvidia = false; //!< nvidia-drm: the mode of the menus has VRR only by NVKMS's rule
  bool hdmiVrrAllowed = true; //!< CHdmiVrrOff::Allowed() (NVIDIA: VRR in the mode sets)
  //! NV_HDMI_VRR_OFF is 1 in the mode of the menus: it was set while VRR was not allowed, and
  //! keeps a fixed refresh whatever the flips ask for until the next mode set
  bool hdmiVrrOffInMode = false;
  bool flipTime = false; //!< the CRTC has NV_FLIP_TIME_RAW_NS
  bool media = false; //!< the CRTC has NV_VRR_MEDIA_TARGET, and NV_VRR_MEDIA is 1 in its mode
  //! The driver has separate slots, and policy allows the combination on this link.
  bool hdr10PlusWithVrr = false;
  //! a Dolby Vision video that does not go out natively may go out as HLG: its stream or its base
  //! layer is HLG (DVBRIDGE::StreamOutputMayBeHlg())
  bool dvMayBeHlg = false;
  int vrrMin = 0; //!< the display's VRR range, in Hz (0: not known)
  int vrrMax = 0;
  float guiRefresh = 0.0f; //!< the mode of the menus, which stays
  int guiLines = 0;
  bool guiInterlaced = false;
  bool gui3D = false;
};

//! What Decide() said
struct Verdict
{
  bool use = false; //!< the video goes at its own rate, in the mode of the menus
  int multiple = 0; //!< k: each picture is shown k times
  double rate = 0.0; //!< k times the frame rate
  Pacing pacing = Pacing::NONE;
  unsigned int mediaTarget = 0; //!< Pacing::MEDIA: MediaTarget(rate)
  //! why not (for the log); nullptr with the setting off: then nothing is said
  const char* why = nullptr;
};

/*!
 * \brief Why native Dolby Vision output never goes at its own rate with VRR, and keeps its change of
 *        mode to the video's rate (the same as with the setting off, never the fixed refresh of the
 *        menus). Looked at for an LG C5:
 *  - its transport needs a mode of its own: 3840x2160 at 23.976 to 60 Hz (IsTransportMode() of
 *    DVPlaybackPolicy.h), so with the menus at 120 Hz a change of mode comes anyway, and the change to
 *    the video's rate shows it exactly;
 *  - no display says that it takes Dolby Vision with VRR: the Dolby block of the EDID has no field for
 *    it, nor has the HDMI Forum block (VRR range, ALLM, QMS and the like), and the LG C5 declares Dolby
 *    Vision Standard with Quick Frame Transport off and only Low-Latency in its game configuration;
 *  - nothing in the signal tells the source that the display decodes the tunnel at a varying refresh:
 *    a display that does not shows a wrong picture, which no check here can see (CStartCheck measures
 *    the output, not the picture), so it would not be fail-closed.
 * The packets themselves would fit (NVKMS sends the Dolby InfoFrame in the vendor slot and the EMP of
 * HDMI VRR in the generic one), and the tunnel carries the metadata of each picture in its pixels.
 */
constexpr const char* NativeDolbyVisionWhy()
{
  return "the video goes out as native Dolby Vision, which changes the mode to its rate as always "
         "(its transport needs 3840x2160 at up to 60 Hz, and no display declares Dolby Vision with "
         "VRR)";
}

/*!
 * \brief Whether a video goes at its own rate with VRR in the mode of the menus, at which rate and
 *        how its time is kept. With the setting off the answer is "no, and nothing to say": the
 *        caller goes on with Kodi's choice exactly as before.
 */
inline Verdict Decide(const Query& q)
{
  Verdict v;
  if (!q.setting)
    return v;
  // (a Dolby Vision video that does not go out natively goes out as HDR10, HDR10+ or SDR)
  const bool dvOther = q.video == WholeMultipleVideo::DOLBY_VISION && !q.nativeDV;
  if (q.nativeDV)
    v.why = NativeDolbyVisionWhy();
  else if (dvOther && !q.hdr10PlusWithVrr)
    v.why =
        "the video is Dolby Vision that goes out as HDR10, HDR10+ or SDR, and the driver has no "
        "slot for an HDR10+ InfoFrame next to the VRR packet (NV_HDR10PLUS_WITH_VRR is not 1: "
        "Turing and Ampere, or another driver)";
  else if (dvOther && q.dvMayBeHlg)
    v.why = "the video is Dolby Vision whose stream or base layer is HLG, which it may go out as: "
            "only SDR, HDR10 and HDR10+ go at their own rate";
  else if (q.video == WholeMultipleVideo::HDR10PLUS && !q.hdr10PlusWithVrr)
    v.why = q.nvidia ? "HDR10+ and VRR need separate slots (NV_HDR10PLUS_WITH_VRR is not 1)"
                      : "HDR10+ and VRR need an enabled, compatible HDMI link";
  else if (q.video == WholeMultipleVideo::HLG)
    v.why = "the video is HLG: only SDR, HDR10 and HDR10+ (where the driver says so) go at "
            "their own rate";
  else if (!WholeMultipleVideoTakes(q.video) &&
           !(q.video == WholeMultipleVideo::HDR10PLUS && q.hdr10PlusWithVrr) && !dvOther)
    v.why = "what the video is was not told";
  else if (q.is3D)
    v.why = "the video is 3D";
  else if (!q.progressive)
    v.why = "the video is not known to be progressive";
  else if (!(q.fps > 0.0f) || !std::isfinite(q.fps))
    v.why = "the video has no frame rate";
  else if (!q.vrrCapable)
    v.why =
        "the output offers no variable refresh rate (vrr_capable is not 1: the display declares "
        "none that the driver takes, or its VRR or FreeSync setting is off)";
  else if (!q.crtcVrrEnabled)
    v.why = "the driver has no VRR_ENABLED on the CRTC";
  else if (q.vrrMin <= 0 || q.vrrMax < q.vrrMin)
    v.why = "the VRR range of the display is not known";
  else if (!(q.guiRefresh > 0.0f) || q.guiInterlaced || q.gui3D)
    v.why = "the mode of the menus is interlaced or 3D, or has no refresh rate";
  else if (q.nvidia && !q.hdmiVrrAllowed)
    v.why = "\"HDMI variable refresh rate (VRR)\" is off in System > Display";
  else if (q.nvidia && q.hdmiVrrOffInMode)
    v.why = "the mode of the menus was set with HDMI VRR off (before \"Video at its own rate with "
            "VRR\" took this display): the next change of mode allows it";
  else if (q.nvidia && (q.guiLines < NVIDIA_VRR_MIN_LINES ||
                        static_cast<double>(q.guiRefresh) < NVIDIA_VRR_MIN_REFRESH ||
                        static_cast<double>(q.guiRefresh) < NVIDIA_VRR_MIN_FACTOR * q.vrrMin))
    v.why =
        "the mode of the menus has no VRR on NVIDIA (it needs 50 Hz, 720 lines and 110 % of the "
        "display's VRR minimum)";
  if (v.why)
    return v;

  const double fps = static_cast<double>(q.fps);
  const int k = std::max(1, static_cast<int>(std::ceil(q.vrrMin * MIN_MARGIN / fps - 1e-9)));
  const double rate = k * fps;
  const double top = std::min(static_cast<double>(q.vrrMax), static_cast<double>(q.guiRefresh));
  if (rate > top + 0.01)
  {
    v.why = "no whole multiple of the frame rate is in the display's VRR range and at or under the "
            "refresh rate of the menus";
    return v;
  }
  v.use = true;
  v.multiple = k;
  v.rate = rate;
  v.mediaTarget = q.media ? MediaTarget(rate) : 0;
  v.pacing = v.mediaTarget ? Pacing::MEDIA : q.flipTime ? Pacing::FLIP_TIME : Pacing::TIMER;
  return v;
}

/*!
 * \brief Whether a refusal holds for the rest of the video: it was refused only because the mode of
 *        the menus was set with HDMI VRR off (Query::hdmiVrrOffInMode). The change of mode of that
 *        video allows VRR again, and Kodi asks again once its first picture comes
 *        (CRenderManager::GetResolution()): taken then, the video went back to the mode of the menus,
 *        a second change of mode (an LG C5 with "Always": 3840x2160 at 23.976
 *        Hz, then at 120 Hz). The video keeps the mode it got; the next one goes with VRR.
 */
inline bool RefusedForModeSetOnly(const Query& q)
{
  if (!q.hdmiVrrOffInMode)
    return false;
  Query without = q;
  without.hdmiVrrOffInMode = false;
  return Decide(without).use;
}

/*!
 * \brief The times of the flips: slot n at first + n periods, in ns of one clock, with no error that
 *        grows with n
 */
class CSchedule
{
public:
  void Start(int64_t firstNs, double periodNs)
  {
    m_first = firstNs;
    m_period = periodNs;
    m_next = 0;
  }
  void Stop() { m_period = 0.0; }
  bool Started() const { return m_period > 0.0; }
  double Period() const { return m_period; }
  int64_t First() const { return m_first; }
  int64_t Time(uint64_t n) const
  {
    return m_first + static_cast<int64_t>(std::llround(static_cast<double>(n) * m_period));
  }
  /*!
   * \brief The slot of the next flip: the one after the last, or, where that one is already closer
   *        to now than margin, the first one that is not (the slots in between are missed, counted
   *        in skipped)
   */
  uint64_t Take(int64_t nowNs, int64_t marginNs, uint64_t& skipped)
  {
    skipped = 0;
    uint64_t n = m_next;
    if (m_period > 0.0 && Time(n) < nowNs + marginNs)
    {
      const double behind = static_cast<double>(nowNs + marginNs - m_first) / m_period;
      uint64_t m = behind > 0.0 ? static_cast<uint64_t>(std::ceil(behind)) : 0;
      while (Time(m) < nowNs + marginNs)
        ++m;
      if (m > n)
      {
        skipped = m - n;
        n = m;
      }
    }
    m_next = n + 1;
    return n;
  }

private:
  int64_t m_first = 0;
  double m_period = 0.0;
  uint64_t m_next = 0;
};

/*!
 * \brief How exact the presentation is: each interval between two refreshes that showed a flip,
 *        against the interval between the times asked for, in steps of 10 us from -20 to +30 ms
 *        (what falls outside is counted at the edge). The constant delay from a time to its refresh
 *        is the same for every flip and leaves no trace here; a picture shown early or late does.
 */
class CIntervals
{
public:
  static constexpr int64_t STEP_NS = 10000;
  static constexpr int64_t LOW_NS = -20000000;
  static constexpr size_t BINS = 5000;

  void Add(int64_t errorNs, uint64_t extraRefreshes)
  {
    int64_t bin = (errorNs - LOW_NS) / STEP_NS;
    bin = std::clamp<int64_t>(bin, 0, static_cast<int64_t>(BINS) - 1);
    ++m_bins[static_cast<size_t>(bin)];
    ++m_count;
    m_sum += static_cast<double>(errorNs);
    m_min = m_count == 1 ? errorNs : std::min(m_min, errorNs);
    m_max = m_count == 1 ? errorNs : std::max(m_max, errorNs);
    if (std::llabs(errorNs) > 1000000)
      ++m_over1ms;
    m_extra += extraRefreshes;
  }
  void Reset() { *this = CIntervals(); }
  uint64_t Count() const { return m_count; }
  uint64_t Over1ms() const { return m_over1ms; }
  uint64_t ExtraRefreshes() const { return m_extra; }
  double MeanUs() const { return m_count ? m_sum / m_count / 1000.0 : 0.0; }
  double MinUs() const { return m_min / 1000.0; }
  double MaxUs() const { return m_max / 1000.0; }
  //! the error at quantile p (0 to 1), in us, at the middle of its step
  double QuantileUs(double p) const
  {
    if (!m_count)
      return 0.0;
    const uint64_t rank =
        std::max<uint64_t>(1, static_cast<uint64_t>(std::ceil(p * static_cast<double>(m_count))));
    uint64_t seen = 0;
    for (size_t i = 0; i < BINS; ++i)
    {
      seen += m_bins[i];
      if (seen >= rank)
        return (LOW_NS + static_cast<int64_t>(i) * STEP_NS + STEP_NS / 2) / 1000.0;
    }
    return (LOW_NS + static_cast<int64_t>(BINS) * STEP_NS) / 1000.0;
  }

private:
  std::array<uint32_t, BINS> m_bins{};
  uint64_t m_count = 0;
  double m_sum = 0.0;
  int64_t m_min = 0;
  int64_t m_max = 0;
  uint64_t m_over1ms = 0;
  uint64_t m_extra = 0;
};

//! A presentation is taken as exact where 99 % of its intervals are within this of the ones asked
//! for: an eighth of the time that the display takes to draw one refresh from top to bottom at 120
//! Hz (2160 of 2250 lines of 8.33 ms: 8.0 ms), over which every picture already reaches the screen
constexpr double EXACT_P99_US = 1000.0;

//! FLIP_TIME: after this many intervals, a median this much shorter than asked means that the
//! driver does not hold the flips (they go out as soon as they come): TIMER from then on
constexpr uint64_t FLIP_TIME_TRUST_AFTER = 48;
constexpr double FLIP_TIME_UNTRUSTED_US = -2000.0;

/*!
 * \brief Whether this flip of the window is paced as the video at its own rate
 *        (CWinSystemGbm::PaceVrrVideo()): it is wanted (Decide()), the CRTC is known, the window shows
 *        the full-screen video, the player has a video on its way to the screen
 *        (CApplicationPlayer::IsRenderingVideo(): a renderer configured for it, paused or not) and the
 *        output is not native Dolby Vision.
 *
 * How the renderer reaches the screen takes no part. 1.1 asked for the video layer
 * (IsRenderingVideoLayer(), set from VideoBypassesFramebuffer()), which is true only for a renderer
 * that gives the video a DRM plane of its own; Kodi's GLES renderer (CLinuxRendererGLES, what VAAPI
 * on NVIDIA and AMD goes through) draws the video into the framebuffer of the window, and says false
 * there: VRR was never turned on, and the video went at a fixed refresh in the mode of the menus
 * (an RTX 4080 SUPER and an LG C5, kodi.log: "goes at its own rate" with no
 * "VRR video: on").
 */
inline bool Paced(bool wanted, bool crtc, bool fullScreenVideo, bool videoRendering, bool nativeDV)
{
  return wanted && crtc && fullScreenVideo && videoRendering && !nativeDV;
}

//! What became of VRR for a video at its own rate (CStartCheck), for kodi.log and the player
//! information (hades.out.vrr)
enum class Applied
{
  NONE = -1, //!< no video at its own rate
  CHECKING = 0, //!< asked for; its first second is being measured
  FOLLOWS, //!< the refreshes of the output follow the flips: VRR is on at the output
  SAME_RATE, //!< the rate of the video is the refresh rate of the mode: a fixed refresh is the same
  FIXED, //!< the refreshes stayed at the mode's rate: the mode changes to the video's as before
  NOT_KEPT, //!< the driver read VRR_ENABLED back as 0: the mode changes to the video's as before
  UNMEASURED, //!< no interval could be measured in UNMEASURED_NS: the mode changes as before
  DRIVER_OFF, //!< the driver says that VRR is not active on the head (NV_VRR_ACTIVE): as before
  //! the driver says that VRR is active, but the out-fences show the flips at the mode's refresh
  OUTPUT_FIXED,
};

constexpr const char* AppliedName(Applied applied)
{
  switch (applied)
  {
    case Applied::CHECKING:
      return "checking";
    case Applied::FOLLOWS:
      return "follows";
    case Applied::SAME_RATE:
      return "samerate";
    case Applied::FIXED:
    case Applied::NOT_KEPT:
    case Applied::UNMEASURED:
    case Applied::DRIVER_OFF:
    case Applied::OUTPUT_FIXED:
      return "fixed";
    case Applied::NONE:
      break;
  }
  return "";
}

/*!
 * \brief The rate of the flips of a video at its own rate as they went out, for the player
 *        information: the median of the last WINDOW intervals between the out-fences of two flips
 *        asked one slot apart (the kernel's time of each one's completion, CWinSystemGbm::VrrVideoFenced();
 *        the vblanks of the CRTC where a driver gives no out-fence). A slot that a late flip missed is
 *        no refresh rate and is left out; the median keeps a late flip from moving the rate. With VRR
 *        on, each flip is a refresh of the display: this is the rate it gets, which its own information
 *        shows (an LG C5 47 Hz and a Samsung Odyssey G60SD 72 Hz, where the
 *        player information said 120 and 359.999 Hz, the rates of the modes).
 */
class CFlipRate
{
public:
  static constexpr size_t WINDOW = 96;
  static constexpr size_t MIN_INTERVALS = 24;

  void Reset() { *this = CFlipRate(); }
  //! \return whether the interval counts (it was asked one period apart, within a quarter of one)
  bool Add(int64_t actualNs, int64_t askedNs, double periodNs)
  {
    if (!(periodNs > 0.0) || actualNs <= 0 ||
        std::fabs(static_cast<double>(askedNs) - periodNs) > periodNs / 4.0)
      return false;
    m_ring[m_next] = actualNs;
    m_next = (m_next + 1) % WINDOW;
    m_count = std::min(m_count + 1, WINDOW);
    return true;
  }
  size_t Count() const { return m_count; }
  //! the rate in Hz; 0 until MIN_INTERVALS intervals counted
  double Hz() const
  {
    if (m_count < MIN_INTERVALS)
      return 0.0;
    std::array<int64_t, WINDOW> sorted{};
    std::copy(m_ring.begin(), m_ring.begin() + static_cast<std::ptrdiff_t>(m_count),
              sorted.begin());
    const auto middle = sorted.begin() + static_cast<std::ptrdiff_t>(m_count / 2);
    std::nth_element(sorted.begin(), middle, sorted.begin() + static_cast<std::ptrdiff_t>(m_count));
    return *middle > 0 ? 1e9 / static_cast<double>(*middle) : 0.0;
  }

private:
  std::array<int64_t, WINDOW> m_ring{};
  size_t m_next = 0;
  size_t m_count = 0;
};

//! The measured rate within this share of the rate asked for is that rate (the display counts the
//! same): the player information says the rate asked for, which the flips were measured to keep
constexpr double SHOWN_AGREES = 0.02;

//! The refresh rate that the player information says (ShownRefresh())
struct Shown
{
  double hz = 0.0;
  bool vrr = false; //!< the rate of the flips of a video at its own rate with VRR, not the mode's
};

/*!
 * \brief The refresh rate that the display gets, for the player information: where VRR follows a
 *        video at its own rate (Applied::FOLLOWS) and the flips were measured (CFlipRate), their rate:
 *        the rate asked for where the measure agrees with it within SHOWN_AGREES, the measure where it
 *        does not; else the refresh rate of the mode (also while VRR is being checked, or before the
 *        flips are measured). Never a rate that was not measured.
 */
inline Shown ShownRefresh(Applied applied, double modeHz, double askedHz, double measuredHz)
{
  if (applied == Applied::FOLLOWS && askedHz > 0.0 && measuredHz > 0.0 && std::isfinite(measuredHz))
    return {std::fabs(measuredHz - askedHz) <= askedHz * SHOWN_AGREES ? askedHz : measuredHz, true};
  return {modeHz, false};
}

//! What the VRR row of the player information is told (RowValue())
struct RowFacts
{
  Applied applied = Applied::NONE; //!< a video at its own rate: what became of its VRR
  int multiple = 0; //!< ... each picture k times
  //! ... VRR did not come on, and the mode the video plays in has no whole multiple of its rate
  bool refusedNoMode = false;
  bool nativeDV = false; //!< native Dolby Vision has the output
  //! a video plays in a mode with no whole multiple of its rate, and the display has no mode at its
  //! rate or twice it at any resolution (DisplayHasModeFor())
  bool playingNoMode = false;
  std::optional<uint64_t> enabled; //!< VRR_ENABLED of the CRTC
  std::optional<uint64_t> heldOff; //!< NV_HDMI_VRR_OFF of the connector (CHdmiVrrOff)
  //! ... asked for by the settings: neither "HDMI variable refresh rate (VRR)" nor "Video at its own
  //! rate with VRR" leaves VRR to the driver in Kodi's mode sets (CHdmiVrrOff::Allowed())
  bool heldBySetting = false;
  std::optional<uint64_t> capable; //!< vrr_capable of the connector
};

/*!
 * \brief The value of hades.out.vrr (the VRR row of the System page): for a video at its own rate,
 *        what became of it (each picture shown more than once: "repeats", whose text says how many
 *        times and why, below the display's VRR minimum); native Dolby Vision, which changes the mode
 *        ("dv"); VRR on the CRTC ("on"); a video in a mode that does not show it evenly, on a display
 *        with no mode at its rate ("nomode": the case of the Samsung Odyssey G60SD with VRR off); held
 *        off by the settings ("setting") or for HDR10+ ("held"); else what the display and the driver
 *        offer.
 */
inline const char* RowValue(const RowFacts& f)
{
  if (f.applied != Applied::NONE)
  {
    if (f.applied == Applied::FOLLOWS)
      return f.multiple > 1 ? "repeats" : "follows";
    const char* name = AppliedName(f.applied);
    return std::string_view(name) == "fixed" && f.refusedNoMode ? "nomode" : name;
  }
  const bool offered = f.capable && *f.capable;
  const bool held = f.heldOff && *f.heldOff;
  if (f.nativeDV && (offered || held))
    return "dv";
  if (f.enabled && *f.enabled)
    return "on";
  if (f.playingNoMode && offered)
    return "nomode";
  if (held)
    return f.heldBySetting ? "setting" : "held";
  return f.capable ? (*f.capable ? "offered" : "none") : "unknown";
}

/*!
 * \brief Whether VRR is really on, from the first second of a video at its own rate.
 *
 * VRR_ENABLED, the EDID (vrr_capable) and the HDMI Forum block say what the source asks for and what
 * the display says it can do, not what it does: the LG C5 declares HDMI VRR from 40 to 120 Hz with its
 * own VRR setting off, and HDMI 2.1 gives the sink no register that says whether it applies VRR (its
 * SCDC has none; VRR is the source's VTEM alone). What the source does is measured here, where it
 * shows: the vblanks of the CRTC (drmCrtcGetSequence()).
 *  - With VRR on, a refresh starts when a flip comes: one vblank for each flip, at the time asked.
 *  - With a fixed refresh, a flip waits for the next vblank of the mode: at 47.952 Hz in a mode of
 *    120 Hz, 2 or 3 vblanks between flips (the display's own refreshes: modeRefresh / rate - 1 = 1.5 a
 *    flip on average), and intervals of 16.7 or 25 ms where 20.85 ms were asked for.
 * Where the rate is the mode's refresh rate (within SAME_RATE_HZ) a fixed refresh shows the video
 * just as VRR does: nothing to tell apart, and nothing to change.
 *
 * The first SKIP intervals are left out (the commit that turned VRR on, and the first one after it);
 * from then on, once WINDOW_NS have passed with at least MIN_INTERVALS intervals:
 *  - FIXED where the display made more than half the refreshes of its own that a fixed refresh makes
 *    (where that is at least 0.1 a flip), or where more than MAX_OFF_SHARE of the intervals are off
 *    those asked for by more than OFF_US;
 *  - else FOLLOWS.
 * NOT_KEPT at once where the kernel reads VRR_ENABLED back as anything but 1; UNMEASURED where no
 * MIN_INTERVALS could be measured in UNMEASURED_NS. Whether the display shows
 * each picture at the time it comes is not seen from here: that is the display's own setting.
 *
 * nvidia-drm has no vblanks with its defaults (its parameter vblank is off: drm_crtc_get_sequence
 * fails with EOPNOTSUPP), so on NVIDIA nothing above can be measured and every video at its own rate
 * ended UNMEASURED (on an RTX 4080 SUPER, with the VRR packet of the output
 * saying "VRR on"). There the driver says it instead (DriverSays(), NV_VRR_ACTIVE,
 * nvidia-open-kernel-modules-9079): what NVKMS did with the flip, VRR active on the head in its
 * hardware state or not, read after each flip of the first DRIVER_FLIPS. The first DRIVER_SKIP flips
 * are left out (the commit that asks for VRR_ENABLED, whose flip NVKMS activates VRR with); then
 * DRIVER_OFF at the first one that says 0, FOLLOWS once DRIVER_FLIPS said 1. Where the driver says
 * it, the vblanks are not needed.
 *
 * NV_VRR_ACTIVE is the state that NVKMS gave its hardware (one-shot raster), not a measure of the
 * signal. So where the driver says 1, the signal is measured too, where the vblanks are not: the
 * out-fence of each flip (FenceInterval(): the kernel's time of the flip's completion, against the
 * time asked for it). With a fixed refresh a flip completes at the next refresh of the mode: at
 * 47.952 Hz in a mode of 120 Hz, intervals of 16.7 or 25 ms where 20.85 ms were asked for, every one
 * off by 4.2 ms; with VRR each one is the interval asked for. OUTPUT_FIXED where more than
 * MAX_OFF_SHARE of the FenceInterval()s after FENCE_SKIP are off by over OFF_NS once WINDOW_NS have
 * passed with MIN_INTERVALS of them, FOLLOWS where not, UNMEASURED where none came in UNMEASURED_NS.
 * Where a fixed refresh would itself be off in fewer than twice MAX_OFF_SHARE of the intervals
 * (FenceTells(): the mode's rate nearly a whole multiple of the video's, as 359.999 Hz and 71.928 Hz:
 * one refresh in 196 is longer), the fences cannot tell the two apart, and a fixed refresh shows the
 * video nearly as evenly: the driver's word holds there. The out-fences of an LG C5,
 * read by CPresentLag, came within 1.3 to 1.6 ms of the player's clock over 410 to 1392
 * pictures of video at its own rate at 47.952 Hz in modes of 120 Hz, where a fixed refresh would
 * have spread them over its 8.3 ms.
 *
 * Pure: a test runs it on the host (vrr_video_test.cpp).
 */
class CStartCheck
{
public:
  static constexpr int64_t WINDOW_NS = 1000000000;
  //! with fewer than MIN_INTERVALS by then (vblanks that cannot be read): not measured, which is
  //! not taken as VRR on
  static constexpr int64_t UNMEASURED_NS = 5 * WINDOW_NS;
  static constexpr uint64_t SKIP = 2;
  static constexpr uint64_t MIN_INTERVALS = 12;
  static constexpr double SAME_RATE_HZ = 0.05;
  static constexpr int64_t OFF_NS = 1000000;
  static constexpr double MAX_OFF_SHARE = 0.25;
  static constexpr double MIN_FIXED_EXTRA = 0.1;
  //! NV_VRR_ACTIVE: the flips left out, and those that must say 1 after them
  static constexpr uint64_t DRIVER_SKIP = 1;
  static constexpr uint64_t DRIVER_FLIPS = 3;
  //! the out-fences: the intervals left out (the commit that turned VRR on, and the next)
  static constexpr uint64_t FENCE_SKIP = 2;

  void Start(int64_t nowNs, double rate, double modeRefresh)
  {
    *this = CStartCheck();
    m_startNs = nowNs;
    m_rate = rate;
    m_modeRefresh = modeRefresh;
    m_started = true;
  }
  /*!
   * \brief An interval between the out-fences of two flips that went out (the kernel's time of each
   *        flip's completion), against the interval between the times asked for them
   */
  void FenceInterval(int64_t errorNs)
  {
    if (!m_started)
      return;
    if (m_fenceSeen++ < FENCE_SKIP)
      return;
    ++m_fenceCount;
    if (errorNs > OFF_NS || errorNs < -OFF_NS)
      ++m_fenceOff;
  }
  /*!
   * \brief The share of intervals that a fixed refresh at the mode's rate puts off the ones asked
   *        for by more than OFF_NS: a flip waits for the next refresh, so the intervals are whole
   *        numbers of refreshes, the shorter one off by f and the longer one by (1 - f) refreshes,
   *        where f is the fraction of a refresh in the interval asked for, the longer one a share f
   *        of the time
   */
  double FixedFenceOffShare() const
  {
    if (!(m_rate > 0.0) || !(m_modeRefresh > 0.0))
      return 0.0;
    const double refreshNs = 1e9 / m_modeRefresh;
    const double ratio = m_modeRefresh / m_rate;
    const double f = ratio - std::floor(ratio);
    double share = 0.0;
    if (f * refreshNs > OFF_NS)
      share += 1.0 - f;
    if ((1.0 - f) * refreshNs > OFF_NS)
      share += f;
    return share;
  }
  //! whether the out-fences can tell VRR from a fixed refresh here
  bool FenceTells() const { return FixedFenceOffShare() > 2.0 * MAX_OFF_SHARE; }
  //! VRR_ENABLED as the kernel reads it back after the first commit that asked for it (nothing:
  //! not read)
  void KernelSays(std::optional<uint64_t> vrrEnabled) { m_readBack = vrrEnabled; }
  /*!
   * \brief NV_VRR_ACTIVE after a flip that went out (nothing: the driver has no such property, or it
   *        could not be read). Bit 0: VRR active on the head for that flip.
   */
  void DriverSays(std::optional<uint64_t> active)
  {
    if (!m_started || !active)
      return;
    m_driverKnown = true;
    if (m_driverSeen++ < DRIVER_SKIP)
      return;
    if ((*active & 1) == 0)
      m_driverOff = true;
    else
      ++m_driverOn;
  }
  //! An interval between two flips that each showed: the vblanks between them (1: none of the
  //! display's own) and its time against the one asked for
  void Interval(uint64_t vblanks, int64_t errorNs)
  {
    if (!m_started || vblanks == 0)
      return;
    if (m_seen++ < SKIP)
      return;
    ++m_count;
    m_extra += vblanks - 1;
    if (errorNs > OFF_NS || errorNs < -OFF_NS)
      ++m_off;
  }
  Applied Check(int64_t nowNs) const
  {
    if (!m_started)
      return Applied::NONE;
    if (m_readBack && *m_readBack != 1)
      return Applied::NOT_KEPT;
    if (std::fabs(m_rate - m_modeRefresh) <= SAME_RATE_HZ)
      return Applied::SAME_RATE;
    // (the driver says it: NV_VRR_ACTIVE)
    if (m_driverOff)
      return Applied::DRIVER_OFF;
    if (m_driverOn >= DRIVER_FLIPS)
    {
      // (... and the signal, where the out-fences can tell it)
      if (!FenceTells())
        return Applied::FOLLOWS;
      if (m_fenceCount >= MIN_INTERVALS && nowNs - m_startNs >= WINDOW_NS)
        return FenceOffShare() > MAX_OFF_SHARE ? Applied::OUTPUT_FIXED : Applied::FOLLOWS;
      return nowNs - m_startNs >= UNMEASURED_NS ? Applied::UNMEASURED : Applied::CHECKING;
    }
    if (m_driverKnown && nowNs - m_startNs < UNMEASURED_NS)
      return Applied::CHECKING;
    if (m_count < MIN_INTERVALS && nowNs - m_startNs >= UNMEASURED_NS)
      return Applied::UNMEASURED;
    if (m_count < MIN_INTERVALS || nowNs - m_startNs < WINDOW_NS)
      return Applied::CHECKING;
    const double fixed = FixedExtra();
    if ((fixed >= MIN_FIXED_EXTRA && ExtraPerInterval() > fixed / 2.0) || OffShare() > MAX_OFF_SHARE)
      return Applied::FIXED;
    return Applied::FOLLOWS;
  }
  uint64_t Intervals() const { return m_count; }
  double ExtraPerInterval() const
  {
    return m_count ? static_cast<double>(m_extra) / static_cast<double>(m_count) : 0.0;
  }
  double OffShare() const
  {
    return m_count ? static_cast<double>(m_off) / static_cast<double>(m_count) : 0.0;
  }
  //! the display's own refreshes a flip that a fixed refresh at the mode's rate makes
  double FixedExtra() const { return m_rate > 0.0 ? std::max(0.0, m_modeRefresh / m_rate - 1.0) : 0.0; }
  std::optional<uint64_t> ReadBack() const { return m_readBack; }
  //! whether the driver said anything of VRR on the head (NV_VRR_ACTIVE), and how many flips said 1
  bool DriverKnown() const { return m_driverKnown; }
  uint64_t DriverOn() const { return m_driverOn; }
  //! the out-fences measured, and the share of them off by over OFF_NS
  uint64_t FenceIntervals() const { return m_fenceCount; }
  double FenceOffShare() const
  {
    return m_fenceCount ? static_cast<double>(m_fenceOff) / static_cast<double>(m_fenceCount) : 0.0;
  }

private:
  uint64_t m_fenceSeen = 0;
  uint64_t m_fenceCount = 0;
  uint64_t m_fenceOff = 0;
  bool m_driverKnown = false;
  bool m_driverOff = false;
  uint64_t m_driverSeen = 0;
  uint64_t m_driverOn = 0;
  bool m_started = false;
  int64_t m_startNs = 0;
  double m_rate = 0.0;
  double m_modeRefresh = 0.0;
  std::optional<uint64_t> m_readBack;
  uint64_t m_seen = 0;
  uint64_t m_count = 0;
  uint64_t m_extra = 0;
  uint64_t m_off = 0;
};

} // namespace KODI::WINDOWING::GBM::VRR_VIDEO
