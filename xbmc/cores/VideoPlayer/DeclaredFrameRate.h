/*
 *  Copyright (C) 2026 Hades
 *  This file is part of LibreELEC Hades. It is not in Kodi as Team Kodi publishes it.
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "cores/VideoPlayer/Interface/TimingConstants.h"

#include <cmath>

/*!
 * \brief Hades: the frame rate that a video stream declares, once the timestamps of its pictures
 *        confirm it
 *
 * For a stream whose demuxer gives no frame rate (a transport stream joined live is opened without
 * avformat_find_stream_info()), VideoPlayerVideo configures the renderer with none and measures one
 * from the timestamps, which takes some 150 pictures: the display then changes its refresh rate
 * several seconds into the video. The decoder knows the rate the bitstream declares (the timing of
 * the VUI of H.264 and HEVC, the sequence header of MPEG-2), but a declaration is not always the
 * rate: the VUI timing of H.264 and HEVC is a clock tick, which is the frame rate only when the
 * stream says its rate is fixed (and FFmpeg does not look), a field-coded HEVC stream declares its
 * field rate, and encoders exist that declare half or twice the rate.
 *
 * So the declaration is taken only when the timestamps say the same: RUN intervals in a row,
 * between pictures in the order they are shown, each within TOLERANCE of one period of the
 * declared rate. A variable rate, a declaration that is not the rate of the pictures, a picture
 * without its own timestamp, or timestamps with a coarser clock (milliseconds) leave it untaken,
 * and the rate is measured as before.
 */
class CDeclaredFrameRate
{
public:
  static constexpr int RUN = 8;
  static constexpr double TOLERANCE = 0.005; //!< of one period
  static constexpr double MIN_RATE = 5.0; //!< the range VideoPlayerVideo takes from a demuxer
  static constexpr double MAX_RATE = 120.0;

  void Reset()
  {
    m_rate = 0.0;
    m_lastPts = DVD_NOPTS_VALUE;
    m_run = 0;
  }

  /*!
   * \brief A picture in the order it is shown
   * \param pts its own timestamp (DVD_NOPTS_VALUE when it has none), in DVD_TIME_BASE units
   * \param declaredRate the rate the bitstream declares now, 0 when none
   * \return the declared rate once the timestamps confirm it, else 0
   */
  double Add(double pts, double declaredRate)
  {
    if (!(declaredRate >= MIN_RATE && declaredRate <= MAX_RATE) || pts == DVD_NOPTS_VALUE)
    {
      Reset();
      return 0.0;
    }
    if (declaredRate != m_rate)
    {
      m_rate = declaredRate;
      m_run = 0;
    }
    const double period = DVD_TIME_BASE / declaredRate;
    if (m_lastPts != DVD_NOPTS_VALUE && std::fabs(pts - m_lastPts - period) <= period * TOLERANCE)
      ++m_run;
    else
      m_run = 0;
    m_lastPts = pts;
    return m_run >= RUN ? m_rate : 0.0;
  }

private:
  double m_rate = 0.0;
  double m_lastPts = DVD_NOPTS_VALUE;
  int m_run = 0;
};
