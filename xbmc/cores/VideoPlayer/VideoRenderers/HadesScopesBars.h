/*
 *  Copyright (C) 2026 Hades
 *  This file is part of LibreELEC Hades. It is not in Kodi as Team Kodi publishes it.
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "HadesScopes.h"
#include "SubtitleBars.h"

namespace HADES_SCOPES
{
//! The rows of the picture where it takes [first, end) of what is shown (0 to 1): those with their center there
inline bool ClipShown(Params& p, double first, double end)
{
  const auto row = [&](double at) { return static_cast<int>(std::ceil(at * p.height - 0.5)); };
  const int a = std::max(row(first), 0);
  const int b = std::min(row(end), p.height);
  if (b <= a)
    return false;
  p.clipFirst = a;
  p.clipEnd = b;
  return true;
}

// The frame already excludes bars outside the destination. Map the bars inside the source through
// the part actually shown, including a crop or zoom. The grid of the waveform stays in the original frame.
// Everything else is counted in the active picture alone, with sample centers in [first, end).
inline void ClipPicture(Params& p,
                        float& first,
                        float& end,
                        const KODI::SUBTITLES::BARS::Rect& source,
                        const KODI::SUBTITLES::BARS::Rect& dest,
                        const KODI::SUBTITLES::BARS::Bar& top,
                        const KODI::SUBTITLES::BARS::Bar& bottom)
{
  namespace BARS = KODI::SUBTITLES::BARS;
  if ((top.rows <= 0 && bottom.rows <= 0) || !(end > first) || !(source.Height() > 0) ||
      !(dest.Height() > 0) || (top.rows > 0 && top.rows >= top.height) ||
      (bottom.rows > 0 && bottom.rows >= bottom.height) ||
      (top.rows > 0 && bottom.rows > 0 && top.height != bottom.height))
    return;

  const BARS::Rect visible{0, first, 0, end};
  const float y0 = top.rows > 0 ? BARS::PictureTop(source, dest, visible, top) : first;
  const float y1 = bottom.rows > 0 ? BARS::PictureBottom(source, dest, visible, bottom) : end;
  if (!(y1 > y0) || !std::isfinite(y0) || !std::isfinite(y1))
    return;
  const auto at = [&](float y)
  {
    const double span = static_cast<double>(end) - static_cast<double>(first);
    return (static_cast<double>(y) - static_cast<double>(first)) / span;
  };
  if (!ClipShown(p, at(y0), at(y1)))
    return;
  first = y0;
  end = y1;
}
} // namespace HADES_SCOPES
