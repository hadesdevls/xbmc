/*
 *  Copyright (C) 2010-2018 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "cores/AudioEngine/Interfaces/AE.h"
#include "cores/AudioEngine/Utils/AEAudioFormat.h"

#include <cmath>
#include <cstdint>
#include <deque>
#include <memory>
#include <optional>

extern "C" {
#include <libavutil/avutil.h>
#include <libswresample/swresample.h>
}

namespace ActiveAE
{

/**
 * the variables here follow ffmpeg naming
 */
class CSoundPacket
{
public:
  CSoundPacket(const SampleConfig& conf, int samples);
  ~CSoundPacket();
  uint8_t **data;                        // array with pointers to planes of data
  SampleConfig config;
  int bytes_per_sample;                  // bytes per sample and per channel
  int linesize;                          // see ffmpeg, required for planar formats
  int planes;                            // 1 for non planar formats, #channels for planar
  int nb_samples;                        // number of frames used
  int max_nb_samples;                    // max number of frames this packet can hold
  //! a pause of passthrough, ms (Hades: as long as it is: a frame of DTS is 10.667 ms, and a
  //! pause in whole ms put each muted frame 0.667 ms early)
  double pause_burst_ms;
};

class CActiveAEBufferPool;
struct PcmHistory;

class CSampleBuffer
{
public:
  CSampleBuffer() = default;
  ~CSampleBuffer() = default;
  // An optional second version, already in the device format. It travels
  // with the original and is returned to its pool with the last reference.
  void PairPcm(CSampleBuffer& alternative);
  void TransferPcm(CSampleBuffer& to);
  CSoundPacket& ForPcmWrite(uint64_t opening,
                            std::shared_ptr<PcmHistory>* remember = nullptr) const;
  bool HasPcmPair() const { return m_alternative != nullptr; }
  CSampleBuffer *Acquire();
  void Return();
  std::unique_ptr<CSoundPacket> pkt;
  CActiveAEBufferPool *pool = nullptr;
  //! the time of the frame at pkt_start_offset, ms (Hades: as it is, a frame of DTS is 10.667 ms
  //! and whole ms put each measure of the sync up to 0.667 ms off; and none is not 0)
  std::optional<double> timestamp;
  int pkt_start_offset = 0;
  int refCount = 0;
  bool mixTail{false}; //!< Unmixed PCM suffix at the head of a stream queue.
  double centerMixLevel;
  double surroundMixLevel; //!< Hades: of the surround channels in a downmix

private:
  CSampleBuffer* m_alternative{nullptr};
};

class CActiveAEBufferPool
{
public:
  explicit CActiveAEBufferPool(const AEAudioFormat& format);
  virtual ~CActiveAEBufferPool();
  //! Zero if the format has no usable period.
  static uint64_t BufferCount(const AEAudioFormat& format, unsigned int timeMs);
  static bool HasPeriod(const AEAudioFormat& format) { return BufferCount(format, 0) != 0; }
  // A raw pool supplies its own packet size. The device still needs a positive write size.
  static bool HasSinkPeriod(const AEAudioFormat& format)
  {
    return format.m_frames != 0 && HasPeriod(format);
  }
  virtual bool Create(unsigned int totaltime);
  virtual bool AllowsPcm(uint64_t, std::shared_ptr<PcmHistory>* = nullptr) const { return false; }
  CSampleBuffer *GetFreeBuffer();
  void ReturnBuffer(CSampleBuffer *buffer);
  AEAudioFormat m_format;
  std::deque<CSampleBuffer*> m_allSamples;
  std::deque<CSampleBuffer*> m_freeSamples;
};

class IAEResample;

class CActiveAEBufferPoolResample : public CActiveAEBufferPool
{
public:
  CActiveAEBufferPoolResample(const AEAudioFormat& inputFormat, const AEAudioFormat& outputFormat, AEQuality quality);
  ~CActiveAEBufferPoolResample() override;
  using CActiveAEBufferPool::Create;
  bool Create(
      unsigned int totaltime, bool remap, bool upmix, bool normalize = true, float sublevel = 0.0);
  bool ResampleBuffers(std::optional<double> timestamp = std::nullopt);
  void ConfigureResampler(bool normalizelevels,
                          bool stereoupmix,
                          AEQuality quality,
                          float sublevel);
  float GetDelay();
  void Flush();
  void SetDrain(bool drain);
  void SetRR(double rr);
  double GetRR() const;
  void FillBuffer();
  bool DoesNormalize() const;
  void ForceResampler(bool force);
  //! Hades: the resampler did not open (Init() failed): nothing goes through this pool, neither
  //! resampled nor as it is, until it is made anew (CActiveAE::ResamplerFailed())
  bool ResamplerFailed() const { return m_resamplerFailed; }
  AEAudioFormat m_inputFormat;
  std::deque<CSampleBuffer*> m_inputSamples;
  std::deque<CSampleBuffer*> m_outputSamples;

protected:
  void ChangeResampler();

  uint8_t* m_planes[16];
  bool m_empty = true;
  bool m_drain = false;
  std::optional<double> m_lastSamplePts;
  bool m_remap = false;
  CSampleBuffer *m_procSample = nullptr;
  std::unique_ptr<IAEResample> m_resampler;
  double m_resampleRatio = 1.0;
  double m_centerMixLevel = M_SQRT1_2;
  double m_surroundMixLevel = M_SQRT1_2; //!< Hades
  bool m_fillPackets = false;
  bool m_normalize = true;
  float m_mixSubLevel = 0.0f;
  bool m_changeResampler = false;
  bool m_resamplerFailed = false;
  bool m_forceResampler = false;
  AEQuality m_resampleQuality;
  bool m_stereoUpmix = false;
};

class CActiveAEFilter;

class CActiveAEBufferPoolAtempo : public CActiveAEBufferPool
{
public:
  explicit CActiveAEBufferPoolAtempo(const AEAudioFormat& format);
  ~CActiveAEBufferPoolAtempo() override;
  bool Create(unsigned int totaltime) override;
  bool ProcessBuffers();
  float GetDelay();
  void Flush();
  void SetTempo(float tempo);
  float GetTempo() const;
  void FillBuffer();
  void SetDrain(bool drain);
  std::deque<CSampleBuffer*> m_inputSamples;
  std::deque<CSampleBuffer*> m_outputSamples;

protected:
  void ChangeFilter();
  std::unique_ptr<CActiveAEFilter> m_pTempoFilter;
  uint8_t* m_planes[16];
  CSampleBuffer *m_procSample;
  bool m_empty;
  bool m_drain;
  bool m_changeFilter;
  bool m_filterFailed{false};
  float m_tempo;
  std::optional<double> m_lastSamplePts;
  bool m_fillPackets;
};

}
