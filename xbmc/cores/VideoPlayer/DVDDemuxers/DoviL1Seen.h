/*
 *  Copyright (C) 2026 Hades
 *  This file is part of LibreELEC Hades. It is not in Kodi as Team Kodi publishes it.
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "DoviL1Graph.h"

#include <algorithm>
#include <cstdint>
#include <limits>

namespace KODI::DOVI
{

/*!
 * \brief Hades: the light of a film as it has played, for one that is not read ahead (CL1Graph): from a
 * network share or from the internet, where a second reading would compete with the player's own.
 *
 * Each picture shown gives its level 1 metadata, which are at hand: a comparison and an addition. Twice a
 * second what came in goes to its second of the film. All on the thread that presents the pictures.
 */
class CL1Seen
{
public:
  //! A picture was shown: the brightest point and the average of its level 1, as 12-bit PQ codes
  void Picture(int maxPq, int avgPq)
  {
    if (maxPq < 0 || avgPq < 0)
      return;
    m_max = std::max(m_max, static_cast<uint16_t>(std::min(maxPq, 4095)));
    m_sum += static_cast<uint32_t>(std::min(avgPq, 4095));
    ++m_count;
  }

  /*!
   * \brief The pictures since the last look belong to this moment of the film
   * \param video its number; another one begins again, and 0 is none
   * \param seeks a count that a jump raises: what came before it belongs to no known moment
   * \param film seconds
   * \param steady it plays at its own speed: not paused, nor on its way to another place
   */
  void Look(unsigned int video, unsigned int seeks, double film, bool steady)
  {
    if (video != m_video)
    {
      m_series = {};
      m_second = NONE;
      m_new = false;
    }
    const bool same = video == m_video && seeks == m_seeks;
    m_video = video;
    m_seeks = seeks;
    if (video != 0 && same && steady && m_count != 0 && film >= 0.0 && film < LONGEST)
    {
      // (half of the time between two looks before now, where these pictures are)
      const size_t second = static_cast<size_t>(std::max(film - 0.25, 0.0));
      if (m_series.buckets.size() <= second)
        m_series.buckets.resize(second + 1);
      L1Series::Bucket& bucket = m_series.buckets[second];
      // seen before: its average is counted again, not twice
      if (second != m_second && bucket.count != 0)
      {
        m_series.frames -= bucket.count;
        bucket.avgSum = 0;
        bucket.count = 0;
      }
      m_second = second;
      bucket.maxPq = std::max(bucket.maxPq, m_max);
      bucket.avgSum += m_sum;
      bucket.count += m_count;
      m_series.frames += m_count;
      m_new = true;
    }
    m_max = 0;
    m_sum = 0;
    m_count = 0;
  }

  const L1Series& Series() const { return m_series; }
  //! Whether anything came in since the last time this was asked
  bool TakeNew()
  {
    const bool any = m_new;
    m_new = false;
    return any;
  }

private:
  static constexpr size_t NONE = std::numeric_limits<size_t>::max();
  static constexpr double LONGEST = 48.0 * 3600.0; //!< (CL1Graph::Add(): longer is not a film)
  L1Series m_series;
  unsigned int m_video = 0;
  unsigned int m_seeks = 0;
  size_t m_second = NONE;
  bool m_new = false;
  uint16_t m_max = 0;
  uint32_t m_sum = 0;
  uint32_t m_count = 0;
};

} // namespace KODI::DOVI
