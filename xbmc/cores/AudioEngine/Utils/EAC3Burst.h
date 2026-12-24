/*
 *  Copyright (C) 2026 LibreELEC Hades
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include <cstdint>
#include <optional>
#include <vector>

namespace AE
{

/*!
 * \brief Hades: the frames of an E-AC-3 stream of 1, 2 or 3 blocks, joined into the six blocks that
 * a burst of IEC 61937-3 carries
 *
 * A frame of E-AC-3 has 1, 2, 3 or 6 blocks of 256 samples, and a burst carries 6 (1536 samples,
 * 32 ms at 48 kHz): CAEStreamInfo::m_repeat frames. The frames of a stream of fewer blocks are
 * joined here, before they go to the audio engine, so that each burst is one packet that lasts as
 * long as it plays, with the time of its first frame. A frame is the independent frame with its
 * dependent ones, as the parser gives it. Frames of six blocks go on as they are.
 *
 * What is joined is never sent incomplete: a burst that a Reset() or a change in the number of
 * blocks of the stream leaves unfinished is not sent, and neither is one that would not fit in a
 * burst.
 *
 * The encoder groups the frames in sets of six blocks, and marks the first of each (convsync; blkid
 * in a stream converted from AC-3): a converter to AC-3 begins a frame there. After a start, a seek
 * or a change of the stream, the first burst begins with the first frame of a set, so that each
 * burst is a set as the encoder made it. The frames before it are not sent: fewer than a burst, as a
 * set is that long. They are kept until it comes, and where none of the frames of a burst is the
 * first of a set (a stream that marks none), they are that burst, as when nothing was sought: no
 * frame is lost to the search, and no burst waits for it.
 */
class CEAC3Burst
{
public:
  //! The most that a burst carries: 24576 bytes, less its header
  static constexpr unsigned int MAX_SIZE = 24576 - 8;

  enum class Result
  {
    FRAME, //!< the frame is a burst by itself: it goes on as it is
    PART, //!< kept, for a burst that is not complete
    BURST, //!< a burst is complete: Data(), Size() and Time() until the next Add() or Reset()
    TOO_LARGE, //!< the burst would not fit, and nothing of it is sent
    //! kept while the first frame of a set of six blocks is sought, after a start: not sent where
    //! one comes, and the burst where none of its frames is one
    BEFORE_SET,
  };

  /*!
   * \brief Whether Add() asks if the next frame, in a stream of \p perBurst frames a burst, is the
   *        first of a set of six blocks: after a start, a seek or a change of the stream
   */
  bool SeeksSet(unsigned int perBurst) const
  {
    return perBurst > 1 && (perBurst != m_perBurst || m_seeking);
  }

  /*!
   * \param frame the frame, with its dependent ones
   * \param size its size
   * \param perBurst how many of them a burst carries (CAEStreamInfo::m_repeat)
   * \param time its time, if it has one
   * \param frameTime what it lasts, in the unit of \p time
   * \param beginsSet whether it is the first frame of a set of six blocks (asked while SeeksSet())
   */
  Result Add(const uint8_t* frame,
             unsigned int size,
             unsigned int perBurst,
             std::optional<double> time,
             double frameTime,
             bool beginsSet = true)
  {
    if (perBurst != m_perBurst)
    {
      Reset();
      m_perBurst = perBurst;
      m_seeking = perBurst > 1;
    }
    if (perBurst <= 1)
      return Result::FRAME;

    // the first frame of a set: the burst begins with it, and what was kept before it is not sent
    if (m_seeking && beginsSet)
    {
      m_seeking = false;
      m_frames = 0;
    }

    if (m_frames == 0)
    {
      m_data.clear();
      m_time.reset();
      m_tooLarge = false;
    }
    if (!m_time && time)
      m_time = *time - m_frames * frameTime;
    if (m_data.size() + size > MAX_SIZE)
      m_tooLarge = true;
    else if (!m_tooLarge)
      m_data.insert(m_data.end(), frame, frame + size);

    if (++m_frames < perBurst)
      return m_seeking ? Result::BEFORE_SET : Result::PART;
    // (none of the frames of the burst began a set: they are the burst, and the next one follows)
    m_seeking = false;
    m_frames = 0;
    return m_tooLarge ? Result::TOO_LARGE : Result::BURST;
  }

  //! \brief Nothing that was kept is sent: what comes next does not follow it
  void Reset()
  {
    m_frames = 0;
    m_perBurst = 0;
    m_seeking = false;
    m_data.clear();
    m_time.reset();
    m_tooLarge = false;
  }

  //! The first six-block frame after shorter ones still has to close the old set.
  bool NeedsAssembly(unsigned int perBurst) const { return perBurst != 1 || m_perBurst > 1; }

  //! Even if the next frame belongs to this set, it cannot complete the burst.
  bool NeedsAnotherFrame(unsigned int perBurst) const
  {
    return perBurst > 1 && (perBurst != m_perBurst || m_frames + 1 < perBurst);
  }

  const uint8_t* Data() const { return m_data.data(); }
  unsigned int Size() const { return static_cast<unsigned int>(m_data.size()); }
  //! \brief The time of the first frame of the burst, if any of its frames had one
  std::optional<double> Time() const { return m_time; }

private:
  std::vector<uint8_t> m_data;
  unsigned int m_frames{0};
  unsigned int m_perBurst{0};
  bool m_seeking{false}; //!< the first frame of a set is sought: what is kept may be before it
  std::optional<double> m_time;
  bool m_tooLarge{false};
};

} // namespace AE
