/*
 *  Copyright (C) 2005-2018 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "cores/AudioEngine/Interfaces/AE.h"
#include "cores/AudioEngine/Interfaces/AEStream.h"
#include "cores/AudioEngine/Utils/AEChannelInfo.h"
#include "threads/CriticalSection.h"

#include <atomic>
#include <mutex>
#include <optional>

#include "PlatformDefs.h"

extern "C" {
#include <libavcodec/avcodec.h>
}

typedef struct stDVDAudioFrame DVDAudioFrame;

class CDVDClock;

class CAudioSinkAE : IAEClockCallback
{
public:
  explicit CAudioSinkAE(CDVDClock *clock);
  ~CAudioSinkAE() override;

  void SetVolume(float fVolume);
  void SetDynamicRangeCompression(long drc);
  void Pause();
  void Resume();
  bool Create(const DVDAudioFrame &audioframe, AVCodecID codec, bool needresampler);
  bool IsValidFormat(const DVDAudioFrame &audioframe);
  void Destroy(bool finish);
  unsigned int AddPackets(const DVDAudioFrame &audioframe);
  double GetPlayingPts();
  double GetCacheTime();
  double GetCacheTotal(); // returns total time a stream can buffer
  double GetMaxDelay(); // returns total time of audio in AE for the stream
  double GetDelay(); // returns the time it takes to play a packet if we add one at this time
  //! Hades: GetDelay() as the player is told that the stream is ready to start (SYNC_WAITSYNC)
  double GetDelayToStart();
  //! Hades: that delay as it is now, for the thread of the player that starts the clock from it; the
  //! output puts nothing more before the sound (IAEStream::GetStartDelay()). nullopt without a stream
  //! that waits for its start, and while the audio thread uses it: nothing waits here
  std::optional<double> GetStartDelay();
  double GetSyncError();
  void SetSyncErrorCorrection(double correction);

  /*!
   * \brief Returns the resample ratio, or 0.0 if unknown/invalid
   */
  double GetResampleRatio();

  void SetResampleMode(int mode);
  void Flush();
  void Drain();
  void AbortAddPackets();
  //! Hades: the stream is being closed: AddPackets() takes nothing more until Create(), and one
  //! that waits for room ends now (AbortAddPackets() is undone by the next packet)
  void AbortForClose();

  double GetClock() override;
  double GetClockSpeed() override;

  CAEStreamInfo::DataType GetPassthroughStreamType(AVCodecID codecId, int samplerate, int profile);

protected:
  IAE::StreamPtr m_pAudioStream;
  double m_playingPts;
  double m_timeOfPts;
  double m_syncError;
  unsigned int m_syncErrorTime;
  //! Hades: m_syncError in its own unit for TrueHD passed through too, as the clock is told it
  //! (TellSyncError())
  double m_heardError = 0.0;
  void TellSyncError(bool known);
  double m_resampleRatio = 0.0; // invalid
  CCriticalSection m_critSection;

  AEDataFormat m_dataFormat;
  unsigned int m_sampleRate;
  CAEStreamInfo::PcmSource m_pcmSource{CAEStreamInfo::PcmSource::OTHER};
  int m_iBitsPerSample;
  bool m_bPassthrough;
  CAEChannelInfo m_channelLayout;
  CAEStreamInfo::DataType m_dataType;
  //! Hades: the DTS repetition period of the stream passed through (CAEStreamInfo::m_dtsPeriod)
  unsigned int m_dtsPeriod{0};
  bool m_bPaused;
  //! Hades: what the stream had cached at GetDelayToStart(), s, until it starts
  std::optional<double> m_cachedToStart;

  std::atomic_bool m_bAbort;
  std::atomic_bool m_bClosing{false}; // (Hades: AbortForClose())
  CDVDClock *m_pClock;
};
