/*
 *  Copyright (C) 2026 Hades
 *  This file is part of LibreELEC Hades. It is not in Kodi as Team Kodi publishes it.
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include <algorithm>
#include <cstdint>
#include <optional>

namespace KODI
{
namespace WINDOWING
{
namespace GBM
{

/*!
 * \brief Frames of native output (Dolby Vision, HDR over the tunnel) that the driver refuses, one
 * after another
 *
 * Native output ends when 24 different pictures in a row could not be shown over two seconds
 * (CWinSystemGbmGLESContext::DVBridgeFrameShown()). A picture counts once there, so that a pause
 * on one that could not be drawn ends nothing. But where the driver refuses the commits the player
 * may not get past the first picture: it is the same one that is drawn and refused in each pass,
 * the display keeps the frame before it, or shows nothing, and native output never ended (a Radeon
 * RX 570 whose tunnel did not read back exact, issue #79). So the refusals of the driver are
 * counted by the time they last, whatever the picture is.
 *
 * Only commits count: a pause that draws nothing new makes none, and a refusal long after the one
 * before it adds MAX_STEP_MS at most, so that two refusals a minute apart are not a minute of them.
 * A frame that is shown starts again.
 *
 * This class only decides.
 */
class CDVRefusedRun
{
public:
  //! \return true when the driver has refused every frame for GIVE_UP_MS: native output ends
  bool Refused(int64_t nowMs)
  {
    if (m_lastMs)
      m_timeMs += std::clamp<int64_t>(nowMs - *m_lastMs, 0, MAX_STEP_MS);
    m_lastMs = nowMs;
    return m_timeMs >= GIVE_UP_MS;
  }
  //! A frame was shown, or native output ended
  void Reset()
  {
    m_lastMs.reset();
    m_timeMs = 0;
  }
  //! The driver has refused a frame since the last one that was shown
  bool Any() const { return m_lastMs.has_value(); }

  static constexpr int64_t GIVE_UP_MS = 2000;
  static constexpr int64_t MAX_STEP_MS = 100;

private:
  std::optional<int64_t> m_lastMs;
  int64_t m_timeMs{0};
};

/*!
 * \brief When HDR over the tunnel is tried again after a failure
 *
 * A failure of it is taken to be one of this display and card: it is not tried again until the
 * display changes, as each try may cost two seconds of a still picture. But what the driver
 * refused may come from how the output was set up: amdgpu keeps a mode that the tunnel takes over
 * as it is, and where the read back of such an output is not exact it sets the next one up whole.
 * So after a refusal of the driver it is tried once more, with the next video; a second failure is
 * the last word until the display changes.
 */
class CHdr10TunnelRetry
{
public:
  //! It failed. \return true when the next video tries it again
  bool Failed(bool refusedByDriver)
  {
    m_next = refusedByDriver && !m_tried;
    return m_next;
  }
  //! Another video opened. \return true when it is tried again with it
  bool VideoOpened()
  {
    if (!m_next)
      return false;
    m_next = false;
    m_tried = true;
    return true;
  }
  //! The display changed: what failed before says nothing of it
  void Forget() { *this = {}; }

private:
  bool m_next{false};
  bool m_tried{false};
};

} // namespace GBM
} // namespace WINDOWING
} // namespace KODI
