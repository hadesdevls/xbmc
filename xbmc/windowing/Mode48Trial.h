/*
 *  Copyright (C) 2026 Hades
 *  This file is part of LibreELEC Hades. It is not in Kodi as Team Kodi publishes it.
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "windowing/Resolution.h"

#include <cstdint>
#include <functional>
#include <vector>

namespace KODI::WINDOWING::MODE48
{

/*!
 * \brief Hades: "Try 48 Hz on this display" in Kodi (Mode48.h, which has what is decided): the
 *        display in use, its answers, the choice for a video and the question
 *
 * The answers are kept in special://profile/hades-48hz.txt.
 */
class CMode48
{
public:
  //! The display in use is the one of this EDID (the window system, wherever it takes the display):
  //! it is known by the SHA-256 of the EDID; empty: not known
  static void SetDisplay(const std::vector<uint8_t>& edid);

  //! Another video begins: a shape of 48 Hz that was refused in the one before leaves the other shape
  //! to ask about from now on (CVideoPlayer::OpenVideoStream(); not in the same video, whose mode may
  //! be chosen again in the middle of it)
  static void NewVideo();

  /*!
   * \brief The resolution for a video, at the end of Kodi's choice
   *        (CResolutionUtils::ChooseBestResolution()): res, Kodi's choice, or the 48 Hz mode made for
   *        it (CDisplaySettings::AddDoubled()), which stands in for res. With the setting off (its
   *        default), res, and nothing else is read.
   * \param sized gives the resolution whose size and rate the mode is made for: res, or, for native
   *        Dolby Vision, the one that the video gets without it (Kodi's choice before the size of its
   *        transport, CResolutionUtils::FindDVTransportResolution(), at the size that "Adjust display
   *        resolution" gives it). Asked only with the setting on, for a video of 47.952 or 48 fps.
   *        Native Dolby Vision goes in no 48 Hz mode (DVBRIDGE::IsTransportMode()): such a video gets
   *        the 48 Hz mode that it gets without it, so that Dolby Vision never changes the cadence;
   *        Kodi's choice goes on from it while the display is in the mode made
   *        (CDisplaySettings::DoubledStart())
   * \param is3D a 3D video: only where the display is told of no 3D for it (CWinSystemBase::
   *        StereoIsTold()), as its two halves go out as they are in the mode made
   * \param nativeDV the video is for native Dolby Vision output (said in the log)
   * \param hdr the video goes out with an HDR signal, or may (not known to be SDR)
   * \param byOverride a refresh rate override of advancedsettings.xml chose res
   * \param wholeMultipleKept res is the mode the display is in, kept as a whole-number multiple
   */
  static RESOLUTION Choose(RESOLUTION res,
                           const std::function<RESOLUTION()>& sized,
                           float fps,
                           bool is3D,
                           bool nativeDV,
                           bool hdr,
                           bool byOverride,
                           bool wholeMultipleKept);

  /*!
   * \brief The change to res, a resolution made here, was made, or not
   *        (CGraphicContext::SetVideoResolutionInternal()). Made: a job follows the mode to the
   *        output (CWinSystemBase::DoubledModeOutcome()); where the driver refuses it, as where it was
   *        not made, that counts as a refusal and Kodi's own choice comes back; once on the output,
   *        the question opens, where it is due. Never blocks.
   */
  static void Changed(RESOLUTION res, bool made);

  //! The setting was turned off: every answer goes, a question still open counts no more, and a video
  //! in such a mode goes back to Kodi's own choice
  static void Forget();
};

} // namespace KODI::WINDOWING::MODE48
