/*
 *  Copyright (C) 2026 Hades
 *  This file is part of LibreELEC Hades. It is not in Kodi as Team Kodi publishes it.
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "RepeatedField.h"

#include <cmath>
#include <cstdint>

namespace KODI::VIDEOPLAYER
{
/*!
 * \brief (Hades) The times at which the pictures of a soft telecined film are shown
 *
 * A film with soft telecine (CSoftTelecineDetector) has its pictures 33.4 and 50.1 ms apart in
 * the times of the stream, because its fields are counted 3, 2, 3, 2 at 59.94 per second: the
 * pictures are 41.7 ms apart (1001/24000 s) on average, and 8.3 ms early or on time. Shown at
 * 23.976 Hz that unevenness makes a picture come a refresh too early, and the one before it
 * not at all. Each picture is therefore shown at the n-th of the times that are 1001/24000 s
 * apart from the first, as long as the time of the stream stays near it; if it does not (the
 * stream jumps, or it does not run at the pace of the film) the times start again from the
 * time of the stream. The pictures are the ones that were decoded; only when each is shown is
 * made even. A film at 24 in a sequence at 30 (KODI::MPEG2::FilmRateOf()) has its pictures 1/24 s
 * apart (SetDuration()).
 */
class CFilmTimer
{
public:
  static constexpr double DURATION =
      1000000.0 * 1001.0 / 24000.0; //!< of a film picture, in DVD_TIME_BASE units (24000/1001)
  //! of a picture of the stream as it is coded, 1001/30000 s: the pulldown codes four pictures of
  //! the film as five of the stream, in fields
  static constexpr double CODED_DURATION = DURATION * 4.0 / 5.0;
  static constexpr double TOLERANCE =
      25000.0; //!< how far the time of the stream may be from the pace

  void Reset() { m_anchored = false; }

  //! \brief The duration of a picture of the film (DURATION, or 1/24 s for a film at 24); one that
  //!        is no duration of a film between 20 and 30 pictures a second gives DURATION. A film
  //!        with soft telecine has four pictures in five coded frames, and the times of its
  //!        stream stay within TOLERANCE of the pace.
  void SetDuration(double duration)
  {
    m_duration = duration >= 1000000.0 / 30.0 && duration <= 1000000.0 / 20.0 ? duration : DURATION;
    m_coded = m_duration * 4.0 / 5.0;
    m_tolerance = TOLERANCE;
    m_anchored = false;
  }

  /*!
   * \brief (Hades) The pace of a film put back together from its fields (FieldCadence.h): the
   *        duration of a picture of the film and of a coded frame (one of them out of range gives
   *        the soft telecine's, SetDuration())
   *
   * Each picture of such a film comes out of the filters with the time of a coded frame that it
   * was taken from: in 3:2 pulldown the four pictures of a cycle of five frames are up to a coded
   * frame and a half off the pace (8.3 ms early to 16.7 ms late against the first field of each
   * picture), and up to a coded frame in a film at 25 in 30. The times start again from the
   * stream only where it is off by more than a picture of the film: a jump, not the cadence.
   */
  void SetFilmPace(double duration, double coded)
  {
    SetDuration(duration);
    if (m_duration != duration || coded < 1000000.0 / 60.0 || coded > m_duration)
      return;
    m_coded = coded;
    m_tolerance = m_duration;
  }

  //! \brief ... of a picture of the film, and of one of the stream as it is coded
  double Duration() const { return m_duration; }
  double CodedDuration() const { return m_coded; }
  double Tolerance() const { return m_tolerance; }

  /*!
   * \brief The time of the next film picture
   * \param pts the time of the picture in the stream, or the running guess (the end of the picture
   *        before it) where the picture has none
   * \param hasTimestamp whether the picture has a time of its own
   */
  double Next(double pts, bool hasTimestamp)
  {
    if (m_anchored && hasTimestamp &&
        std::fabs(pts - (m_anchor + static_cast<double>(m_count) * m_duration)) > m_tolerance)
      m_anchored = false;
    if (!m_anchored)
    {
      m_anchor = pts;
      m_count = 0;
      m_anchored = true;
    }
    return m_anchor + static_cast<double>(m_count++) * m_duration;
  }

private:
  double m_duration = DURATION;
  double m_coded = CODED_DURATION;
  double m_tolerance = TOLERANCE;
  bool m_anchored = false;
  double m_anchor = 0.0;
  int64_t m_count = 0;
};

/*!
 * \brief (Hades) The time and the duration that a decoded picture goes out with, in a stream that
 *        is a film with soft telecine (\p film) or in any other
 *
 * In such a film, a picture that is shown at its pace (\p atFilmPace: the normal speed, and a
 * picture that is not interlaced) takes the next of the times of the film (CFilmTimer) and lasts a
 * picture of the film. Every other picture is timed as Kodi times a picture with repeated fields
 * (RepeatedFieldTiming()), from the duration of a picture of the stream: \p frameDuration, which
 * in such a film is a coded picture (CFilmTimer::CodedDuration(), 1001/30000 s), not the
 * 1001/24000 s of the film that the stream says. With the film's, the video in a film (its
 * interlaced pictures, at 29.97) and every picture at a speed other than normal lasted a quarter
 * more each, and those of them without a time of their own (a disc gives one to some pictures
 * only) came later and later until the next picture with a time went back. After such a picture
 * the times of the film start again
 * from the picture that resumes it: without a time of its own, it took the n-th time after the
 * last stretch of film, seconds before the video that came between.
 * \param asFilm set to whether the picture took a time of the film (the running guess of the time
 *        of the next picture goes on from it)
 */
inline PictureTime PictureTimeOf(CFilmTimer& timer,
                                 bool film,
                                 bool atFilmPace,
                                 double pts,
                                 bool hasTimestamp,
                                 double frameDuration,
                                 double repeatPicture,
                                 bool& asFilm)
{
  asFilm = film && atFilmPace;
  if (asFilm)
    return {timer.Next(pts, hasTimestamp), timer.Duration()};
  timer.Reset();
  return RepeatedFieldTiming(pts, film ? timer.CodedDuration() : frameDuration, repeatPicture);
}

/*!
 * \brief (Hades) Whether the frame rate that the times of the pictures give replaces the one the
 *        player has (CVideoPlayerVideo::CalcFrameRate())
 *
 * Never in a stream that is a film with soft telecine (\p film): its rate is that of the film for
 * the whole stream, and the display mode is chosen once for it. The video in such a film
 * (interlaced pictures at 29.97: titles, a part shot on video) gives 29.97 once it lasts some
 * seconds with a time on each picture, and the mode went to 59.94 Hz there and back to 23.976 Hz
 * with the next stretch of film: two changes of the display mode in the middle of the video.
 * Otherwise as Kodi does: where the rate measured is more than \p tolerance from the player's, or
 * the player has none.
 */
inline bool MeasuredRateReplaces(
    bool film, double current, double measured, bool invalid, double tolerance)
{
  return !film && (std::fabs(current - measured) > tolerance || invalid);
}
} // namespace KODI::VIDEOPLAYER
