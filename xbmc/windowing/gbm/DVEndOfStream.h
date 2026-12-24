/*
 *  Copyright (C) 2026 Hades
 *  This file is part of LibreELEC Hades. It is not in Kodi as Team Kodi publishes it.
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

namespace DVBRIDGE
{
/*!
 * \brief Hades: whether native output is left with one more transport frame that marks the end of
 *        the signal (EOS, ETSI GS CCM 001 table 9: "the immediate next picture contains non-HDR
 *        signal"): the packets of the last frame with EOS set, over black (dvbridge_eos.h), before
 *        the commit that restores the output (CWinSystemGbmGLESContext::EndDVBridge())
 *
 * A comparison for a display, off by default (video/dveos, advancedsettings.xml): Hades sends EOS 0
 * and leaves native output with the restoration alone, in one commit with the mode that Kodi sets
 * next where it can. Only where the transport is on the output (a frame of it went out), not
 * in Dolby Vision Low-Latency (no metadata in the picture), and once for each restoration (not
 * again when one that was refused is tried again).
 * \param setting video/dveos
 */
constexpr bool EndOfStreamFrame(bool setting, bool transportLive, bool lowLatency, bool sentAlready)
{
  return setting && transportLive && !lowLatency && !sentAlready;
}

//! Hades: the output as the frame that marks the end of the signal would go out on it
//! (EndOfStreamUnfit())
struct EndOfStreamOutput
{
  //! the selected mode is the one on the output, with no modeset pending
  //! (CDRMAtomic::IsSelectedModeCommitted())
  bool modeOnOutput = false;
  //! that mode carries the transport (DVBRIDGE::IsTransportMode())
  bool transportMode = false;
  int windowWidth = 0; //!< the window that the frame is drawn into
  int windowHeight = 0;
  //! what a commit takes of the window on the plane: the size of the resolution that was selected
  //! with the mode (CDRMUtils::SetMode())
  int sourceWidth = 0;
  int sourceHeight = 0;
};

/*!
 * \brief Hades: what keeps the frame that marks the end of the signal from going out as one more
 *        frame of the transport in the mode on the output; nullptr where nothing does
 *
 * It is drawn into the window and committed as the transport frames between the first and the
 * last one are, without a modeset (CWinSystemGbm::FlipDVBridgePage()): the mode that the commit
 * names has to be the one on the output, a mode of the transport, and the plane has to take the
 * window whole, at the size of the transport. Asked before anything is drawn: where it would not
 * go out, nothing is drawn, swapped or committed, and the request that Kodi has queued for the next
 * commit stays as it is (a commit of no buffer ends it unsent: CDRMAtomic::FlipPageTransactional()).
 * Where the restoration goes out with the mode that Kodi sets next, the frame goes before
 * that mode is selected (CWinSystemGbmGLESContext::SetFullScreen()): asked after it, it would be
 * asked of that mode and of what the plane takes of its resolution, and at 119.88 or 120 Hz, or
 * in any other mode that does not carry the transport, it would never go out.
 */
constexpr const char* EndOfStreamUnfit(const EndOfStreamOutput& out,
                                       int transportWidth,
                                       int transportHeight)
{
  if (!out.modeOnOutput)
    return "a change of mode is pending, which it would go out with";
  if (!out.transportMode)
    return "the mode on the output does not carry the transport";
  if (out.windowWidth != transportWidth || out.windowHeight != transportHeight)
    return "the window is not of the size of the transport";
  if (out.sourceWidth != transportWidth || out.sourceHeight != transportHeight)
    return "the plane would take another part of the window than the transport";
  return nullptr;
}
} // namespace DVBRIDGE
