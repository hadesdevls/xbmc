/*
 *  Copyright (C) 2005-2018 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "music/tags/ReplayGain.h"
#include "threads/CriticalSection.h"
#include "utils/AudioCueCut.h"
#include "utils/RingBuffer.h"

#include <atomic>
#include <cstdint>

struct AudioStreamInfo;
struct AEAudioFormat;
class CFileItem;
class ICodec;

#define PACKET_SIZE 3840    // audio packet size - we keep 1 in reserve for gapless playback
                            // using a multiple of 1, 2, 3, 4, 5, 6 to guarantee track alignment
                            // note that 7 or higher channels won't work too well.

#define OUTPUT_SAMPLES PACKET_SIZE      // max number of output samples
#define INPUT_SAMPLES  PACKET_SIZE      // number of input samples (distributed over channels)

#define STATUS_NO_FILE  0
#define STATUS_QUEUING  1
#define STATUS_QUEUED   2
#define STATUS_PLAYING  3
#define STATUS_ENDING   4
#define STATUS_ENDED    5

// return codes from decoders
#define RET_ERROR -1
#define RET_SUCCESS 0
#define RET_SLEEP 1

class CAudioDecoder
{
public:
  CAudioDecoder();
  ~CAudioDecoder();

  /*!
   * \param readAbort Hades: the player's flag; a read of the codec that waits for its source ends
   *                  when it is true (ICodec::SetReadAbort()). It must outlive the decoder.
   */
  bool Create(const CFileItem& file,
              int64_t seekOffset,
              int streamIndex,
              const std::atomic<bool>* readAbort = nullptr);
  void Destroy();

  int ReadSamples(int numsamples);

  void PrepareCue(const CFileItem& file, int64_t position);
  void ContinueCue(const CFileItem& file, int64_t& remaining);
  bool ApplyCue(int64_t& remaining)
  {
    return !m_cue.Pending() || m_cue.Apply(m_pcmBuffer, remaining, m_status >= STATUS_ENDING);
  }

  bool CanSeek();
  int64_t Seek(int64_t time);
  int64_t TotalTime();
  void SetTotalTime(int64_t time);
  void Start() { m_canPlay = true;}; // cause a pre-buffered stream to start.
  int GetStatus() { return m_status; }
  void SetStatus(int status) { m_status = status; }

  AEAudioFormat GetFormat();
  unsigned int GetChannels();
  // Data management
  unsigned int GetDataSize();
  //! Borrow PCM until the next decoder call. Only consume what the engine accepted.
  const uint8_t* PeekData(unsigned int samples);
  bool ConsumeData(unsigned int samples);
  uint8_t* GetRawData(int &size);
  ICodec *GetCodec() const { return m_codec; }
  float GetReplayGain(float &peakVal);
  //! whether this song of the same file (a cue sheet) plays with the gain of the current one
  bool HasSameReplayGain(const CFileItem& file) const;

  int GetStreamCount() const;
  int GetStreamIndex() const;
  bool IsUsable() const;
  bool SetStream(int index);
  void GetStreamInfo(int index, AudioStreamInfo& info) const;

private:
  // pcm buffer
  CRingBuffer m_pcmBuffer;
  KODI::UTILS::AUDIO_TIME::CueCut m_cue;

  // A codec read and a wrapped read from the ring are never live at
  // the same time. PAPlayer can receive packed samples up to 64 bits.
  alignas(double) uint8_t m_pcmPacket[PACKET_SIZE * sizeof(double)]{};

  uint8_t *m_rawBuffer;
  int m_rawBufferSize;

  // status
  bool m_eof;
  int m_status;
  bool m_canPlay;

  /*! \brief Work out the startup-buffer threshold for the format now being decoded */
  void UpdateStartThreshold();

  /*! \brief Size the pcm buffer for the format now being decoded
   *
   * \return false if the codec describes an invalid format, true if buffer created
   */
  bool CreatePcmBuffer();

  // Cached startup-buffer threshold in bytes, computed from the format of the stream being
  // decoded. Avoids recomputing a 64-bit multiply/divide in the ReadSamples hot loop while
  // STATUS_QUEUING.
  uint64_t m_startThresholdBytes;

  // the codec we're using
  ICodec* m_codec;

  // the gain of the current song, which the tags of its file or its own entry give
  ReplayGain m_replayGain;

  // current stream
  int m_streamIndex = 0;

  mutable CCriticalSection m_critSection;
};
