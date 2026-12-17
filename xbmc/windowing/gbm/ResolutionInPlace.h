/*
 *  Copyright (C) 2026 Hades
 *  This file is part of LibreELEC Hades. It is not in Kodi as Team Kodi publishes it.
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

/*!
 * \file ResolutionInPlace.h
 * \brief Hades: whether a change to another resolution leaves the output as it is
 *        (CWinSystemGbm::SetResolutionInPlace())
 *
 * Kodi's list of resolutions has the mode of the desktop twice: as RES_DESKTOP, the resolution of
 * the menus by default, and as the entry of that mode in the list from RES_CUSTOM on
 * (CGraphicContext::GetAllowedResolutions()). The player does not ask for that entry: its search
 * keeps the first of equal matches, which is RES_DESKTOP, and a whitelist names its modes by
 * strings that CDisplaySettings::FindBestMatchingResolution() takes back to RES_DESKTOP. The window
 * of video calibration steps through the whole list ("nextresolution"): from RES_DESKTOP to that
 * entry, and back to the menus when it closes. Each such change, and any other one to another
 * entry of the mode on the screen, went to CWinSystemGbm::SetFullScreen(), which told every
 * subsystem that the display was lost (the audio engine closed its HDMI output and listed its
 * outputs again, a player paused its clock until the end of the loss, which comes
 * "videoscreen.delayrefreshchange" later) and committed the same mode again, while nothing of the
 * output changed.
 *
 * In place only where every fact says that the commit of the resolution would leave the output as
 * it is: the same mode by its timing (and so the same refresh rate: a change for the cadence is
 * another mode), the same window, on an output that is on and has that mode committed, with no
 * modeset pending. Anything else, and anything not known, sets the resolution as before:
 * - another mode, refresh rate or window; legacy modesetting, which does not know the mode on the
 *   output; the output off;
 * - a 3D output, or anything of 3D for the commit to do: a mode of a 3D layout, on the output or
 *   asked for, the HDMI vendor InfoFrame, a 3D output that was refused, the eyes drawn in any 3D
 *   way now or with the next frame (the change of the way they are drawn sets the resolution
 *   again itself: CGraphicContext::Flip());
 * - native Dolby Vision on the output, or waiting for a change of mode (its end, its move, its
 *   start signal, its menus), and a video that opens in native Dolby Vision;
 * - what the link carries changing with it (LinkContent: the HDR signalling of the video that
 *   opens, a picture of more than 8 bits): the depth of the link for it goes with the commit of a
 *   mode (CWinSystemGbm::QueueLinkDepth());
 * - the first commit on the output, which sets the head again anyway;
 * - a change of mode that is held or whose announcement waits, a loss of the display told already
 *   or whose end has not been told yet.
 *
 * Nothing of DRM is here: a test runs it on the host.
 */

namespace KODI
{
namespace WINDOWING
{
namespace GBM
{
namespace RESOLUTION_IN_PLACE
{

struct Facts
{
  bool atomic{false}; //!< atomic modesetting, and the output is on
  bool sameWindow{false}; //!< the resolution has the size of the window
  bool modeOfRes{false}; //!< the resolution names a mode of the connector
  bool sameTiming{false}; //!< ... with the timing of the selected mode (CCommittedMode)
  bool selectedCommitted{false}; //!< the selected mode is on the output, no modeset pending
  bool stereo{false}; //!< a 3D output, or anything of 3D for the commit of a mode to do
  bool nativeDV{false}; //!< native Dolby Vision has the output, or waits for a change of mode
  bool nativeDVOpens{false}; //!< the video that opens goes out in native Dolby Vision
  bool linkChanges{false}; //!< what the link carries after the change is not what it carries now
  bool firstCommit{false}; //!< the next commit is the first one on this output
  bool held{false}; //!< a change of mode is held, or its announcement waits
  bool lostSent{false}; //!< a loss of the display was told already for a change of mode
  bool resetPending{false}; //!< ... or the end of one has not been told yet
  bool outputOff{false}; //!< the output was turned off after flips that did not come
};

constexpr bool InPlace(const Facts& f)
{
  return f.atomic && f.sameWindow && f.modeOfRes && f.sameTiming && f.selectedCommitted &&
         !f.stereo && !f.nativeDV && !f.nativeDVOpens && !f.linkChanges && !f.firstCommit &&
         !f.held && !f.lostSent && !f.resetPending && !f.outputOff;
}

} // namespace RESOLUTION_IN_PLACE
} // namespace GBM
} // namespace WINDOWING
} // namespace KODI
