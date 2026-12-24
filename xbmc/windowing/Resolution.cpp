/*
 *  Copyright (C) 2005-2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "Resolution.h"

#include "GraphicContext.h"
#include "ServiceBroker.h"
#include "settings/AdvancedSettings.h"
#include "settings/DisplaySettings.h"
#include "settings/Settings.h"
#include "settings/SettingsComponent.h"
#include "utils/MathUtils.h"
#include "utils/StringUtils.h"
#include "utils/Variant.h"
#include "utils/log.h"
#include "windowing/ExactRateElsewhere.h"
#include "windowing/Mode48Trial.h"
#include "windowing/VideoSizeMode.h"
#include "windowing/WinSystem.h"
#include "windowing/gbm/VrrVideo.h" // (Hades: pure, no GBM of its own)
#ifdef HAVE_DVBRIDGE
#include "cores/VideoPlayer/DVDCodecs/Video/DVPlaybackPolicy.h"
#include "windowing/gbm/WinSystemGbm.h"
#endif

#include <algorithm>
#include <atomic>
#include <cstdlib>
#include <limits>

namespace
{

const char* SETTING_VIDEOSCREEN_WHITELIST_PULLDOWN{"videoscreen.whitelistpulldown"};
// Hades: the resolution kept as a whole-number multiple by the last choice (WholeMultipleKept())
std::atomic<int> g_wholeMultipleKept{RES_INVALID};
const char* SETTING_VIDEOSCREEN_WHITELIST_DOUBLEREFRESHRATE{
    "videoscreen.whitelistdoublerefreshrate"};

// allow hardware decoder surface padding due to codec block alignment and GPU requirements
// (height has greater tolerance due to 32/64px boundaries e.g. 1080→1088 or 2160→2176) and
// encoder cropping of up to 2% e.g. 3840→3832
// (Hades: the rule is in VideoSizeMode.h, which "Adjust display resolution" takes too)
bool MatchesMode(int width, int height, const RESOLUTION_INFO& info)
{
  return KODI::WINDOWING::VIDEO_SIZE::OfVideoSize(width, height, info.iScreenWidth,
                                                  info.iScreenHeight);
}

// Hades: "Adjust display resolution" (Player > Videos)
const char* SETTING_VIDEOPLAYER_HADESADJUSTRESOLUTION{"videoplayer.hadesadjustresolution"};

// Hades: the modes of the display as VideoSizeMode.h takes them, with the pixel clock of each where
// the window system says it; candidates are the resolutions, in the same order
std::vector<KODI::WINDOWING::VIDEO_SIZE::Mode> DisplayModes(std::vector<RESOLUTION>& candidates)
{
  auto& gfx = CServiceBroker::GetWinSystem()->GetGfxContext();
  candidates.clear();
  gfx.GetAllowedResolutions(candidates);
  std::vector<KODI::WINDOWING::VIDEO_SIZE::Mode> modes;
  modes.reserve(candidates.size());
  for (const RESOLUTION r : candidates)
  {
    const RESOLUTION_INFO info = gfx.GetResInfo(r);
    modes.push_back({info.iScreenWidth, info.iScreenHeight, info.fRefreshRate,
                     info.dwFlags & D3DPRESENTFLAG_MODEMASK,
                     CServiceBroker::GetWinSystem()->ResolutionClockKHz(r)});
  }
  return modes;
}

// Hades: the mode of the menus (the resolution chosen in Settings, or the desktop's)
RESOLUTION MenusResolution()
{
  RESOLUTION menus = RES_DESKTOP;
  if (CDisplaySettings::GetInstance().GetCurrentResolution() > RES_DESKTOP)
    menus = CDisplaySettings::GetInstance().GetCurrentResolution();
  return menus;
}

// Hades: "Adjust display resolution" with "Video at its own rate with VRR" (VideoSizeMode.h,
// ChooseForVrr()): where a video at its own rate goes; sized is the resolution of MODE
KODI::WINDOWING::VIDEO_SIZE::VrrPlace SizedForVrr(
    int width, int height, bool nativeDV, bool is3D, RESOLUTION& sized)
{
  namespace SIZE = KODI::WINDOWING::VIDEO_SIZE;
  sized = RES_INVALID;
  const auto settings = CServiceBroker::GetSettingsComponent()->GetSettings();
  // (only with "Video at its own rate with VRR" on: Off, its default, leaves every choice as it was)
  const bool vrrVideo = settings->GetSetting(CSettings::SETTING_VIDEOSCREEN_HADESVRRVIDEOMODE) &&
                        settings->GetInt(CSettings::SETTING_VIDEOSCREEN_HADESVRRVIDEOMODE) != 0;
  if (!vrrVideo || is3D ||
      SIZE::NotLooked(settings->GetBool(SETTING_VIDEOPLAYER_HADESADJUSTRESOLUTION),
                      CResolutionUtils::HasWhitelist(), nativeDV, width, height))
    return SIZE::VrrPlace::MENUS;
  auto& gfx = CServiceBroker::GetWinSystem()->GetGfxContext();
  const RESOLUTION_INFO menusInfo = gfx.GetResInfo(MenusResolution());
  const SIZE::Mode menus{menusInfo.iScreenWidth, menusInfo.iScreenHeight, menusInfo.fRefreshRate,
                         menusInfo.dwFlags & D3DPRESENTFLAG_MODEMASK};
  std::vector<RESOLUTION> candidates;
  const std::vector<SIZE::Mode> modes = DisplayModes(candidates);
  const SIZE::VrrLink link = CServiceBroker::GetWinSystem()->VideoModeLink();
  const SIZE::VrrChoice choice = SIZE::ChooseForVrr(modes, menus, width, height, link);
  if (choice.place == SIZE::VrrPlace::MODE)
    sized = candidates[static_cast<size_t>(choice.index)];
  else if (choice.place == SIZE::VrrPlace::NONE)
    CLog::Log(
        LOGINFO,
        "Adjust display resolution: the display has modes of the size of the video of {}x{}, "
        "and none that carries it with VRR here (VRR {} to {} Hz{}{}): the video changes the "
        "mode to the size and rate that Kodi chooses, as without VRR",
        width, height, link.vrrMin, link.vrrMax,
        link.floorKHz > 0 ? StringUtils::Format(", at least {} kHz over HDMI FRL", link.floorKHz)
                          : std::string(),
        link.ceilingKHz > 0 ? StringUtils::Format(", at most {} kHz over TMDS", link.ceilingKHz)
                            : std::string());
  return choice.place;
}

// Hades: "Adjust display resolution" (VideoSizeMode.h): the mode of the video's size at the refresh
// rate that Kodi chose for it (res), where the display has one
void AdjustToVideoSize(int width, int height, bool nativeDV, RESOLUTION& res)
{
  namespace SIZE = KODI::WINDOWING::VIDEO_SIZE;
  const auto settings = CServiceBroker::GetSettingsComponent()->GetSettings();
  const bool setting = settings->GetBool(SETTING_VIDEOPLAYER_HADESADJUSTRESOLUTION);
  if (const char* notLooked =
          SIZE::NotLooked(setting, CResolutionUtils::HasWhitelist(), nativeDV, width, height))
  {
    if (setting)
      CLog::Log(LOGINFO, "Adjust display resolution: not for this video: {}", notLooked);
    return;
  }
  auto& gfx = CServiceBroker::GetWinSystem()->GetGfxContext();
  const RESOLUTION_INFO chosenInfo = gfx.GetResInfo(res);
  const SIZE::Mode chosen{chosenInfo.iScreenWidth, chosenInfo.iScreenHeight,
                          chosenInfo.fRefreshRate, chosenInfo.dwFlags & D3DPRESENTFLAG_MODEMASK};
  std::vector<RESOLUTION> candidates;
  const std::vector<SIZE::Mode> modes = DisplayModes(candidates);
  const int place = SIZE::Choose(modes, chosen, width, height);
  if (place < 0)
  {
    CLog::Log(LOGINFO, "Adjust display resolution: {} stays for the video of {}x{}: {}",
              chosenInfo.strMode, width, height,
              SIZE::OfVideoSize(width, height, chosen.width, chosen.height)
                  ? "it is of the video's size"
                  : "the display has no mode of the video's size at its refresh rate");
    return;
  }
  const RESOLUTION taken = candidates[static_cast<size_t>(place)];
  CLog::Log(LOGINFO,
            "Adjust display resolution: {} instead of {} for the video of {}x{}, at the same "
            "refresh rate: the display scales it",
            gfx.GetResInfo(taken).strMode, chosenInfo.strMode, width, height);
  res = taken;
}

// Hades: "Try 48 Hz on this display" (windowing/Mode48Trial.h): the resolution that a video in
// Kodi's choice res gets without native Dolby Vision, at the size that "Adjust display resolution"
// gives it (AdjustToVideoSize(), without its log: that video is not played): the 48 Hz mode of a
// native Dolby Vision video is the one that it gets without it
RESOLUTION SizedWithoutDV(int width, int height, RESOLUTION res)
{
  namespace SIZE = KODI::WINDOWING::VIDEO_SIZE;
  const auto settings = CServiceBroker::GetSettingsComponent()->GetSettings();
  if (SIZE::NotLooked(settings->GetBool(SETTING_VIDEOPLAYER_HADESADJUSTRESOLUTION),
                      CResolutionUtils::HasWhitelist(), false, width, height))
    return res;
  const RESOLUTION_INFO info = CServiceBroker::GetWinSystem()->GetGfxContext().GetResInfo(res);
  const SIZE::Mode chosen{info.iScreenWidth, info.iScreenHeight, info.fRefreshRate,
                          info.dwFlags & D3DPRESENTFLAG_MODEMASK};
  std::vector<RESOLUTION> candidates;
  const std::vector<SIZE::Mode> modes = DisplayModes(candidates);
  const int place = SIZE::Choose(modes, chosen, width, height);
  return place < 0 ? res : candidates[static_cast<size_t>(place)];
}

} // namespace

EdgeInsets::EdgeInsets(float l, float t, float r, float b) : left(l), top(t), right(r), bottom(b)
{
}

RESOLUTION_INFO::RESOLUTION_INFO(int width, int height, float aspect, const std::string &mode) :
  strMode(mode)
{
  iWidth = width;
  iHeight = height;
  iBlanking = 0;
  iScreenWidth = width;
  iScreenHeight = height;
  fPixelRatio = aspect ? aspect / (((float)width) / height) : 1.0f;
  bFullScreen = true;
  fRefreshRate = 0;
  dwFlags = iSubtitles = 0;
}

float RESOLUTION_INFO::DisplayRatio() const
{
  return iWidth * fPixelRatio / iHeight;
}

RESOLUTION CResolutionUtils::ChooseBestResolution(float fps,
                                                 int width,
                                                 int height,
                                                 bool is3D,
                                                 bool nativeDV,
                                                 bool progressive,
                                                 KODI::WINDOWING::WholeMultipleVideo video)
{
  // (Hades: where the display is in a 48 Hz mode made for the video before, Kodi's choice goes on
  // from the choice that it was made for, of its size: Kodi's own choice that it stood in for, or
  // for native Dolby Vision, that choice without it (windowing/Mode48Trial.h), so that the same
  // video chosen again gets the same mode)
  RESOLUTION res = CDisplaySettings::GetInstance().DoubledStart(
      CServiceBroker::GetWinSystem()->GetGfxContext().GetVideoResolution());
  float weight = 0.0f;
  g_wholeMultipleKept = RES_INVALID;

  // Hades: "Adjust display resolution" with "Video at its own rate with VRR": the size wins
  // (VideoSizeMode.h, ChooseForVrr()): the video at its own rate in the mode of its size that the
  // display has with VRR, one change of mode; where the display has modes of that size and none with
  // VRR, no VRR (Kodi's exact change of mode, below); else in the mode of the menus, as before
  RESOLUTION sized = RES_INVALID;
  const auto sizedPlace = SizedForVrr(width, height, nativeDV, is3D, sized);
  const bool vrrPossible = sizedPlace != KODI::WINDOWING::VIDEO_SIZE::VrrPlace::NONE;
  if (!vrrPossible)
    CServiceBroker::GetWinSystem()->ForgetVideoAtOwnRate();

  // Hades: "Video at its own rate with VRR" at "Always" (windowing/gbm/VrrVideo.h): the video at its
  // own rate with VRR in the mode of the menus (or of its size, above), before Kodi's choice; with
  // any other value this says no at once (and forgets what an earlier video wanted), and Kodi's
  // choice goes on as it was
  if (vrrPossible)
  {
    RESOLUTION gui = res;
    if (CServiceBroker::GetWinSystem()->TakeVideoAtOwnRate(fps, is3D, nativeDV, progressive, video,
                                                           gui, false, sized))
    {
      CLog::Log(LOGINFO,
                "Display resolution ADJUST : {} ({}) {}: the video goes at its own rate with VRR",
                CServiceBroker::GetWinSystem()->GetGfxContext().GetResInfo(gui).strMode, gui,
                sized > RES_INVALID ? "taken, of the video's size" : "kept");
      return gui;
    }
  }

  bool byOverride = true; // (Hades: for "Try 48 Hz on this display", below)
  if (!FindResolutionFromOverride(fps, width, is3D, res, weight, false)) //find a refreshrate from overrides
  {
    if (!FindResolutionFromOverride(fps, width, is3D, res, weight, true)) //if that fails find it from a fallback
    {
      byOverride = false;
      FindResolutionFromWhitelist(fps, width, height, is3D, progressive, nativeDV, video,
                                  res); //find a refreshrate from whitelist
    }
  }
  // (Hades: ... before the size of native Dolby Vision's transport, for "Try 48 Hz on this
  // display", below)
  const RESOLUTION beforeTransport = res;

#ifdef HAVE_DVBRIDGE
  // Kodi's choice above is exactly the one for any other stream. Native Dolby Vision output needs
  // a transport mode (3840x2160 at 23.976 to 60 Hz), also for a stream of another resolution:
  // only the size changes, to the transport mode with the refresh rate chosen above, among the
  // modes the whitelist allows. The cadence is never changed.
  if (nativeDV && !is3D &&
      FindDVTransportResolution(
          CServiceBroker::GetWinSystem()->GetGfxContext().GetResInfo(res).fRefreshRate, true, res))
    TakeDVTiming(res);
#endif

  // Hades: "Video at its own rate with VRR" at "Where the display has no mode at the video's rate":
  // only after Kodi's whole choice, and only where it stays in the mode of the menus, that mode has
  // no whole multiple of the video's rate and the display has no mode at the video's rate at any
  // resolution, the video at its own rate with VRR (windowing/gbm/VrrVideo.h, Automatic());
  // fail-closed: where VRR does not come on, the video plays in Kodi's choice. A display with a mode
  // at the video's rate gets its change of mode, as always. Never native Dolby Vision, which keeps the
  // change of mode to its rate chosen above (VRR_VIDEO::AskedAfterKodi(), NativeDolbyVisionWhy())
  if (vrrPossible && KODI::WINDOWING::GBM::VRR_VIDEO::AskedAfterKodi(nativeDV, is3D))
  {
    RESOLUTION gui = res;
    if (CServiceBroker::GetWinSystem()->TakeVideoAtOwnRate(fps, is3D, nativeDV, progressive, video,
                                                           gui, true, sized))
    {
      CLog::Log(LOGINFO,
                "Display resolution ADJUST : {} ({}) {}: no mode at the video's rate, which goes "
                "at its own rate with VRR",
                CServiceBroker::GetWinSystem()->GetGfxContext().GetResInfo(gui).strMode, gui,
                sized > RES_INVALID ? "taken, of the video's size" : "kept");
      return gui;
    }
  }

  // Hades: "Adjust display resolution": the mode of the video's size at the refresh rate chosen
  // above, where the display has one (VideoSizeMode.h); never where VRR took the video (above)
  const RESOLUTION kodis = res;
  AdjustToVideoSize(width, height, nativeDV, res);

  // Hades: ... where the display has modes of the video's size, none with VRR, and none of them at
  // the rate Kodi chose either: the video at its own rate with VRR in the mode of the menus, as
  // before the size won (a display without modes at the rate of films has nothing better)
  if (!vrrPossible &&
      !MatchesMode(width, height, CServiceBroker::GetWinSystem()->GetGfxContext().GetResInfo(res)))
  {
    RESOLUTION gui = kodis;
    if (CServiceBroker::GetWinSystem()->TakeVideoAtOwnRate(fps, is3D, nativeDV, progressive, video,
                                                           gui, false, RES_INVALID) ||
        (KODI::WINDOWING::GBM::VRR_VIDEO::AskedAfterKodi(nativeDV, is3D) &&
         CServiceBroker::GetWinSystem()->TakeVideoAtOwnRate(fps, is3D, nativeDV, progressive, video,
                                                            gui, true, RES_INVALID)))
    {
      CLog::Log(LOGINFO,
                "Display resolution ADJUST : {} ({}) kept: no mode of the video's size at its "
                "rate, nor one with VRR: it goes at its own rate with VRR in the mode of the menus",
                CServiceBroker::GetWinSystem()->GetGfxContext().GetResInfo(gui).strMode, gui);
      return gui;
    }
  }

  // Hades: "Try 48 Hz on this display" (expert, off by default): for a video of 47.952 or 48 fps,
  // in 2D or in 3D that the display is not told of, a 48 Hz mode made of the display's own 60 Hz or
  // 24 Hz mode in place of Kodi's whole choice, where the display announces none
  // (windowing/Mode48Trial.h). Off, res as it is. Never where
  // VRR took the video (above), nor in place of a mode kept as a whole-number multiple or chosen
  // by an override. Native Dolby Vision goes in no 48 Hz mode (DVBRIDGE::IsTransportMode()), as
  // in one that the display announces: such a video is decided in the mode that it gets without
  // Dolby Vision (Kodi's choice before its transport, at the size that "Adjust display resolution"
  // gives it), and gets the same 48 Hz mode as without it (Dolby Vision never changes the cadence).
  res = KODI::WINDOWING::MODE48::CMode48::Choose(
      res,
      [res, beforeTransport, nativeDV, width, height]
      { return nativeDV ? SizedWithoutDV(width, height, beforeTransport) : res; },
      fps, is3D, nativeDV, video != KODI::WINDOWING::WholeMultipleVideo::SDR, byOverride,
      WholeMultipleKept() != RES_INVALID);

  CLog::Log(LOGINFO, "Display resolution ADJUST : {} ({}) (weight: {:.3f})",
            CServiceBroker::GetWinSystem()->GetGfxContext().GetResInfo(res).strMode, res, weight);
  return res;
}

#ifdef HAVE_DVBRIDGE
bool CResolutionUtils::IsDVTransportResolution(RESOLUTION resolution)
{
  const RESOLUTION_INFO info =
      CServiceBroker::GetWinSystem()->GetGfxContext().GetResInfo(resolution);
  return !(info.dwFlags & (D3DPRESENTFLAG_MODE3DSBS | D3DPRESENTFLAG_MODE3DTB)) &&
         DVBRIDGE::IsTransportMode(info.iScreenWidth, info.iScreenHeight, info.fRefreshRate,
                                   (info.dwFlags & D3DPRESENTFLAG_INTERLACED) != 0,
                                   DVBRIDGE::RastersNow());
}

bool CResolutionUtils::FindDVTransportResolution(float refresh, bool useWhitelist,
                                                 RESOLUTION& resolution)
{
  auto& gfx = CServiceBroker::GetWinSystem()->GetGfxContext();
  // Hades: a mode of 1920x1080 that carries it (DVBRIDGE::Rasters) stays only where there is none of
  // 3840x2160 at its rate
  const auto is1080 = [&gfx](RESOLUTION r)
  {
    const RESOLUTION_INFO info = gfx.GetResInfo(r);
    return DVBRIDGE::IsRaster1080(info.iScreenWidth, info.iScreenHeight);
  };
  const DVBRIDGE::Rasters rasters = DVBRIDGE::RastersNow();
  const bool carries = IsDVTransportResolution(resolution);
  if (carries && !is1080(resolution))
    return true;
  const bool takes2160 = DVBRIDGE::DisplayTakesRate(refresh);
  if (!takes2160 && rasters == DVBRIDGE::Rasters::ONLY_2160)
  {
    CLog::Log(LOGINFO,
              "[DV] the display takes Dolby Vision at 2160p up to 30 Hz only: {} stays, without "
              "native Dolby Vision",
              gfx.GetResInfo(resolution).strMode);
    return false;
  }

  std::vector<RESOLUTION> candidates;
  const std::vector<CVariant> whitelist =
      useWhitelist ? CServiceBroker::GetSettingsComponent()->GetSettings()->GetList(
                         CSettings::SETTING_VIDEOSCREEN_WHITELIST)
                   : std::vector<CVariant>{};
  if (whitelist.empty())
    gfx.GetAllowedResolutions(candidates);
  else
    for (const auto& mode : whitelist)
      candidates.push_back(CDisplaySettings::GetInstance().GetResFromString(mode.asString()));

  RESOLUTION smaller = carries ? resolution : RES_INVALID;
  for (const RESOLUTION r : candidates)
  {
    if (IsDVTransportResolution(r) &&
        MathUtils::FloatEquals(gfx.GetResInfo(r).fRefreshRate, refresh, 0.01f))
    {
      if (is1080(r))
      {
        if (smaller == RES_INVALID)
          smaller = r;
        continue;
      }
      if (!takes2160)
        continue;
      CLog::Log(LOGINFO, "[DV] native Dolby Vision output: {} instead of {}, same refresh rate",
                gfx.GetResInfo(r).strMode, gfx.GetResInfo(resolution).strMode);
      resolution = r;
      return true;
    }
  }
  if (smaller != RES_INVALID)
  {
    if (smaller != resolution)
      CLog::Log(LOGINFO,
                "[DV] native Dolby Vision output at 1920x1080: {} instead of {}, same refresh rate",
                gfx.GetResInfo(smaller).strMode, gfx.GetResInfo(resolution).strMode);
    resolution = smaller;
    return true;
  }
  CLog::Log(LOGINFO,
            "[DV] no {} mode at {:.3f} Hz in the {}: {} stays, without native Dolby Vision",
            DVBRIDGE::RasterText(rasters), refresh,
            whitelist.empty() ? "display modes" : "whitelist", gfx.GetResInfo(resolution).strMode);
  return false;
}

void CResolutionUtils::TakeDVTiming(RESOLUTION& resolution)
{
  auto* winSystem = CServiceBroker::GetWinSystem();
  auto& gfx = winSystem->GetGfxContext();
  const RESOLUTION_INFO now = gfx.GetResInfo(resolution);
  if (winSystem->TakesDVTiming(now))
    return;
  // (not the whitelist: it names a mode by its size and refresh rate, which are the same)
  std::vector<RESOLUTION> modes;
  gfx.GetAllowedResolutions(modes);
  for (const RESOLUTION r : modes)
  {
    const RESOLUTION_INFO info = gfx.GetResInfo(r);
    if (info.iScreenWidth == now.iScreenWidth && info.iScreenHeight == now.iScreenHeight &&
        MathUtils::FloatEquals(info.fRefreshRate, now.fRefreshRate, 0.01f) &&
        IsDVTransportResolution(r) && winSystem->TakesDVTiming(info))
    {
      CLog::Log(LOGINFO,
                "[DV] {} ({}) in place of {} ({}): the driver takes native Dolby Vision only in a "
                "CTA timing, and that one is not",
                info.strMode, r, now.strMode, resolution);
      resolution = r;
      return;
    }
  }
  CLog::Log(LOGINFO,
            "[DV] {} has no CTA timing, and the display lists none of its size and refresh rate: the "
            "driver may refuse native Dolby Vision in it",
            now.strMode);
}

RESOLUTION CResolutionUtils::ChooseDVResolutionWithoutAdjustment(bool nativeDV)
{
  auto& gfx = CServiceBroker::GetWinSystem()->GetGfxContext();
  const RESOLUTION current = gfx.GetVideoResolution();
  const float refresh = gfx.GetResInfo(current).fRefreshRate;
  if (nativeDV)
  {
    RESOLUTION res = current;
    if (FindDVTransportResolution(refresh, false, res))
      TakeDVTiming(res);
    return res;
  }
  // The GUI mode, as CGraphicContext::SetFullScreenVideo() restores it when playback stops. Kodi
  // stays in the full-screen video window between the items of a playlist, so a 3840x2160 mode
  // chosen for an earlier native stream in place of the GUI mode would stay; nothing else
  // changes the mode without the adjustment, and that change is undone. (The rule cannot tell
  // whose mode it is: a 3840x2160 mode at the rate of the GUI mode that the adjustment chose,
  // before the user turned it off during playback or with the "on start" setting that does
  // not go back at a stop, goes back to the GUI mode as well.)
  RESOLUTION gui = RES_DESKTOP;
  if (CDisplaySettings::GetInstance().GetCurrentResolution() > RES_DESKTOP)
    gui = CDisplaySettings::GetInstance().GetCurrentResolution();
  if (current != gui && IsDVTransportResolution(current) && !IsDVTransportResolution(gui) &&
      MathUtils::FloatEquals(gfx.GetResInfo(gui).fRefreshRate, refresh, 0.01f))
  {
    CLog::Log(LOGINFO, "[DV] {} again for a stream without native Dolby Vision",
              gfx.GetResInfo(gui).strMode);
    return gui;
  }
  return current;
}
#endif

void CResolutionUtils::FindResolutionFromWhitelist(float fps,
                                                   int width,
                                                   int height,
                                                   bool is3D,
                                                   bool progressive,
                                                   bool nativeDV,
                                                   KODI::WINDOWING::WholeMultipleVideo video,
                                                   RESOLUTION& resolution)
{
  RESOLUTION_INFO curr = CServiceBroker::GetWinSystem()->GetGfxContext().GetResInfo(resolution);
  CLog::Log(LOGINFO,
            "[WHITELIST] Searching the whitelist for: width: {}, height: {}, fps: {:0.3f}, 3D: {}, "
            "progressive: {}",
            width, height, fps, is3D ? "true" : "false", progressive ? "true" : "false");

  std::vector<CVariant> indexList = CServiceBroker::GetSettingsComponent()->GetSettings()->GetList(CSettings::SETTING_VIDEOSCREEN_WHITELIST);

  bool noWhiteList = indexList.empty();

  if (noWhiteList)
  {
    CLog::Log(LOGDEBUG,
              "[WHITELIST] Using the default whitelist because the user whitelist is empty");
    std::vector<RESOLUTION> candidates;
    RESOLUTION_INFO info;
    CServiceBroker::GetWinSystem()->GetGfxContext().GetAllowedResolutions(candidates);
    for (const auto& c : candidates)
    {
      info = CServiceBroker::GetWinSystem()->GetGfxContext().GetResInfo(c);
      if (info.iScreenHeight >= curr.iScreenHeight && info.iScreenWidth >= curr.iScreenWidth &&
          (info.dwFlags & D3DPRESENTFLAG_MODEMASK) == (curr.dwFlags & D3DPRESENTFLAG_MODEMASK))
      {
        // do not add half refreshrates (25, 29.97 by default) as kodi cannot cope with
        // them on playback start. Especially interlaced content is not properly detected
        // and this causes ugly double switching.
        // A progressive stream cannot switch again that way: its decoder never marks a picture
        // as interlaced (CDVDStreamInfo::progressive), so it gets its own frame rate, 25p at
        // 25 Hz and 30p at 30 Hz rather than twice that.
        if (progressive || (info.fRefreshRate > 30) ||
            (MathUtils::FloatEquals(info.fRefreshRate, 24.0f, 0.1f)))
          indexList.push_back(CDisplaySettings::GetInstance().GetStringFromRes(c));
      }
    }
  }

  CLog::Log(LOGDEBUG, "[WHITELIST] Searching for an exact resolution with an exact refresh rate");

  unsigned int penalty = std::numeric_limits<unsigned int>::max();
  bool found = false;

  for (const auto& mode : indexList)
  {
    auto i = CDisplaySettings::GetInstance().GetResFromString(mode.asString());
    const RESOLUTION_INFO info = CServiceBroker::GetWinSystem()->GetGfxContext().GetResInfo(i);

    // allow resolutions that are exact and have the correct refresh rate
    if (MatchesMode(width, height, info) &&
        (info.dwFlags & D3DPRESENTFLAG_MODEMASK) == (curr.dwFlags & D3DPRESENTFLAG_MODEMASK) &&
        MathUtils::FloatEquals(info.fRefreshRate, fps, 0.01f))
    {
      CLog::Log(LOGDEBUG,
                "[WHITELIST] Matched an exact resolution with an exact refresh rate {} ({})",
                info.strMode, i);
      unsigned int pen = abs(info.iScreenHeight - height) + abs(info.iScreenWidth - width);
      if (pen < penalty)
      {
        resolution = i;
        found = true;
        penalty = pen;
      }
    }
  }

  if (!found)
    CLog::Log(LOGDEBUG, "[WHITELIST] No match for an exact resolution with an exact refresh rate");

  // Hades: the mode the display is in, where its refresh rate is a whole-number multiple of the
  // frame rate and the whitelist has no mode at the frame rate itself (WholeMultiple.h). With the
  // setting off, or without a whitelist, this returns at once and Kodi's search goes on as it was.
  if (!found && KeepWholeMultiple(fps, width, height, is3D, progressive, nativeDV, video,
                                  noWhiteList, indexList, resolution))
    return;

  if (noWhiteList || CServiceBroker::GetSettingsComponent()->GetSettings()->GetBool(
          SETTING_VIDEOSCREEN_WHITELIST_DOUBLEREFRESHRATE))
  {
    CLog::Log(LOGDEBUG,
              "[WHITELIST] Searching for an exact resolution with double the refresh rate");

    for (const auto& mode : indexList)
    {
      auto i = CDisplaySettings::GetInstance().GetResFromString(mode.asString());
      const RESOLUTION_INFO info = CServiceBroker::GetWinSystem()->GetGfxContext().GetResInfo(i);

      // allow resolutions that are exact and have double the refresh rate
      if (MatchesMode(width, height, info) &&
          (info.dwFlags & D3DPRESENTFLAG_MODEMASK) == (curr.dwFlags & D3DPRESENTFLAG_MODEMASK) &&
          MathUtils::FloatEquals(info.fRefreshRate, fps * 2, 0.01f))
      {
        CLog::Log(LOGDEBUG,
                  "[WHITELIST] Matched an exact resolution with double the refresh rate {} ({})",
                  info.strMode, i);
        unsigned int pen = abs(info.iScreenHeight - height) + abs(info.iScreenWidth - width);
        if (pen < penalty)
        {
          resolution = i;
          found = true;
          penalty = pen;
        }
      }
    }
    if (found)
      return;

    CLog::Log(LOGDEBUG,
              "[WHITELIST] No match for an exact resolution with double the refresh rate");
  }
  else if (found)
    return;

  if (noWhiteList || CServiceBroker::GetSettingsComponent()->GetSettings()->GetBool(
          SETTING_VIDEOSCREEN_WHITELIST_PULLDOWN))
  {
    CLog::Log(LOGDEBUG,
              "[WHITELIST] Searching for an exact resolution with a 3:2 pulldown refresh rate");

    for (const auto& mode : indexList)
    {
      auto i = CDisplaySettings::GetInstance().GetResFromString(mode.asString());
      const RESOLUTION_INFO info = CServiceBroker::GetWinSystem()->GetGfxContext().GetResInfo(i);

      // allow resolutions that are exact and have 2.5 times the refresh rate
      if (MatchesMode(width, height, info) &&
          (info.dwFlags & D3DPRESENTFLAG_MODEMASK) == (curr.dwFlags & D3DPRESENTFLAG_MODEMASK) &&
          MathUtils::FloatEquals(info.fRefreshRate, fps * 2.5f, 0.01f))
      {
        CLog::Log(
            LOGDEBUG,
            "[WHITELIST] Matched an exact resolution with a 3:2 pulldown refresh rate {} ({})",
            info.strMode, i);
        unsigned int pen = abs(info.iScreenHeight - height) + abs(info.iScreenWidth - width);
        if (pen < penalty)
        {
          resolution = i;
          found = true;
          penalty = pen;
        }
      }
    }
    if (found)
      return;

    CLog::Log(LOGDEBUG, "[WHITELIST] No match for a resolution with a 3:2 pulldown refresh rate");
  }


  CLog::Log(LOGDEBUG, "[WHITELIST] Searching for a desktop resolution with an exact refresh rate");

  const RESOLUTION_INFO desktop_info = CServiceBroker::GetWinSystem()->GetGfxContext().GetResInfo(CDisplaySettings::GetInstance().GetCurrentResolution());

  // Hades: the searches from here on take the first mode as wide as the one of the menus, whatever
  // its height, and Linux lists the larger modes first: menus at 1920x1080 went to 1920x1440 on a
  // monitor that has both. The modes of the menus' own height go first, the rest as they were.
  std::stable_partition(indexList.begin(), indexList.end(),
                        [&desktop_info](const CVariant& mode)
                        {
                          const RESOLUTION i =
                              CDisplaySettings::GetInstance().GetResFromString(mode.asString());
                          return CServiceBroker::GetWinSystem()
                                     ->GetGfxContext()
                                     .GetResInfo(i)
                                     .iScreenHeight == desktop_info.iScreenHeight;
                        });

  for (const auto& mode : indexList)
  {
    auto i = CDisplaySettings::GetInstance().GetResFromString(mode.asString());
    const RESOLUTION_INFO info = CServiceBroker::GetWinSystem()->GetGfxContext().GetResInfo(i);

    // allow resolutions that are desktop resolution but have the correct refresh rate
    if (info.iScreenWidth == desktop_info.iScreenWidth &&
        (info.dwFlags & D3DPRESENTFLAG_MODEMASK) == (desktop_info.dwFlags & D3DPRESENTFLAG_MODEMASK) &&
        MathUtils::FloatEquals(info.fRefreshRate, fps, 0.01f))
    {
      CLog::Log(LOGDEBUG,
                "[WHITELIST] Matched a desktop resolution with an exact refresh rate {} ({})",
                info.strMode, i);
      resolution = i;
      return;
    }
  }

  CLog::Log(LOGDEBUG, "[WHITELIST] No match for a desktop resolution with an exact refresh rate");

  if (noWhiteList || CServiceBroker::GetSettingsComponent()->GetSettings()->GetBool(
          SETTING_VIDEOSCREEN_WHITELIST_DOUBLEREFRESHRATE))
  {
    CLog::Log(LOGDEBUG,
              "[WHITELIST] Searching for a desktop resolution with double the refresh rate");

    for (const auto& mode : indexList)
    {
      auto i = CDisplaySettings::GetInstance().GetResFromString(mode.asString());
      const RESOLUTION_INFO info = CServiceBroker::GetWinSystem()->GetGfxContext().GetResInfo(i);

      // allow resolutions that are desktop resolution but have double the refresh rate
      if (info.iScreenWidth == desktop_info.iScreenWidth &&
          (info.dwFlags & D3DPRESENTFLAG_MODEMASK) ==
              (desktop_info.dwFlags & D3DPRESENTFLAG_MODEMASK) &&
          MathUtils::FloatEquals(info.fRefreshRate, fps * 2, 0.01f))
      {
        CLog::Log(LOGDEBUG,
                  "[WHITELIST] Matched a desktop resolution with double the refresh rate {} ({})",
                  info.strMode, i);
        resolution = i;
        return;
      }
    }

    CLog::Log(LOGDEBUG,
              "[WHITELIST] No match for a desktop resolution with double the refresh rate");
  }

  // Hades: without a whitelist of the user, a mode at the frame rate (or twice it) at another size
  // of the display, before 3:2 pulldown at the width of the menus (ExactRateElsewhere.h)
  if (FindExactRateElsewhere(fps, width, height, is3D, progressive, nativeDV, video, noWhiteList,
                             resolution))
    return;

  if (noWhiteList || CServiceBroker::GetSettingsComponent()->GetSettings()->GetBool(
          SETTING_VIDEOSCREEN_WHITELIST_PULLDOWN))
  {
    CLog::Log(LOGDEBUG,
              "[WHITELIST] Searching for a desktop resolution with a 3:2 pulldown refresh rate");

    for (const auto& mode : indexList)
    {
      auto i = CDisplaySettings::GetInstance().GetResFromString(mode.asString());
      const RESOLUTION_INFO info = CServiceBroker::GetWinSystem()->GetGfxContext().GetResInfo(i);

      // allow resolutions that are desktop resolution but have 2.5 times the refresh rate
      if (info.iScreenWidth == desktop_info.iScreenWidth &&
          (info.dwFlags & D3DPRESENTFLAG_MODEMASK) ==
              (desktop_info.dwFlags & D3DPRESENTFLAG_MODEMASK) &&
          MathUtils::FloatEquals(info.fRefreshRate, fps * 2.5f, 0.01f))
      {
        CLog::Log(
            LOGDEBUG,
            "[WHITELIST] Matched a desktop resolution with a 3:2 pulldown refresh rate {} ({})",
            info.strMode, i);
        resolution = i;
        return;
      }
    }

    CLog::Log(LOGDEBUG,
              "[WHITELIST] No match for a desktop resolution with a 3:2 pulldown refresh rate");
  }

  CLog::Log(LOGDEBUG, "[WHITELIST] No resolution matched");
}

bool CResolutionUtils::KeepWholeMultiple(float fps,
                                         int width,
                                         int height,
                                         bool is3D,
                                         bool progressive,
                                         bool nativeDV,
                                         KODI::WINDOWING::WholeMultipleVideo video,
                                         bool noWhiteList,
                                         const std::vector<CVariant>& indexList,
                                         RESOLUTION resolution)
{
  using namespace KODI::WINDOWING;
  const auto settings = CServiceBroker::GetSettingsComponent()->GetSettings();
  WholeMultipleQuery q;
  q.setting = settings->GetBool(WHOLE_MULTIPLE_SETTING);
  q.whitelist = !noWhiteList;
  if (!q.setting || !q.whitelist)
    return false;

  auto& gfx = CServiceBroker::GetWinSystem()->GetGfxContext();
  const RESOLUTION_INFO curr = gfx.GetResInfo(resolution);
  const RESOLUTION_INFO desktop =
      gfx.GetResInfo(CDisplaySettings::GetInstance().GetCurrentResolution());
  q.doubleAllowed = settings->GetBool(SETTING_VIDEOSCREEN_WHITELIST_DOUBLEREFRESHRATE);
  q.fps = fps;
  q.progressive = progressive;
  q.is3D = is3D;
  q.nativeDV = nativeDV;
  q.video = video;
  q.currentRefresh = curr.fRefreshRate;
  q.currentInterlaced = (curr.dwFlags & D3DPRESENTFLAG_INTERLACED) != 0;
  q.current3D = (curr.dwFlags & (D3DPRESENTFLAG_MODE3DSBS | D3DPRESENTFLAG_MODE3DTB)) != 0;
  // Kodi's two tiers: the size of the video (MatchesMode()) and the width of the GUI
  q.currentSized = MatchesMode(width, height, curr) || curr.iScreenWidth == desktop.iScreenWidth;
  for (const auto& mode : indexList)
  {
    const RESOLUTION_INFO info =
        gfx.GetResInfo(CDisplaySettings::GetInstance().GetResFromString(mode.asString()));
    // the mode the display is in, as the whitelist names modes (by their size, refresh rate and
    // flags: the GUI's resolution may be the desktop entry of the same mode)
    if (info.iScreenWidth == curr.iScreenWidth && info.iScreenHeight == curr.iScreenHeight &&
        (info.dwFlags & D3DPRESENTFLAG_MODEMASK) == (curr.dwFlags & D3DPRESENTFLAG_MODEMASK) &&
        MathUtils::FloatEquals(info.fRefreshRate, curr.fRefreshRate, 0.01f))
      q.currentListed = true;
    // a mode at the exact frame rate that Kodi's search at the width of the GUI takes, later
    if (info.iScreenWidth == desktop.iScreenWidth &&
        (info.dwFlags & D3DPRESENTFLAG_MODEMASK) == (desktop.dwFlags & D3DPRESENTFLAG_MODEMASK) &&
        MathUtils::FloatEquals(info.fRefreshRate, fps, 0.01f))
      q.exactListed = true;
  }

  // HDR10: what the window system knows with certainty of the depth of the link with HDR10 on in
  // that mode (WholeMultipleDepth); nothing elsewhere
  WholeMultipleDepthFact depth;
#ifdef HAVE_DVBRIDGE
  if (video == WholeMultipleVideo::HDR10)
  {
    if (const auto* gbm =
            dynamic_cast<const KODI::WINDOWING::GBM::CWinSystemGbm*>(CServiceBroker::GetWinSystem()))
      depth = gbm->HdrDepthInMode(curr);
  }
#endif
  q.hdrDepth = depth.depth;
  const std::string how =
      depth.how ? StringUtils::Format(" ({} bits, {})", depth.bpc, depth.how)
                : std::string(video == WholeMultipleVideo::HDR10
                                  ? " (no answer of the driver for this mode and display: a "
                                    "TEST_ONLY commit of HDR10 tells it on i915 and amdgpu, and "
                                    "HDR10 on the output on any driver)"
                                  : "");

  const WholeMultipleVerdict v = WholeMultipleKeep(q);
  if (v.keep)
  {
    g_wholeMultipleKept = resolution;
    CLog::Log(LOGINFO,
              "[WHITELIST] Hades: {} kept for {} video at {:.3f} fps: {:.3f} Hz is {} times its "
              "frame rate, and the whitelist has no mode at the frame rate itself (whole-number "
              "multiples: on){}; no change of mode",
              curr.strMode, WholeMultipleVideoName(video), fps, curr.fRefreshRate, v.multiple,
              video == WholeMultipleVideo::HDR10 ? ", and the link carries 10 bits or more in it with HDR10" + how : "");
  }
  else if (v.why)
    CLog::Log(LOGINFO,
              "[WHITELIST] Hades: {} ({:.3f} Hz, {} times {:.3f} fps) is not kept as a whole-number "
              "multiple: {}{}",
              curr.strMode, curr.fRefreshRate, v.multiple, fps, v.why,
              video == WholeMultipleVideo::HDR10 && q.hdrDepth != WholeMultipleDepth::DEEP ? how : "");
  return v.keep;
}

bool CResolutionUtils::FindExactRateElsewhere(float fps,
                                              int width,
                                              int height,
                                              bool is3D,
                                              bool progressive,
                                              bool nativeDV,
                                              KODI::WINDOWING::WholeMultipleVideo video,
                                              bool noWhiteList,
                                              RESOLUTION& resolution)
{
  namespace EXACT = KODI::WINDOWING::EXACT_RATE;
  auto& gfx = CServiceBroker::GetWinSystem()->GetGfxContext();
  const RESOLUTION_INFO menus =
      gfx.GetResInfo(CDisplaySettings::GetInstance().GetCurrentResolution());
  const RESOLUTION_INFO preferred = gfx.GetResInfo(RES_DESKTOP);
  EXACT::Query q;
  q.userWhitelist = !noWhiteList;
  q.nativeDV = nativeDV;
  q.is3D = is3D;
  q.video = video;
  q.progressive = progressive;
  q.fps = fps;
  q.videoWidth = width;
  q.videoHeight = height;
  q.menusWidth = menus.iScreenWidth;
  q.menusHeight = menus.iScreenHeight;
  q.preferredWidth = preferred.iScreenWidth;
  q.preferredHeight = preferred.iScreenHeight;

  std::vector<RESOLUTION> candidates;
  gfx.GetAllowedResolutions(candidates);
  std::vector<EXACT::Mode> modes;
  modes.reserve(candidates.size());
  for (const RESOLUTION r : candidates)
  {
    const RESOLUTION_INFO info = gfx.GetResInfo(r);
    modes.push_back(
        {info.iScreenWidth, info.iScreenHeight, info.fRefreshRate,
         (info.dwFlags & D3DPRESENTFLAG_MODEMASK) == (menus.dwFlags & D3DPRESENTFLAG_MODEMASK)});
  }
  const EXACT::Choice c = EXACT::Find(q, modes);
  if (c.notLooked)
  {
    CLog::Log(LOGDEBUG, "[WHITELIST] Hades: no mode at another size is looked for: {}",
              c.notLooked);
    return false;
  }
  if (c.index < 0)
  {
    CLog::Log(LOGINFO,
              "[WHITELIST] Hades: the display has no mode at {:.3f} Hz or twice it at any size "
              "not smaller than the video ({}x{}): Kodi's choice goes on as it was",
              fps, width, height);
    return false;
  }
  const RESOLUTION chosen = candidates[static_cast<size_t>(c.index)];
  CLog::Log(LOGINFO,
            "[WHITELIST] Hades: no mode at {:.3f} fps {}at the size of the video ({}x{}) or the "
            "width of the menus ({}); {} has it, at {}: chosen",
            fps, c.multiple == 2 ? "or twice it " : "", width, height, menus.strMode,
            gfx.GetResInfo(chosen).strMode, EXACT::WhyName(c.why));
  resolution = chosen;
  return true;
}

bool CResolutionUtils::FindResolutionFromOverride(float fps, int width, bool is3D, RESOLUTION &resolution, float& weight, bool fallback)
{
  RESOLUTION_INFO curr = CServiceBroker::GetWinSystem()->GetGfxContext().GetResInfo(resolution);

  //try to find a refreshrate from the override
  for (int i = 0; i < (int)CServiceBroker::GetSettingsComponent()->GetAdvancedSettings()->m_videoAdjustRefreshOverrides.size(); i++)
  {
    RefreshOverride& override = CServiceBroker::GetSettingsComponent()->GetAdvancedSettings()->m_videoAdjustRefreshOverrides[i];

    if (override.fallback != fallback)
      continue;

    //if we're checking for overrides, check if the fps matches
    if (!fallback && (fps < override.fpsmin || fps > override.fpsmax))
      continue;

    for (size_t j = (int)RES_DESKTOP; j < CDisplaySettings::GetInstance().ResolutionInfoSize(); j++)
    {
      RESOLUTION_INFO info = CServiceBroker::GetWinSystem()->GetGfxContext().GetResInfo((RESOLUTION)j);

      if (info.iScreenWidth  == curr.iScreenWidth &&
          info.iScreenHeight == curr.iScreenHeight &&
          (info.dwFlags & D3DPRESENTFLAG_MODEMASK) == (curr.dwFlags & D3DPRESENTFLAG_MODEMASK))
      {
        if (info.fRefreshRate <= override.refreshmax &&
            info.fRefreshRate >= override.refreshmin)
        {
          resolution = (RESOLUTION)j;

          if (fallback)
          {
            CLog::Log(
                LOGDEBUG,
                "Found Resolution {} ({}) from fallback (refreshmin:{:.3f} refreshmax:{:.3f})",
                info.strMode, resolution, override.refreshmin, override.refreshmax);
          }
          else
          {
            CLog::Log(LOGDEBUG,
                      "Found Resolution {} ({}) from override of fps {:.3f} (fpsmin:{:.3f} "
                      "fpsmax:{:.3f} refreshmin:{:.3f} refreshmax:{:.3f})",
                      info.strMode, resolution, fps, override.fpsmin, override.fpsmax,
                      override.refreshmin, override.refreshmax);
          }

          weight = RefreshWeight(info.fRefreshRate, fps);

          return true; //fps and refresh match with this override, use this resolution
        }
      }
    }
  }

  return false; //no override found
}

//distance of refresh to the closest multiple of fps (multiple is 1 or higher), as a multiplier of fps
float CResolutionUtils::RefreshWeight(float refresh, float fps)
{
  float div   = refresh / fps;
  int round = MathUtils::round_int(static_cast<double>(div));

  float weight = 0.0f;

  if (round < 1)
    weight = (fps - refresh) / fps;
  else
    weight = fabs(div / round - 1.0f);

  // punish higher refreshrates and prefer better matching
  // e.g. 30 fps content at 60 hz is better than
  // 30 fps at 120 hz - as we sometimes don't know if
  // the content is interlaced at the start, only
  // punish when refreshrate > 60 hz to not have to switch
  // twice for 30i content
  if (refresh > 60 && round > 1)
    weight += round / 10000.0f;

  return weight;
}

RESOLUTION CResolutionUtils::WholeMultipleKept()
{
  return static_cast<RESOLUTION>(g_wholeMultipleKept.load());
}

void CResolutionUtils::ForgetWholeMultipleKept()
{
  g_wholeMultipleKept = RES_INVALID;
}

bool CResolutionUtils::HasWhitelist()
{
  std::vector<CVariant> indexList = CServiceBroker::GetSettingsComponent()->GetSettings()->GetList(CSettings::SETTING_VIDEOSCREEN_WHITELIST);
  return !indexList.empty();
}

void CResolutionUtils::PrintWhitelist()
{
  std::string modeStr;
  auto indexList = CServiceBroker::GetSettingsComponent()->GetSettings()->GetList(
      CSettings::SETTING_VIDEOSCREEN_WHITELIST);
  if (!indexList.empty())
  {
    for (const auto& mode : indexList)
    {
      auto i = CDisplaySettings::GetInstance().GetResFromString(mode.asString());
      const RESOLUTION_INFO info = CServiceBroker::GetWinSystem()->GetGfxContext().GetResInfo(i);
      modeStr.append("\n" + info.strMode);
    }

    CLog::Log(LOGDEBUG, "[WHITELIST] whitelisted modes:{}", modeStr);
  }
}

void CResolutionUtils::GetMaxAllowedScreenResolution(unsigned int& width, unsigned int& height)
{
  if (!CServiceBroker::GetWinSystem()->GetGfxContext().IsFullScreenRoot())
    return;

  std::vector<RESOLUTION_INFO> resList;

  auto indexList = CServiceBroker::GetSettingsComponent()->GetSettings()->GetList(
      CSettings::SETTING_VIDEOSCREEN_WHITELIST);

  unsigned int maxWidth{0};
  unsigned int maxHeight{0};

  if (!indexList.empty())
  {
    for (const auto& mode : indexList)
    {
      RESOLUTION res = CDisplaySettings::GetInstance().GetResFromString(mode.asString());
      RESOLUTION_INFO resInfo{CServiceBroker::GetWinSystem()->GetGfxContext().GetResInfo(res)};
      if (static_cast<unsigned int>(resInfo.iScreenWidth) > maxWidth &&
          static_cast<unsigned int>(resInfo.iScreenHeight) > maxHeight)
      {
        maxWidth = static_cast<unsigned int>(resInfo.iScreenWidth);
        maxHeight = static_cast<unsigned int>(resInfo.iScreenHeight);
      }
    }
  }
  else
  {
    std::vector<RESOLUTION> resList;
    CServiceBroker::GetWinSystem()->GetGfxContext().GetAllowedResolutions(resList);

    for (const auto& res : resList)
    {
      RESOLUTION_INFO resInfo{CServiceBroker::GetWinSystem()->GetGfxContext().GetResInfo(res)};
      if (static_cast<unsigned int>(resInfo.iScreenWidth) > maxWidth &&
          static_cast<unsigned int>(resInfo.iScreenHeight) > maxHeight)
      {
        maxWidth = static_cast<unsigned int>(resInfo.iScreenWidth);
        maxHeight = static_cast<unsigned int>(resInfo.iScreenHeight);
      }
    }
  }

  width = maxWidth;
  height = maxHeight;
}
