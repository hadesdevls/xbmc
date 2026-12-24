/*
 *  Copyright (C) 2005-2018 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "windowing/WholeMultiple.h"

#include <stdint.h>
#include <string>
#include <vector>

class CVariant;

typedef int DisplayMode;
#define DM_WINDOWED     -1
#define DM_FULLSCREEN    0

enum RESOLUTION
{
  RES_INVALID        = -1,
  RES_WINDOW         = 15,
  RES_DESKTOP        = 16,          // Desktop resolution
  RES_CUSTOM         = 16 + 1,      // First additional resolution
  //! Hades: the first place of a resolution made for a video (CDisplaySettings::AddDoubled(),
  //! windowing/Mode48.h), after every place of the list; here also so that the enum holds the
  //! places from it on
  RES_HADES_DOUBLED  = 0x48000,
};

struct OVERSCAN
{
  int left;
  int top;
  int right;
  int bottom;
public:
  OVERSCAN()
  {
    left = top = right = bottom = 0;
  }
  OVERSCAN(const OVERSCAN& os)
  {
    left = os.left; top = os.top;
    right = os.right; bottom = os.bottom;
  }
  OVERSCAN& operator=(const OVERSCAN&) = default;

  bool operator==(const OVERSCAN& other)
  {
    return left == other.left && right == other.right && top == other.top && bottom == other.bottom;
  }
  bool operator!=(const OVERSCAN& other)
  {
    return left != other.left || right != other.right || top != other.top || bottom != other.bottom;
  }
};

struct EdgeInsets
{
  float left = 0.0f;
  float top = 0.0f;
  float right = 0.0f;
  float bottom = 0.0f;

  EdgeInsets() = default;
  EdgeInsets(float l, float t, float r, float b);
};

//! @brief Provide info of a resolution
struct RESOLUTION_INFO
{
  //!< Screen overscan boundary
  OVERSCAN Overscan;

  //!< Edge insets to scale the GUI to prevent the display notch from hiding a part of the GUI
  EdgeInsets guiInsets;

  //!< Specify if it is a fullscreen resolution, otherwise windowed
  bool bFullScreen;

  //!< Width GUI resolution (pixels), may differ from the screen value if GUI resolution limit, 3D is set or in HiDPI screens
  int iWidth;

  //!< Height GUI resolution (pixels), may differ from the screen value if GUI resolution limit, 3D is set or in HiDPI screens
  int iHeight;

  //!< Number of pixels of padding between stereoscopic frames
  int iBlanking;

  //!< Screen width (logical width in pixels)
  int iScreenWidth;

  //!< Screen height (logical height in pixels)
  int iScreenHeight;

  //!< The vertical subtitle baseline position, may be changed by Video calibration
  int iSubtitles;

  //!< Properties of the resolution e.g. interlaced mode
  uint32_t dwFlags;

  //!< Pixel aspect ratio
  float fPixelRatio;

  //!< Refresh rate
  float fRefreshRate;

  //!< Resolution mode description
  std::string strMode;

  //!< Resolution output description
  std::string strOutput;

  //!< Resolution ID
  std::string strId;

  //! Hades: what a 48 Hz mode made for a video is made of ("Try 48 Hz on this display",
  //! MODE48::DoubledFrom()); it has no strId, as it is no mode of the list. Empty for any other.
  std::string strDoubledFrom;

public:
  RESOLUTION_INFO(int width = 1280, int height = 720, float aspect = 0, const std::string &mode = "");
  float DisplayRatio() const;
};

class CResolutionUtils
{
public:
  //! nativeDV: the stream is for native Dolby Vision output, which needs a transport mode
  //! (3840x2160 at 23.976 to 60 Hz): Kodi's choice keeps its refresh rate and becomes the
  //! transport mode with that refresh rate, if there is one.
  //! progressive: the decoder never marks a picture of the stream as interlaced
  //! (CDVDStreamInfo::progressive): without a whitelist, the half refresh rates (25, 29.97 and
  //! 30 Hz) are allowed for it, so that it plays at its own frame rate.
  //! video: Hades, what the video is (SDR, HDR10, Dolby Vision...): with a whitelist and the
  //! setting of whole-number multiples, an SDR or HDR10 video may keep the mode the display is in
  //! where its refresh rate is a whole-number multiple of the frame rate (WholeMultiple.h).
  //! UNKNOWN, the default, never does.
  static RESOLUTION ChooseBestResolution(
      float fps,
      int width,
      int height,
      bool is3D,
      bool nativeDV = false,
      bool progressive = false,
      KODI::WINDOWING::WholeMultipleVideo video = KODI::WINDOWING::WholeMultipleVideo::UNKNOWN);
#ifdef HAVE_DVBRIDGE
  //! A Dolby Vision transport mode: 3840x2160 progressive at 23.976 to 60 Hz, not 3D. Hades: and
  //! 1920x1080 at those rates, where native output may go out in that size (DVBRIDGE::Rasters).
  static bool IsDVTransportResolution(RESOLUTION resolution);
  //! If resolution is not a Dolby Vision transport mode, replace it by the transport mode with
  //! this refresh rate, among the whitelisted modes (all display modes without a whitelist, or
  //! when useWhitelist is false). Returns whether resolution is (now) a transport mode. Hades:
  //! one of 1920x1080 only where none of 3840x2160 is there.
  static bool FindDVTransportResolution(float refresh, bool useWhitelist, RESOLUTION& resolution);
  //! Hades: a transport mode in whose timing the driver refuses native output (CtaTiming.h) is
  //! replaced by the mode of the same size and refresh rate that it takes, where the display lists
  //! one; otherwise it stays.
  static void TakeDVTiming(RESOLUTION& resolution);
  //! The mode for a new stream when the refresh-rate adjustment is off: the current one, the
  //! transport mode with its refresh rate for native Dolby Vision, and the GUI mode again for
  //! another stream after one that got such a mode.
  static RESOLUTION ChooseDVResolutionWithoutAdjustment(bool nativeDV);
#endif
  static bool HasWhitelist();
  //! Hades: the resolution that the last choice kept as a whole-number multiple of the frame
  //! rate (WholeMultiple.h), or RES_INVALID; ForgetWholeMultipleKept() clears it
  static RESOLUTION WholeMultipleKept();
  static void ForgetWholeMultipleKept();
  static void PrintWhitelist();

  /*!
   * \brief Get the max allowed screen resolution, if fullscreen
   * \param width [OUT] Max width resolution
   * \param height [OUT] Max height resolution
   */
  static void GetMaxAllowedScreenResolution(unsigned int& width, unsigned int& height);

protected:
  static void FindResolutionFromWhitelist(float fps,
                                          int width,
                                          int height,
                                          bool is3D,
                                          bool progressive,
                                          bool nativeDV,
                                          KODI::WINDOWING::WholeMultipleVideo video,
                                          RESOLUTION& resolution);
  //! Hades: the mode the display is in (resolution) is kept as a whole-number multiple of the
  //! frame rate (WholeMultiple.h), and why it is not, in the log
  static bool KeepWholeMultiple(float fps,
                                int width,
                                int height,
                                bool is3D,
                                bool progressive,
                                bool nativeDV,
                                KODI::WINDOWING::WholeMultipleVideo video,
                                bool noWhiteList,
                                const std::vector<CVariant>& indexList,
                                RESOLUTION resolution);
  //! Hades: without a whitelist of the user, a mode at the frame rate (or twice it) at another size
  //! of the display than the video's or the menus' (ExactRateElsewhere.h); kodi.log says what was
  //! found and why nothing was looked for
  static bool FindExactRateElsewhere(float fps,
                                     int width,
                                     int height,
                                     bool is3D,
                                     bool progressive,
                                     bool nativeDV,
                                     KODI::WINDOWING::WholeMultipleVideo video,
                                     bool noWhiteList,
                                     RESOLUTION& resolution);
  static bool FindResolutionFromOverride(float fps, int width, bool is3D, RESOLUTION &resolution, float& weight, bool fallback);
  static float RefreshWeight(float refresh, float fps);
};
