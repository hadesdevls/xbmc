/*
 *  Copyright (C) 2026 Hades
 *  This file is part of LibreELEC Hades. It is not in Kodi as Team Kodi publishes it.
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

// Hades: a picture whose timestamp was damaged, far ahead of the pictures around it (a corrupt PTS
// in a damaged recording or download: FFmpeg's decoder hands it on as it comes), reaches the render
// queue in its place. The queue is presented in order, its first picture when the clock reaches it:
// that one picture holds every picture queued behind it, and so the decoding and the playback, until
// the clock reaches its time, seconds or minutes later. The queue is in the order the pictures were
// decoded, which is the order they are shown in; a picture timed later than one queued after it is
// out of that order. Once a picture after it is due, it goes.
// After pannal's build of CoreELEC (p3i T4c), which recovers from such a picture by seeking. Pure,
// for the tests.

#include "cores/VideoPlayer/Interface/TimingConstants.h"

#include <cstddef>
#include <vector>

namespace KODI::RENDERQUEUE
{

/*!
 * \brief How many pictures at the head of the render queue are left out before one is presented.
 * \param queuedPts The times of the queued pictures, in the queue's order
 * \param renderPts The time the picture presented now is for
 * \return The pictures at the head that are timed later than the last queued picture that is due
 *         (none while no picture after the first is due, or the first is)
 */
inline size_t OutOfOrderHead(const std::vector<double>& queuedPts, double renderPts)
{
  if (queuedPts.size() < 2 || queuedPts[0] == DVD_NOPTS_VALUE || renderPts >= queuedPts[0])
    return 0;
  size_t due = 0;
  for (size_t i = 1; i < queuedPts.size(); ++i)
    if (queuedPts[i] != DVD_NOPTS_VALUE && renderPts >= queuedPts[i])
      due = i;
  if (due == 0)
    return 0;
  size_t drop = 0;
  while (drop < due && queuedPts[drop] != DVD_NOPTS_VALUE && queuedPts[drop] > queuedPts[due])
    ++drop;
  return drop;
}

} // namespace KODI::RENDERQUEUE
