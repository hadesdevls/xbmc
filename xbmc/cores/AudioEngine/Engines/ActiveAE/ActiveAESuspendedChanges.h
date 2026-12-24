/*
 *  Copyright (C) 2026 Hades
 *  This file is part of LibreELEC Hades. It is not in Kodi as Team Kodi publishes it.
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include <chrono>
#include <optional>

namespace ActiveAE::INTERNAL
{

/*!
 * \brief Hades: the device change events that came while the sink was suspended for a lost
 *        display (AE_TOP_CONFIGURED_SUSPEND, between DISPLAYLOST and DISPLAYRESET), and whether the
 *        outputs are listed again when the display is back
 *
 * A change of display mode takes the audio of an HDMI output away and brings it back: the driver
 * clears the ELD of the output and sets it again, and ALSA tells both (CALSAHControlMonitor). Hades
 * listed the outputs again at DISPLAYRESET after any such event (since 1.0 RC3: a listing read
 * while the audio data were away had stayed, and the TV of 2026-10-21 got 5.1 PCM for a film). On
 * the owner's RTX 4080 SUPER every video started that way: the ELD went away and came back with
 * the same bytes, and the listing of every output of the PC took 530 to 550 ms, in which the audio
 * stream could not be made. The video started without it, and its sound came 450 to 500 ms behind
 * and was put back with that much left out: the first half second of every film was silent.
 *
 * Now an ELD event carries whether every ELD that the last listing read is back as it read it, by
 * its bytes (CALSAHControlMonitor, as each event comes); the last one of them stands for all of
 * them. The outputs are listed again when the display is back where any other device change came
 * (the devices of a card, of a driver, the default device: their list itself may have changed), or
 * where the last ELD event says that an ELD is not as listed (another display, other audio data,
 * one still away: the event that brings it back comes later and is acted on as any other). Where
 * the ELDs are all as they were listed, the listing would read the same: it is not made, and the
 * sink is opened again on what was listed (the output the user chose, kept lit as it was: the
 * listing that decided it is the one that stands).
 *
 * Pure: a test builds it on the host (TestActiveAESuspendedChanges.cpp).
 */
class CSuspendedChanges
{
public:
  //! a device change event that is not of an ELD (or of an ELD without what its bytes are)
  void Device() { m_device = true; }

  //! an ELD event; asListed: every ELD read by the last listing is now as it was read
  void Eld(bool asListed)
  {
    m_eld = true;
    m_eldAsListed = asListed;
  }

  //! the outputs are listed again when the display is back
  bool ListAgain() const { return m_device || (m_eld && !m_eldAsListed); }

  //! only ELD events came, and they left every ELD as it was listed: the listing is not made
  bool EldsBackAsListed() const { return !m_device && m_eld && m_eldAsListed; }

  bool Any() const { return m_device || m_eld; }

  //! the display is back: what came while it was away has been acted on
  void Reset()
  {
    m_device = false;
    m_eld = false;
    m_eldAsListed = false;
  }

private:
  bool m_device = false;
  bool m_eld = false;
  bool m_eldAsListed = false;
};

/*!
 * \brief Hades (3.0.1): the ELD of an output that goes away while the display was not said to be
 *        lost, and comes back as it was
 *
 * Not every change of the signal is a change of mode for Kodi. i915 and xe send the first HDR
 * metadata, and the last, with a mode set of their own (intel_display.c: the infoframes that are on
 * are compared, and a difference is no fast one), which takes the audio of the HDMI output away and
 * brings it back as any other. Nobody had told the engine of a lost display: each of the two events
 * closed the output, listed every output again (about half a second) and opened it again, the first
 * of them on a listing read without the ELD. The sound of a video that began in HDR at the rate that
 * was there already was cut twice.
 *
 * An ELD gone is now waited for, with the output as it is, for WAIT at most. Back as it was listed,
 * the output is opened again on that listing, once: the driver forgot which speaker is which and the
 * packets of audio in bitstream with the rest. Not back, the outputs are listed again, as before. Any
 * other change, and an ELD with other bytes, is acted on when it comes.
 */
class CEldAway
{
public:
  using Clock = std::chrono::steady_clock;
  //! (a change of the signal brings it back in 0.1 to 0.6 s; a display that is off, never)
  static constexpr std::chrono::milliseconds WAIT{1500};

  enum class Event
  {
    AWAY, //!< an ELD that the last listing read has no bytes now
    AS_LISTED, //!< every ELD is as the last listing read it
    OTHER, //!< anything else
    OVER, //!< the wake-up of a wait
  };
  enum class Then
  {
    WAIT_FROM_NOW, //!< a wake-up is set for WAIT from now
    WAIT_ON, //!< the wake-up that is set covers it
    OPEN_AGAIN, //!< the output is opened again on what was listed
    LIST_AGAIN, //!< the outputs are listed again
    NOTHING, //!< a wake-up whose wait ended before
  };

  Then Take(Event event, Clock::time_point now)
  {
    switch (event)
    {
      case Event::AWAY:
        if (!m_since)
        {
          m_since = now;
          return Then::WAIT_FROM_NOW;
        }
        if (now - *m_since < WAIT)
          return Then::WAIT_ON;
        break;
      case Event::AS_LISTED:
        m_since.reset();
        return Then::OPEN_AGAIN;
      case Event::OVER:
        if (!m_since)
          return Then::NOTHING;
        break;
      case Event::OTHER:
        break;
    }
    m_since.reset();
    return Then::LIST_AGAIN;
  }

  bool Waiting() const { return m_since.has_value(); }
  //! Somebody else sees to it from now on
  void End() { m_since.reset(); }

private:
  std::optional<Clock::time_point> m_since;
};

} // namespace ActiveAE::INTERNAL
