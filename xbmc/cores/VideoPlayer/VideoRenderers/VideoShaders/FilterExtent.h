/*
 *  Copyright (C) 2026 Hades
 *  This file is part of LibreELEC Hades.
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include <algorithm>
#include <cmath>

namespace Shaders::GLES
{
// The first pass draws into one corner of a texture sized for the whole video.
// CaptureVideoOwnSize reads round(extent) samples, even when the edge lands
// on the center of that last sample. The scaler needs the same samples.
class CFilterExtent
{
public:
  explicit CFilterExtent(float extent) : m_extent(extent)
  {
    // A GLES rasterizer can round a vertex to 1/16 pixel. When rounding
    // up near the center, move the edge past it by a safe margin. Leave
    // all other vertices alone, including an already empty span.
    const float count = Samples(extent);
    constexpr float margin = 1.0f / 8.0f;
    m_span = extent > 0.0f && (extent < 1.0f || count - extent > 0.5f - margin) ? count : extent;
  }

  float Span() const { return m_span; }

  float End(float start, float end) const
  {
    // Preserve the step on each plane, including subsampled chroma.
    // A crop narrower than one pixel gets one sample of its own center.
    if (m_span == m_extent || m_extent < 1.0f)
      return end;

    return start + (end - start) * (m_span / m_extent);
  }

  // Distance from the texture edge to the center of the last written
  // sample. GL_CLAMP_TO_EDGE already does this for a full texture.
  static float Padding(float extent, int capacity, float step)
  {
    const float count = Samples(extent);
    return count < capacity ? (capacity - count + 0.5f) * step : 0.0f;
  }

private:
  static float Samples(float extent) { return std::max(1.0f, std::round(extent)); }
  float m_extent;
  float m_span;
};
} // namespace Shaders::GLES
