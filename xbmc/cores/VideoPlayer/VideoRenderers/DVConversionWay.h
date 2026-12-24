/*
 *  Copyright (C) 2026 Hades
 *  This file is part of LibreELEC Hades. It is not in Kodi as Team Kodi publishes it.
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include <cmath>
#include <cstdint>

/*!
 * Hades: how a picture that the bridge makes for the window (Dolby Vision made HDR10 or SDR, HDR10 mapped to the
 * display) gets there: drawn at once into it, or drawn into a texture that is then put into it. Drawn at once it is
 * written once instead of twice, and nothing of it is left: it cannot be shown again without drawing it again, nor
 * stand in for a picture after it that could not be made. So the texture is used
 * - for a picture shown for more than one refresh (24 pictures a second at 60 Hz, a pause), and for the pictures that
 *   follow one, until enough of them were shown once each: a video of repeats always goes through the texture, drawn
 *   once a picture as before;
 * - for the first picture of a video, whose shaders are then made for both ways while nothing moves yet;
 * - while a picture that will be refused is waiting: the one before it has to be there.
 */
namespace DVBRIDGE
{
/*!
 * \brief Whether the picture drawn at once has the very bytes of one drawn into a texture of values and copied: where
 *        each of its pixels is a pixel of the source, or half of one. The rows of the window go up and those of a
 *        texture down, and at any other size the place that a pixel is read from comes out of the interpolation of the
 *        GPU a last bit apart (a code of 1023 in one pixel of a thousand).
 */
inline bool DrawnAtOnceExact(
    float srcX0, float srcY0, float srcX1, float srcY1, int dstWidth, int dstHeight)
{
  const auto whole = [](float v) { return v == std::floor(v); };
  const auto times = [](float size, int shown)
  { return size > 0.0f && (static_cast<float>(shown) == size || static_cast<float>(shown) == 2.0f * size); };
  return whole(srcX0) && whole(srcY0) && times(srcX1 - srcX0, dstWidth) && times(srcY1 - srcY0, dstHeight);
}

//! Whether a picture that will be refused comes after the one of that serial (both count up, past 0): 0 none
inline bool RefusedAhead(unsigned int refused, unsigned int serial)
{
  return refused != 0 && serial != 0 && static_cast<int>(refused - serial) > 0;
}

class CConversionWay
{
public:
  //! Pictures shown once each before one is drawn at once again after a repeat: more than a second of film with none
  static constexpr int SETTLED = 30;
  //! Pictures drawn at once after which the textures are not needed: some ten seconds
  static constexpr int RELEASE = 240;
  //! Failures in a row after which it is not tried again
  static constexpr int FAILURES = 3;

  //! A picture that was not drawn before. \param exact DrawnAtOnceExact() \param refusedAhead a picture that the
  //! metadata of the stream refuse is waiting \return whether to draw it at once
  bool New(bool exact, bool refusedAhead)
  {
    const bool settled = m_keep == 0;
    if (m_keep > 0)
      --m_keep;
    const bool direct = settled && exact && !refusedAhead && Usable();
    m_direct = direct ? m_direct + 1 : 0;
    return direct;
  }
  //! The picture of now is shown for another refresh
  void Repeated()
  {
    m_keep = SETTLED;
    m_direct = 0;
  }
  //! Another video, or the window is another one
  void Restart()
  {
    m_keep = 1;
    m_direct = 0;
  }
  //! A picture could not be made in the form of the window (at once or into a texture)
  void Failed()
  {
    if (m_failures < FAILURES)
      ++m_failures;
    m_direct = 0;
  }
  void Made()
  {
    if (Usable())
      m_failures = 0;
  }
  bool Usable() const { return m_failures < FAILURES; }
  //! Once: enough pictures were drawn at once for the textures to go
  bool Release() const { return m_direct == RELEASE; }

private:
  int m_keep = 1;
  int m_direct = 0;
  int m_failures = 0;
};

/*!
 * \brief When native Dolby Vision lets go of the pictures that only its frames with a menu or subtitles over them use
 *
 * Each is 127 MB. The one that such a frame is drawn into is made when the video starts, so that the first menu opens
 * without a jolt: made in the frame that needs it, the system would first clear that memory, which takes about as long
 * as a refresh where the graphics share the memory of the computer. So it is let go only where that memory is running
 * out, and what is left is worth more than an even start of a menu. The copy that a pause with a menu open leaves goes
 * in any case: the next one is made in a pause, where nothing moves.
 */
class CMenuPictures
{
public:
  //! Pictures in a row with nothing over them, some ten seconds, after which they are looked at, and each time after it
  static constexpr int IDLE = 240;
  //! The memory left in the computer under which it is running out: what Kodi's own caches of a 4K video may still take
  static constexpr uint64_t SCARCE = 512ull << 20;

  //! A frame with something over the picture
  void Used() { m_idle = 0; }
  //! A picture with nothing over it. \return whether to let go now
  bool Idle()
  {
    if (++m_idle < IDLE)
      return false;
    m_idle = 0;
    return true;
  }
  static bool Scarce(uint64_t available) { return available > 0 && available < SCARCE; }

private:
  int m_idle = 0;
};
} // namespace DVBRIDGE

