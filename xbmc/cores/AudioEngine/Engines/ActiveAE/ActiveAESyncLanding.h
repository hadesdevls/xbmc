/*
 *  Copyright (C) 2026 Hades
 *  This file is part of LibreELEC Hades. It is not in Kodi as Team Kodi publishes it.
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include <cmath>

/*!
 * \file
 * \brief Hades: where a correction of the sync of a passthrough stream lands (CActiveAE::SyncStream())
 *
 * A passthrough stream cannot be resampled: it is put back in sync with the video by pauses (the
 * stream is ahead: a pause as long as the error, IEC 61937 pause bursts, in whole milliseconds) or by
 * packets left out (it is behind: a packet at a time, TrueHD 20 ms, E-AC-3 32 ms, DTS 10.7 ms). Up to
 * 1.2.3 a correction stopped as soon as the error was within 30 ms, and the stream kept what was
 * left, different for each start, seek and resume (the owner's TrueHD: -26 ms after one start, -15
 * after another, -13 after a resume). The 1.2.3 test builds landed behind within half a packet (one
 * more packet, it was reasoned, would leave the stream as far ahead), and the stream kept up to that
 * behind for the whole film: the owner's E-AC-3 started 495 ms behind and kept -15 ms, DTS-HD up to
 * -5 and TrueHD up to -10. But a stream left ahead is put back by a pause as long as the error, so
 * the packet that leaves it ahead is followed by such a pause: behind, packets are left out until the
 * stream is no longer behind, and the pause takes what that left ahead. Either way it lands within a
 * millisecond of the video, in the same cut of the sound (the pause stands where the last packet
 * left out would have played, and is shorter than it). The errors of TrueHD are measured scaled
 * (TRUEHD_SYNC_ERROR_SCALE), and every length here is scaled as they are (scale).
 */
namespace AE::SYNC
{

//! within a millisecond of real time, scaled as the measure is (ms times scale)
constexpr double LANDING_MS = 1.0;

//! a correction has landed: error scaled as the measure is (ms times scale)
inline bool RawLanded(double error, double scale)
{
  return std::fabs(error) < LANDING_MS * scale;
}

//! the packet in hand is left out: the stream is behind and not where a correction lands; what
//! that leaves ahead (less than a packet) is put back by a pause
inline bool RawLeaveOut(double error, double scale)
{
  return error < 0 && !RawLanded(error, scale);
}

/*!
 * \brief The error (unscaled, ms) from which a passthrough stream that resumed from a pause is put
 *        back: 10 ms, the noise of the average (an average of the error moves by a few ms from one
 *        to the next: a resume within that is left alone), ahead or behind alike now that a
 *        correction lands within a millisecond either way
 */
constexpr double RAW_RESUME_CHECK_MS = 10.0;

} // namespace AE::SYNC
