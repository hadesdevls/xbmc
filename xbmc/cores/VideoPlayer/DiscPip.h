/*
 *  Copyright (C) 2026 Hades
 *  This file is part of LibreELEC Hades. It is not in Kodi as Team Kodi publishes it.
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "DVDInputStreams/BlurayPip.h"
#include "DiscPipClock.h"
#include "DiscPipFile.h"
#include "DiscPipSound.h"

#include <cstdint>
#include <deque>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <vector>

struct DemuxPacket;
class CDemuxStream;
class CDiscPipText;
class CDiscPipWindow;
class CDVDClock;
class CDVDOverlayContainer;
class CDVDStreamInfo;
class IDVDStreamPlayerAudio;

namespace KODI::VIDEOPLAYER::PTS_OFFSET
{
class CTitleShift;
}

/*!
 * \brief Hades: the picture-in-picture commentary of a Blu-ray: a window over the film
 *        (CDiscPipWindow), a sound with that of the film (CDiscPipSound) and subtitles in the place
 *        of the film's (CDiscPipText).
 *
 * It is made while the option is on (disc.secondaryvideo), when a playlist has such a commentary,
 * and each part of it is there while the disc has it on. The packets that it takes have the times
 * of the player's clock, whoever has read them: those of a stream that is in the clip of the film
 * come from the film's demuxer, with the film's; those of one that is in a file of its own from
 * CDiscPipFile, which this has while such a one is on. That one goes with the film, or has a clock
 * of its own (COwnClock).
 *
 * All of it is called on the player's thread.
 */
class CDiscPip
{
public:
  /*!
   * \param titleShift the time of the title less that of the player, by the time of the player
   * \param disc its files are read until this one is gone
   */
  CDiscPip(CDVDClock& clock,
           CDVDOverlayContainer& overlays,
           IDVDStreamPlayerAudio& audio,
           const KODI::VIDEOPLAYER::PTS_OFFSET::CTitleShift& titleShift,
           KODI::DISCPIP::Disc disc);
  ~CDiscPip();

  //! How the film is
  struct Film
  {
    double read; //!< the time of the last picture that was read; DVD_NOPTS_VALUE: none yet
    bool inSync; //!< it plays: it does not wait for what is to be read
    bool ownSubtitles; //!< the user has subtitles that are not of the disc: those are shown
    const CDVDStreamInfo& video;
  };

  //! The playlist that plays and what the disc chose
  void Choose(const KODI::BLURAYPIP::State& state);

  //! Whether a stream of the film's clip, by its PID, is of a commentary
  bool Takes(int pid) const;

  /*!
   * \brief A packet of such a stream, which is taken, chosen or not: one that is chosen later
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
  //! Now and then: what is in files of its own, what is to be said to the user, and whether the
  //! machine copes
  void Look(const Film& film);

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
  bool IsChosen(const Kept& kept, StreamType type, int& lastPid) const;
  void GiveWindow(const Kept& kept);
  void GiveSound(const Kept& kept);
  void GiveText(const Kept& kept);
  //! \param other it is another one that is chosen
  void UpdateText(bool other);
  //! Tells where they are in the place of the film's
  void PlaceText();
  void EndSound();
  bool SetWindowSpeed();
  void Tell(bool shown, bool heard);

  // ---- what is in files of its own

  struct File
  {
    KODI::BLURAYPIP::Clock clock;
    std::vector<KODI::BLURAYPIP::Segment> segments;
    bool repeat;
    std::vector<CDiscPipFile::Stream> streams;
    std::unique_ptr<CDiscPipFile> reader;
    bool begun{false};

    bool Same(const File& other) const
    {
      return clock == other.clock && segments == other.segments && streams == other.streams;
    }
    bool Has(StreamType type) const;
  };
  //! Those of a play item, of one of the two clocks, that are to be read now
  std::vector<File> FilesOf(size_t item, KODI::BLURAYPIP::Clock clock) const;
  //! \return whether they are not the ones that were there
  bool Change(std::vector<File> files, KODI::BLURAYPIP::Clock clock);
  void FollowFilm(const Film& film);
  void FollowOwn(const Film& film);
  bool HasFiles(KODI::BLURAYPIP::Clock clock) const;
  //! Whether a part of the commentary has a clock of its own
  bool IsOwn(StreamType type) const;
  //! Whether there is one with a clock of its own that is not over
  bool OwnPlays() const;
  //! What those with a clock of their own were given is void: they are read again from where it is.
  //! \param held the picture on the screen stays until then
  void OwnAgain(bool held);
  void Give(File& file, double until, const Film& film);
  //! The time of the player for one of the title
  double PlayerTime(double title, double read) const;
  //! Now and then, to the disc: where the one with a clock of its own is
  void TellTime();

  CDVDClock& m_clock;
  CDVDOverlayContainer& m_overlays;
  IDVDStreamPlayerAudio& m_audio;
  KODI::BLURAYPIP::State m_state;
  std::unique_ptr<CDiscPipWindow> m_window;
  std::shared_ptr<CDiscPipSound> m_sound;
  std::unique_ptr<CDiscPipText> m_text;
  std::set<int> m_textPids; //!< of the subtitles that come with the film
  std::shared_ptr<const CDVDStreamInfo> m_film;
  bool m_ownSubtitles{false}; //!< Film::ownSubtitles
  std::map<int, Known> m_known; //!< by PID
  std::deque<Kept> m_kept; //!< as they were read, from a moment before now
  int m_videoPid{-1}; //!< of the last packet that the window was given
  int m_audioPid{-1};
  int m_textPid{-1};
  std::optional<bool> m_textOwn; //!< OwnPlays() when PlaceText() told where they are; none: not yet
  int m_speed;
  bool m_normal{true}; //!< that speed is one at which the film is heard, or a pause
  bool m_fell{false}; //!< the machine did not cope: no window until it is turned on again
  bool m_noticed{false}; //!< that the commentary is not heard was said

  const KODI::VIDEOPLAYER::PTS_OFFSET::CTitleShift& m_titleShift;
  const KODI::DISCPIP::Disc m_disc;
  std::vector<File> m_files;
  bool m_anyFile{false}; //!< the playlist has a stream in a file of its own
  size_t m_item{0}; //!< the play item that is read
  //! For which play item m_files has those of each clock; none: to be looked at again
  std::optional<size_t> m_filesOfFilm;
  std::optional<size_t> m_filesOfOwn;
  bool m_filmAgain{false}; //!< those that go with the film are to be read from where it is ...
  bool m_filmElsewhere{true}; //!< ... which is where it is read, and not where the clock still is
  double m_title{0.0}; //!< the time of the title that was read last
  KODI::DISCPIP::COwnClock m_own;
  bool m_ownAgain{false}; //!< those with a clock of their own are to be read from where it is
  std::optional<double> m_timeTold; //!< to the disc
  double m_now{0.0}; //!< the player's clock at the last Look()
  bool m_failedTold{false};
};
