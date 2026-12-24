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
#include <cstddef>
#include <cstdint>
#include <deque>
#include <vector>

/*!
 * \file
 * \brief The light of the last pictures of the film, one by one, for whoever adjusts how fast the tone curve follows its
 *        scenes and wants to see it. All of it is known on the processor already, for the curve itself: nothing is read
 *        back from the GPU for this, and nothing is kept unless somebody looks. Nothing of GL and nothing of Kodi is
 *        here.
 */
namespace HADES_SCOPES
{

//! What the tone curve had of a picture, cd/m2
struct CurveLight
{
  float film = -1.0f; //!< the brightest of that picture; under 0: not measured picture by picture
  float shown = -1.0f; //!< ... and what the display has of it
  float counted = 0.0f; //!< the brightest that the curve counted with: of its scene, or of the whole film
};

class CLastPictures
{
public:
  static constexpr double SECONDS = 12.0;
  static constexpr double GAP = 1.0; //!< further on than this, it is another place of the film
  static constexpr size_t MOST = 1500; //!< (12 s of 120 pictures a second, and some more)
  static constexpr size_t BYTES = 8; //!< of a picture in Coded()

  void Add(double seconds, const CurveLight& light)
  {
    if (!std::isfinite(seconds))
      return;
    if (!m_pictures.empty())
    {
      const double last = m_pictures.back().seconds;
      if (seconds == last)
        m_pictures.pop_back();
      else if (seconds < last || seconds > last + GAP)
        m_pictures.clear();
    }
    m_pictures.push_back({seconds, light});
    if (m_pictures.size() > MOST)
      m_pictures.pop_front();
  }
  void Clear() { m_pictures.clear(); }
  bool Empty() const { return m_pictures.empty(); }

  //! When the first of those of the last so many seconds is; nothing is said of none
  double From(double last = SECONDS) const { return Empty() ? 0.0 : First(last)->seconds; }
  /*!
   * \brief Those, 8 bytes each, little endian: the milliseconds since the first, and the film, the display and what the
   *        curve counts with, each as light on the scale of ST 2084 from 0 to 65534, or 65535 where it is not known
   */
  std::vector<uint8_t> Coded(double last = SECONDS) const
  {
    std::vector<uint8_t> out;
    const double from = From(last);
    const auto put = [&out](int v)
    {
      out.push_back(static_cast<uint8_t>(v & 0xFF));
      out.push_back(static_cast<uint8_t>(v >> 8 & 0xFF));
    };
    for (auto it = First(last); it != m_pictures.end(); ++it)
    {
      put(static_cast<int>(std::lround((it->seconds - from) * 1000.0)));
      for (const float light : {it->light.film, it->light.shown, it->light.counted})
        put(CodeOf(light));
    }
    return out;
  }

  static int CodeOf(float light)
  {
    if (!(light >= 0.0f))
      return 65535;
    const double y = std::pow(std::min(static_cast<double>(light) / 10000.0, 1.0), 2610.0 / 16384.0);
    const double code = std::pow((3424.0 / 4096.0 + 2413.0 / 128.0 * y) / (1.0 + 2392.0 / 128.0 * y), 2523.0 / 32.0);
    return static_cast<int>(std::lround(code * 65534.0));
  }

private:
  struct Picture
  {
    double seconds;
    CurveLight light;
  };
  std::deque<Picture>::const_iterator First(double last) const
  {
    const double from = Empty() ? 0.0 : m_pictures.back().seconds - last;
    return std::ranges::find_if(m_pictures, [from](const Picture& p) { return p.seconds >= from; });
  }
  std::deque<Picture> m_pictures;
};

} // namespace HADES_SCOPES
