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

/*!
 * \file
 * \brief Hades: where a correction of the sync of a passthrough stream lands (CActiveAE::SyncStream())
 *
 * A passthrough stream cannot be resampled: it is put back in sync with the video by pauses (the
 * stream is ahead: a pause as long as the error, IEC 61937 pause bursts) or by packets left out (it
 * is behind: a packet at a time, TrueHD 20 ms, E-AC-3 32 ms, DTS 10.7 ms). Up to 1.2.3 a correction
 * stopped as soon as the error was within 30 ms, and the stream kept what was left, different for
 * each start, seek and resume (the owner's TrueHD: -26 ms after one start, -15 after another, -13
 * after a resume), until the error passed the threshold of 100 ms. Now it goes on to where the sound
 * can be put: ahead, within a millisecond; behind, within half a packet (one more packet would leave
 * it as far ahead). The errors of TrueHD are measured scaled (TRUEHD_SYNC_ERROR_SCALE), and every
 * length here is scaled as they are (scale).
 */
namespace AE::SYNC
{

//! a correction has landed: error and packet scaled as the measure is (ms times scale)
inline bool RawLanded(double error, double packet, double scale)
{
  if (error >= 0)
    return error < 1.0 * scale;
  return -error <= packet / 2;
}

/*!
 * \brief The error (unscaled, ms) from which a passthrough stream that resumed from a pause is put
 *        back: where a correction lands, and at least 10 ms (an average of the error moves by a few
 *        ms from one to the next: a resume within that is left alone)
 */
inline double RawResumeCheckMs(double error, double packet, double scale)
{
  const double landing = error >= 0 ? 1.0 : packet / scale / 2;
  return std::max(10.0, landing);
}

} // namespace AE::SYNC
