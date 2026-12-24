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

namespace ActiveAE
{
/*!
 * \brief Hades: whether what an output still holds may be part of a sound, or is only the silence
 *        that the sink writes itself (CActiveAESink::CloseSink())
 *
 * CloseSink() plays out what the output holds before it closes it (IAESink::Drain()), so that the
 * end of a sound is heard. Often it holds nothing but the silence that the sink writes while
 * nothing plays (m_sampleOfSilence: silence, or its pause bursts for passthrough): at the start of
 * a video the output is opened for the video's format and fed that silence until the first frame
 * of the video is shown, and the change of the display mode that goes out with that frame closes
 * it (CActiveAE, DISPLAYLOST, for an HDMI output); a change of format closes the output that was
 * open (OpenSink()). Playing that silence out took as long as the device holds, 200 ms for
 * passthrough at 192 kHz, and the thread that closes the output waits for it: at the change of
 * mode, the thread of the interface, which tells the audio engine of it and waits for its answer,
 * with the picture held (issue #3: the passes of the interface of 380 to 790 ms at the start of a
 * video spent 200 to 290 ms of that between the notice of the change of mode and the video
 * player's).
 *
 * A sound that the sink writes has been heard once the delay that the device gave just after that
 * write has passed (AEDelayStatus::delay, what it holds ahead of the next frame), and one more
 * period is allowed for a device that tells it late. From then on the output holds only silence,
 * which is let go of at once: the same silence, cut short by the closing, which was coming anyway.
 * A sound is played out as before.
 */
class CSinkSound
{
public:
  using Clock = std::chrono::steady_clock;

  //! The sink wrote a sound (anything but its own silence) at now; the device then held delay
  //! seconds ahead of the next frame, and takes periods of period seconds
  void Wrote(Clock::time_point now, double delay, double period)
  {
    const double ahead = std::max(delay, 0.0) + std::max(period, 0.0);
    const Clock::time_point heard =
        now + std::chrono::duration_cast<Clock::duration>(std::chrono::duration<double>(ahead));
    if (!m_wrote || heard > m_heardBy)
      m_heardBy = heard;
    m_wrote = true;
  }

  //! What the output holds at now may be part of a sound: it is played out before it is closed
  bool Holds(Clock::time_point now) const { return m_wrote && now < m_heardBy; }

  //! The output was closed, or opened anew: it holds nothing
  void Closed()
  {
    m_wrote = false;
    m_heardBy = {};
  }

private:
  bool m_wrote = false;
  Clock::time_point m_heardBy{};
};
} // namespace ActiveAE
