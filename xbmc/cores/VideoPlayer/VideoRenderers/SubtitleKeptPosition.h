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
#include <optional>
#include <utility>

/*!
 * \brief Hades: "Keep subtitles where you move them" (subtitles.hadeskeepposition, off by default)
 *
 * Kodi forgets where the user moved subtitles (the actions subtitleshiftup and subtitleshiftdown) whenever it works
 * out their position again: at each video, at each seek (a flush of OVERLAY::CRenderer), and at another display mode
 * or another view of the video. Its own way to keep a position, Manual with "save", keeps the calibration line of one
 * display mode. With the option on, a move of the user is kept as an offset from the position that Kodi gives
 * subtitles (OVERLAY::CRenderer::ResetSubtitlePosition()), in parts of the height that position is measured on (the
 * calibration of the mode for Manual, the frame otherwise): the same move in every video and every display mode, while
 * the vertical margin and the calibration still place subtitles as in Kodi, and the moves still move only the lines at
 * the bottom, as Kodi's do. Off, the position is Kodi's and nothing is kept or saved.
 */
namespace KODI::SUBTITLES::KEPT_POSITION
{
//! a kept offset is in this many parts of the height (a fraction of a pixel up to 10000 lines)
constexpr int PARTS = 10000;

//! the offset to keep for subtitles moved to `position` where Kodi puts them at `kodi`, on a height of `height`: at
//! most the whole height either way, nothing on a height of nothing
inline int Offset(int position, int kodi, int height)
{
  if (height <= 0)
    return 0;
  const long parts = std::lround(static_cast<double>(position - kodi) * PARTS / height);
  return static_cast<int>(std::clamp<long>(parts, -PARTS, PARTS));
}

//! where subtitles go with a kept offset, on a height of `height`, kept between `top` and `bottom` (the limits of the
//! actions that move them, CPlayerController)
inline int Position(int kodi, int offset, int height, int top, int bottom)
{
  const long moved = kodi + std::lround(static_cast<double>(offset) * height / PARTS);
  return static_cast<int>(std::clamp<long>(moved, top, std::max(top, bottom)));
}

/*!
 * \brief What a renderer of subtitles keeps to keep a move: Kodi's position as it last worked it out, and its height
 */
class CKeeper
{
public:
  /*!
   * \brief Kodi's position, worked out again (ResetSubtitlePosition())
   * \param kodi where Kodi puts subtitles
   * \param height the height that position is measured on
   * \param keep the option is on, in an alignment whose subtitles the user moves (Manual, Bottom of screen)
   * \param kept the offset kept (subtitles.hadeskeptposition)
   * \param top, bottom the limits of the actions that move subtitles
   * \return where subtitles go: Kodi's position, moved by the offset kept where `keep`
   */
  int Reset(int kodi, int height, bool keep, int kept, int top, int bottom)
  {
    m_kodi = kodi;
    m_height = height;
    return keep ? Position(kodi, kept, height, top, bottom) : kodi;
  }

  /*!
   * \brief Subtitles were given a position: by a move of the user or, while resetting, by the player giving back what
   *        Reset() returned (that is not a move, and keeping it again would round the offset kept a little each time)
   * \param saveManual the user saved it in Manual: the calibration line of the display mode takes it, as in Kodi, so
   *        that Kodi's position is then this one, and nothing is kept on top of it
   * \param keep as for Reset()
   * \return the offset to keep, for a move of the user where `keep` and Kodi's position is known
   */
  std::optional<int> Moved(int position, bool saveManual, bool keep)
  {
    if (m_resetting)
      return std::nullopt;
    if (saveManual)
      m_kodi = position;
    if (!keep || m_height <= 0)
      return std::nullopt;
    m_save = true;
    return Offset(position, m_kodi, m_height);
  }

  //! while the position that Reset() returned goes to the player, which gives it back (Moved())
  void SetResetting(bool resetting) { m_resetting = resetting; }

  //! a flush (a seek, the end of a video): until Kodi's position is worked out again, in what may be another display
  //! mode, a move is not kept (what is to be saved stays)
  void Clear() { m_height = 0; }

  //! whether an offset kept is to be saved with the settings, once
  bool TakeSave() { return std::exchange(m_save, false); }

private:
  int m_kodi{0};
  int m_height{0};
  bool m_resetting{false};
  bool m_save{false};
};
} // namespace KODI::SUBTITLES::KEPT_POSITION
