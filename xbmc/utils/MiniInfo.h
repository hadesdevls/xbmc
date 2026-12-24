/*
 *  Copyright (C) 2026 Hades
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include <algorithm>
#include <array>
#include <optional>
#include <string>

namespace KODI::UTILS::MINI_INFO
{

//! videoscreen.hadesminiline
enum class Corner
{
  OFF = 0,
  TOP_LEFT = 1,
  TOP_RIGHT = 2,
  BOTTOM_LEFT = 3,
  BOTTOM_RIGHT = 4,
};

constexpr bool IsRight(Corner corner)
{
  return corner == Corner::TOP_RIGHT || corner == Corner::BOTTOM_RIGHT;
}
constexpr bool IsBottom(Corner corner)
{
  return corner == Corner::BOTTOM_LEFT || corner == Corner::BOTTOM_RIGHT;
}

//! What the line says
struct Parts
{
  std::string picture; //!< "Dolby Vision FEL"
  std::string sound; //!< "TrueHD Atmos"
  std::optional<double> mbits;
  std::string lost; //!< "0 lost", in the language of the interface

  bool operator==(const Parts&) const = default;
};

//! The part of the screen that is not picture, on each side, as parts of its width and height
struct Bars
{
  float left = 0.0f;
  float top = 0.0f;
  float right = 0.0f;
  float bottom = 0.0f;
};

/*!
 * \brief The line of the player information that stays over a video (videoscreen.hadesminiline)
 *
 * What it changes on the screen is what it costs: Kodi draws its interface again only where
 * something of it changed. So its words change at once where the picture, the sound or what was
 * lost do, and the rate, which moves all the time, once every RATE_S.
 *
 * It stays inside the picture, never over a black bar: the active area that a Dolby Vision display
 * is told (level 5) says what is over the bars. The bars of a video are the widest that were seen
 * of it, so that the line does not move with each change of a film that has several.
 *
 * And it gives way: where the graphics card draws the picture simpler because something is over it,
 * the line goes for the rest of that video. It never costs fidelity.
 */
class CLine
{
public:
  static constexpr double RATE_S = 5.0;

  //! twice a second; video: the number of the one that plays, 0: none
  void Look(double now, unsigned int video, const Parts& parts)
  {
    if (video != m_video)
    {
      m_video = video;
      m_bars = {};
      m_parts = {};
      m_text.clear();
      m_gaveWay = false;
      m_rateAt.reset();
    }
    if (video == 0)
      return;
    Parts next = parts;
    if (m_rateAt && now - *m_rateAt < RATE_S && now >= *m_rateAt && next.mbits && m_parts.mbits)
      next.mbits = m_parts.mbits;
    if (next == m_parts)
      return;
    if (next.mbits != m_parts.mbits)
      m_rateAt = now;
    m_parts = next;
    m_text.clear();
    const auto add = [this](const std::string& word)
    {
      if (!word.empty())
        m_text += (m_text.empty() ? "" : "  ·  ") + word;
    };
    add(next.picture);
    add(next.sound);
    if (next.mbits)
      add(std::to_string(static_cast<int>(*next.mbits + 0.5)) + " Mb/s");
    add(next.lost);
  }

  //! \return the place of the line changed
  bool Inset(const Bars& bars)
  {
    // (never more than a third of the screen: what says more than that is no bar)
    const auto wider = [](float& have, float seen)
    {
      seen = std::clamp(seen, 0.0f, 1.0f / 3.0f);
      if (seen <= have + 0.0005f)
        return false;
      have = seen;
      return true;
    };
    bool moved = wider(m_bars.left, bars.left);
    moved = wider(m_bars.top, bars.top) || moved;
    moved = wider(m_bars.right, bars.right) || moved;
    moved = wider(m_bars.bottom, bars.bottom) || moved;
    return moved;
  }

  //! the picture under the line was drawn simpler than without it \return for the first time
  bool GiveWay()
  {
    if (m_gaveWay || m_video == 0)
      return false;
    m_gaveWay = true;
    return true;
  }
  bool GaveWay() const { return m_gaveWay; }

  const std::string& Text() const { return m_text; }
  bool Shows() const { return m_video != 0 && !m_gaveWay && !m_text.empty(); }

  //! where the corner of the line goes on a screen of this size, margin away from the picture's
  std::array<float, 2> Place(
      Corner corner, float width, float height, float line, float margin) const
  {
    return {IsRight(corner) ? width * (1.0f - m_bars.right) - margin : width * m_bars.left + margin,
            IsBottom(corner) ? height * (1.0f - m_bars.bottom) - margin - line
                             : height * m_bars.top + margin};
  }

private:
  unsigned int m_video = 0;
  Parts m_parts;
  std::string m_text;
  Bars m_bars;
  std::optional<double> m_rateAt;
  bool m_gaveWay = false;
};

} // namespace KODI::UTILS::MINI_INFO
