/*
 *  Copyright (C) 2026 Hades
 *  This file is part of LibreELEC Hades. It is not in Kodi as Team Kodi publishes it.
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include <algorithm>
#include <chrono>
#include <cmath>
#include <functional>
#include <optional>
#include <string>
#include <utility>
#include <vector>

/*!
 * \brief Hades: subtitles above the controls of the player, while a skin shows them over the foot of the picture
 *
 * A skin says where its controls begin with the variable VARIABLE, in pixels of a screen 1080 high, for as long as
 * they are shown, and with nothing where there are none. The lines of a subtitle that they would cover go up by as
 * much as it takes, together, and come back when the controls go. What is drawn higher (a sign, the upper lines of a
 * song) stays where the film needs it, and a skin without the variable changes nothing.
 */
namespace KODI::SUBTITLES::LIFT
{
constexpr const char* VARIABLE = "HadesSubtitlesAbove";

//! how long a way takes
constexpr std::chrono::milliseconds MOVE{200};
//! what stays free between the subtitle and the controls, in parts of the height of the screen
constexpr float GAP = 12.0f / 1080.0f;
//! the space between two lines of one subtitle, at most, in the same parts
constexpr float JOIN = 0.06f;

/*!
 * \brief Where the controls begin, as a part of the height of the screen
 * \param said what the variable says ("" or no number: nothing over the picture)
 * \param inset how much higher the controls are drawn (hades.osd.inset), in the same pixels
 * \return nothing where it says nothing, or a place in the upper third of the screen or beyond it
 */
inline std::optional<float> TopOf(const std::string& said, int inset)
{
  if (said.empty() || said.size() > 4 || said.find_first_not_of("0123456789") != std::string::npos)
    return std::nullopt;
  const int top = std::stoi(said) - std::clamp(inset, 0, 540);
  if (top <= 360 || top >= 1080)
    return std::nullopt;
  return static_cast<float>(top) / 1080.0f;
}

//! what goes up: all that begins at `from` or lower, by `up`
struct Move
{
  float from{0.0f};
  float up{0.0f};
  bool operator==(const Move&) const = default;
};

class CLift
{
public:
  using Clock = std::chrono::steady_clock;

  /*!
   * \brief Once for each frame that is drawn
   * \param top TopOf()
   * \return whether the subtitles are on their way: this frame is another picture than the one before
   */
  bool Follow(std::optional<float> top, Clock::time_point now)
  {
    const float to = top ? 1.0f : 0.0f;
    if (top && m_share == 0.0f)
    {
      m_begin = m_end = *top;
      m_line = 1.0f;
    }
    else if (top && *top != m_end)
    {
      m_begin = Line();
      m_end = *top;
      m_line = 0.0f;
    }
    if (m_share == to && m_line == 1.0f)
    {
      m_at.reset();
      return false;
    }
    // (the first frame of a way only starts it: how long ago the frame before was says nothing)
    const float step = m_at ? std::chrono::duration<float>(now - *m_at) / MOVE : 0.0f;
    m_at = now;
    m_share = to > m_share ? std::min(to, m_share + step) : std::max(to, m_share - step);
    m_line = std::min(1.0f, m_line + step);
    return true;
  }

  //! \brief Whether everything is at its own place
  bool Idle() const { return m_share == 0.0f; }

  /*!
   * \brief What goes up now, in whole pixels, so that the letters stay as sharp as they were
   * \param drawn the upper and the lower end of each part of the subtitles
   * \param viewTop, viewBottom those of the screen
   */
  Move Of(std::vector<std::pair<float, float>> drawn, float viewTop, float viewBottom) const
  {
    const float height = viewBottom - viewTop;
    if (Idle() || drawn.empty() || !(height > 0.0f))
      return {};
    const float line = viewTop + (Line() - GAP) * height;
    // from the lowest part up, as far as the parts are the lines of one subtitle
    std::ranges::sort(drawn, std::ranges::greater{}, &std::pair<float, float>::second);
    const float over = drawn.front().second - line;
    if (!(over > 0.0f))
      return {};
    float from = drawn.front().first;
    for (const auto& [top, bottom] : drawn)
    {
      if (bottom <= line && bottom < from - JOIN * height)
        break;
      from = std::min(from, top);
    }
    // a page of text, or a sign as high as the screen
    if (from < viewTop + height * 0.5f || from - over < viewTop)
      return {};
    const float up = std::round(over * Ease(m_share));
    return up > 0.0f ? Move{from, up} : Move{};
  }

private:
  static float Ease(float x) { return x * x * (3.0f - 2.0f * x); }
  float Line() const { return m_begin + (m_end - m_begin) * Ease(m_line); }

  float m_begin{1.0f}; //!< the controls, where they were
  float m_end{1.0f}; //!< and where they are now
  float m_line{1.0f}; //!< of the way between both
  float m_share{0.0f}; //!< of the way up: 0 at their own place, 1 above the controls
  std::optional<Clock::time_point> m_at; //!< the frame before, while on the way
};
} // namespace KODI::SUBTITLES::LIFT
