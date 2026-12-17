/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

// Hades: subtitles from a file matched to the speech of the video, as it plays. A thread of its own
// decodes the sound track a second time (whatever goes to the speakers or the receiver), finds where
// there is speech (SpeechDetector.h), and moves the lines of the subtitle file to it (SpeechAlign.h)
// once the match is sure. The lines are moved in libass, so the subtitle delay set by the user still
// adds to it; off for a video puts them back at the times of the file.

#include "SpeechAlign.h"
#include "cores/VideoPlayer/DVDStreamInfo.h"
#include "threads/CriticalSection.h"
#include "threads/Event.h"
#include "threads/Thread.h"

#include <atomic>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <vector>

class CDVDSubtitlesLibass;
struct DemuxPacket;

namespace KODI::SUBTITLES::SPEECH
{

enum class SyncState
{
  OFF, //!< off: by the setting, or for this video
  NOT_FROM_FILE, //!< the subtitles shown are not from a text file (or none are shown)
  NO_SOUND, //!< the sound track cannot be decoded here
  LISTENING, //!< not sure yet
  MATCHED, //!< the lines are where the speech is
};

struct SyncStatus
{
  SyncState state{SyncState::OFF};
  //! of a match: the shift of the lines now (ms, + later), the ratio of frame rates, the parts
  double offsetMs{0.0};
  double scale{1.0};
  int parts{0};
  //! sound heard so far (s)
  int heardSeconds{0};
};

class CSubtitleSpeechSync : private CThread
{
public:
  CSubtitleSpeechSync();
  ~CSubtitleSpeechSync() override;

  //! the audio stream that plays now (from the player's thread); a codec of none: no audio
  void SetAudio(const CDVDStreamInfo& hints);
  //! a packet of that stream as demuxed, on the player's time; copied, never waits. `titleShift`
  //! the title's time less the player's (DemuxPacket::titleShift): the lines are timed to the title
  void AddAudio(const DemuxPacket& packet, double titleShift = 0.0);
  //! the player seeks: the sound starts again elsewhere
  void Flush();
  //! the subtitles shown: of a text file (its libass track), or none/not from a file (nullptr)
  void SetSubtitles(const std::shared_ptr<CDVDSubtitlesLibass>& libass, const std::string& name);
  //! on or off for this video (the subtitle settings of the player), whatever the setting says:
  //! on listens from now, off puts the lines back; the next video is as the setting says
  void SetOnForVideo(bool on);
  //! on for this video: as chosen for it, else as the setting says
  bool IsOnForVideo() const;
  //! what is done now; `videoMs` the time of the video, for the shift of the lines there
  SyncStatus GetStatus(double videoMs) const;
  //! the player stops: everything is dropped and the thread ends
  void Stop();

  //! the status in words, from Kodi's strings (Hades' own, translated in Estuary)
  static std::string Describe(const SyncStatus& status);

private:
  void Process() override;
  void StartIfNeeded();
  void Decode(const std::vector<uint8_t>& data, double ptsMs);
  void MatchIfDue();
  void Apply(const Alignment& alignment, bool tell);
  void Restore();
  void CloseDecoder();
  bool OpenDecoder();

  struct Packet
  {
    std::vector<uint8_t> data;
    double ptsMs{0.0};
  };

  mutable CCriticalSection m_lock;
  CEvent m_wake;
  //! the thread is started from the player's thread and from the subtitle settings of the player,
  //! and stopped from the player's thread: one at a time
  CCriticalSection m_threadLock;

  // set from the player's thread, taken by the sync's thread (under m_lock)
  std::vector<Packet> m_queue;
  size_t m_queueBytes{0};
  bool m_flush{false};
  bool m_newAudio{false};
  CDVDStreamInfo m_audio;
  std::shared_ptr<CDVDSubtitlesLibass> m_libass;
  std::string m_name;
  bool m_newSubtitles{false};
  std::atomic<bool> m_listening{false};
  std::optional<bool> m_videoChoice; //!< on or off chosen for this video, over the setting
  bool m_settingOn{false};

  // the sync's thread
  struct Decoder;
  std::unique_ptr<Decoder> m_decoder;
  std::vector<int8_t> m_timeline;
  std::vector<Cue> m_cues; //!< the times of the file
  std::shared_ptr<CDVDSubtitlesLibass> m_track; //!< the libass track the cues are of
  int64_t m_heardAtLastMatch{0};
  int64_t m_heard{0};
  CSyncPolicy m_policy;
  bool m_applied{false}; //!< the lines of m_track are at the times of m_policy.Applied()
  bool m_told{false};

  // for GetStatus() and kodi.log (under m_lock)
  SyncStatus m_status;
  Alignment m_shown;
  uint64_t m_cpuStartNs{0};
};

} // namespace KODI::SUBTITLES::SPEECH
