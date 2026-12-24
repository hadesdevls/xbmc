/*
 *  Copyright (C) 2026 Hades
 *  This file is part of LibreELEC Hades. It is not in Kodi as Team Kodi publishes it.
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "DVDInputStreams/BlurayPip.h"
#include "DiscPipSound.h"

#include <deque>
#include <map>
#include <memory>
#include <vector>

struct DemuxPacket;
class CDemuxStream;
class CDiscPipWindow;
class CDVDClock;
class CDVDOverlayContainer;
class CDVDStreamInfo;
class IDVDStreamPlayerAudio;

/*!
 * \brief Hades: the picture-in-picture commentary of a Blu-ray: a window over the film
 *        (CDiscPipWindow) and a sound with that of the film (CDiscPipSound).
 *
 * It is made while the option is on (disc.secondaryvideo), when a playlist has such a commentary,
 * and each part of it is there while the disc has it on. The packets that it takes have the times
 * of the player's clock, whoever has read them: those of a stream that is in the clip of the film
 * come from the film's demuxer, with the film's.
 *
 * All of it is called on the player's thread.
 */
class CDiscPip
{
public:
  CDiscPip(CDVDClock& clock, CDVDOverlayContainer& overlays, IDVDStreamPlayerAudio& audio);
  ~CDiscPip();

  //! The playlist that plays and what the disc chose
  void Choose(const KODI::BLURAYPIP::State& state);

  /*!
   * \brief A packet of a secondary stream, which is taken, chosen or not: one that is chosen later
   *        is there at once, and not when what the player has read ahead is over
   * \param packet with the times of the player's clock
   * \param titleShift the time of the title less that of the player, for this packet
   * \param filmWidth the size of the film's picture
   */
  void Add(const CDemuxStream& stream,
           DemuxPacket* packet,
           double titleShift,
           int filmWidth,
           int filmHeight);

  //! What was read is not to be shown: a seek, another playlist
  void Flush();
  void SetSpeed(int speed, bool tempo);
  //! Now and then: what is to be said to the user, and whether the machine copes
  void Look();

private:
  struct Known
  {
    int uniqueId{-1};
    int changes{-1};
    std::shared_ptr<const CDVDStreamInfo> hints;
  };
  struct Kept
  {
    KODI::DISCPIP::Packet packet;
    double time; //!< DVD_NOPTS_VALUE: it goes on with the one before it
    int filmWidth;
    int filmHeight;
  };
  const std::shared_ptr<const CDVDStreamInfo>& HintsOf(const CDemuxStream& stream);
  bool IsChosen(const Kept& kept,
                const std::vector<KODI::BLURAYPIP::Stream> KODI::BLURAYPIP::Item::* streams,
                bool on,
                unsigned int number,
                int& lastPid) const;
  void GiveWindow(const Kept& kept);
  void GiveSound(const Kept& kept);
  void EndSound();
  bool SetWindowSpeed();
  void Tell(bool shown, bool heard);

  CDVDClock& m_clock;
  CDVDOverlayContainer& m_overlays;
  IDVDStreamPlayerAudio& m_audio;
  KODI::BLURAYPIP::State m_state;
  std::unique_ptr<CDiscPipWindow> m_window;
  std::shared_ptr<CDiscPipSound> m_sound;
  std::map<int, Known> m_known; //!< by PID
  std::deque<Kept> m_kept; //!< as they were read, from a moment before now
  int m_videoPid{-1}; //!< of the last packet that the window was given
  int m_audioPid{-1};
  int m_speed;
  bool m_normal{true}; //!< that speed is one at which the film is heard, or a pause
  bool m_fell{false}; //!< the machine did not cope: no window until it is turned on again
  bool m_noticed{false}; //!< that the commentary is not heard was said
};
