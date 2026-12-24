/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include <cstdint>
#include <string>
#include <vector>

class CFileItem;

namespace KODI::DOVI
{

//! The brightness of a whole Dolby Vision film, from the level 1 metadata of every frame's RPU, one bucket a
//! second: the brightest frame of that second and the mean of the frames' average light (12-bit PQ codes)
struct L1Series
{
  struct Bucket
  {
    uint16_t maxPq = 0;
    uint32_t avgSum = 0; //!< the frames' average light added up
    uint32_t count = 0; //!< frames in this second
    uint16_t AvgPq() const { return count ? static_cast<uint16_t>(avgSum / count) : 0; }
  };
  std::vector<Bucket>
      buckets; //!< one a second from the first frame; a second without an RPU is all zero
  uint64_t frames = 0; //!< frames with a level 1 block
  uint16_t peakPq = 0; //!< the brightest frame of the film
  double meanAvgPq = 0.0; //!< the mean of every frame's average light
};

/*!
 * \brief The graph of the film's brightness: written as an image (the brightest frame and the mean light of
 * each moment, on the PQ scale with lines at 100, 1000 and 4000 nits) for the interface to show, and as the
 * series itself, kept per file.
 *
 * Only for a file on a local disk (reading the whole of a stream from the network would compete with it):
 * when such a file with Dolby Vision starts, the series kept for it is shown at once, or a reader starts in
 * the background, at the lowest CPU and disk priority and at a bounded rate, that measures it and shows the
 * part measured as it goes. It stops when the file stops.
 *
 * Hades: a film from anywhere else is drawn as it has played, from the metadata of the pictures shown
 * (DoviL1Seen.h), while the player information is open: ShowSeen().
 *
 * The interface reads it from properties of the home window: hades.l1graph (the image), hades.l1graph.progress
 * (0-100; empty for one drawn as it has played), hades.l1graph.peak and hades.l1graph.mean (nits, whole numbers), hades.l1graph.duration (seconds of
 * film the graph spans).
 */
class CL1Graph
{
public:
  //! The player started a file (its audio and video): IPlayerCallback::OnAVStarted(), on the player's thread
  static void Started(const CFileItem& item);
  //! The player stopped or ended; also done before another file starts. Waits for the reader to stop (it stops
  //! within one read of 1 MiB or 50 ms of its pacing)
  static void Stopped();

  /*!
   * \brief Hades: shows a film as it has played, on another thread; nothing where the whole of it is
   * measured, where the setting is off or while the image before is still being made
   * \param duration of the film in seconds; 0 where it is not known
   */
  static void ShowSeen(const L1Series& seen, double duration);

  //! A frame's level 1 PQ codes, \p seconds into the film, added to the series (for the reader and the tests)
  static void Add(L1Series& series, double seconds, uint16_t maxPq, uint16_t avgPq);
  //! The film's figures once every frame is in: peakPq and meanAvgPq
  static void Finish(L1Series& series);
  //! The image of a series over a film of \p duration seconds: \p width x \p height pixels, 4 bytes each in
  //! the order blue, green, red, alpha
  static std::vector<uint8_t> Draw(const L1Series& series, double duration, int width, int height);
  //! The series as kept in a file, and back; false for a file that is not one
  static std::string Serialize(const L1Series& series);
  static bool Deserialize(const std::string& data, L1Series& series);
};

} // namespace KODI::DOVI
