/*
 *  Copyright (C) 2010-2018 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: LGPL-2.1-or-later
 *  See LICENSES/README.md for more information.
 */

#include "ActiveAEBuffer.h"

#include "ActiveAE.h"
#include "ActiveAEFilter.h"
#include "cores/AudioEngine/AEResampleFactory.h"
#include "cores/AudioEngine/Utils/AEPackIEC61937.h"
#include "cores/AudioEngine/Utils/AEUtil.h"
#include "cores/AudioEngine/Utils/AudioSettingsLive.h"
#include "utils/log.h"

#include <algorithm>
#include <cassert>
#include <memory>
#include <string>

using namespace ActiveAE;

namespace
{
std::string SampleConfigText(const SampleConfig& config)
{
  const char* format = av_get_sample_fmt_name(config.fmt);
  return std::to_string(config.channels) + " channels (layout " +
         std::to_string(config.channel_layout) + "), " + (format ? format : "no format") + ", " +
         std::to_string(config.sample_rate) + " Hz";
}
} // namespace

CSoundPacket::CSoundPacket(const SampleConfig& conf, int samples) : config(conf)
{
  data = CActiveAE::AllocSoundSample(config, samples, bytes_per_sample, planes, linesize);
  max_nb_samples = samples;
  nb_samples = 0;
  pause_burst_ms = 0;
}

CSoundPacket::~CSoundPacket()
{
  if (data)
    CActiveAE::FreeSoundSample(data);
}

CSampleBuffer* CSampleBuffer::Acquire()
{
  refCount++;
  return this;
}

void CSampleBuffer::PairPcm(CSampleBuffer& alternative)
{
  assert(!m_alternative && this != &alternative && !alternative.m_alternative);
  m_alternative = &alternative;
}

void CSampleBuffer::TransferPcm(CSampleBuffer& to)
{
  assert(!to.m_alternative);
  to.m_alternative = m_alternative;
  m_alternative = nullptr;
}

CSoundPacket& CSampleBuffer::ForPcmWrite(uint64_t opening,
                                           std::shared_ptr<PcmHistory>* remember) const
{
  if (m_alternative && opening)
  {
    auto& other = *m_alternative->pkt;
    if (pkt->nb_samples == other.nb_samples && pkt->planes == other.planes &&
        pkt->config.fmt == other.config.fmt && pkt->config.sample_rate == other.config.sample_rate &&
        pkt->config.channels == other.config.channels &&
        pkt->config.channel_layout == other.config.channel_layout &&
        pkt->config.bits_per_sample == other.config.bits_per_sample &&
        m_alternative->pool->AllowsPcm(opening, remember))
      return other;
  }
  return *pkt;
}

void CSampleBuffer::Return()
{
  refCount--;
  if (refCount <= 0 && m_alternative)
  {
    m_alternative->Return();
    m_alternative = nullptr;
  }
  if (pool && refCount <= 0)
    pool->ReturnBuffer(this);
}

CActiveAEBufferPool::CActiveAEBufferPool(const AEAudioFormat& format) : m_format(format)
{
  if (m_format.m_dataFormat == AE_FMT_RAW)
  {
    m_format.m_frameSize = 1;
    m_format.m_frames = MAX_IEC61937_PACKET;
    m_format.m_channelLayout.Reset();
    m_format.m_channelLayout += AE_CH_FC;
  }
}

CActiveAEBufferPool::~CActiveAEBufferPool()
{
  CSampleBuffer *buffer;
  while(!m_allSamples.empty())
  {
    buffer = m_allSamples.front();
    m_allSamples.pop_front();
    delete buffer;
  }
}

CSampleBuffer* CActiveAEBufferPool::GetFreeBuffer()
{
  CSampleBuffer* buf = NULL;

  if (!m_freeSamples.empty())
  {
    buf = m_freeSamples.front();
    m_freeSamples.pop_front();
    buf->refCount = 1;
    buf->centerMixLevel = M_SQRT1_2;
    buf->surroundMixLevel = M_SQRT1_2;
  }
  return buf;
}

void CActiveAEBufferPool::ReturnBuffer(CSampleBuffer *buffer)
{
  buffer->pkt->nb_samples = 0;
  buffer->pkt->pause_burst_ms = 0;
  buffer->mixTail = false;
  m_freeSamples.push_back(buffer);
}

uint64_t CActiveAEBufferPool::BufferCount(const AEAudioFormat& format, unsigned int timeMs)
{
  if (!format.m_sampleRate)
    return 0;

  // Keep the historical capacity for periods of at least one millisecond.
  // The pause queues also use whole milliseconds to reserve their copies.
  uint64_t requested = timeMs;
  uint64_t period;
  if (format.m_dataFormat == AE_FMT_RAW)
  {
    if (!format.m_streamInfo.m_sampleRate)
      return 0;
    const double ms = format.m_streamInfo.GetDuration();
    // PackDTSHD accepts periods from 512 at up to 4 x 192 kHz for DTS-HD MA.
    constexpr double MIN_RAW_MS = 512.0 * 1000 / (4 * 192000);
    if (!std::isfinite(ms) || ms < MIN_RAW_MS)
      return 0;
    if (ms < 1)
      return std::max<uint64_t>(5, static_cast<uint64_t>(std::ceil(timeMs / ms)));
    period = static_cast<uint64_t>(ms);
  }
  else
  {
    if (!format.m_frames)
      return 0;
    const uint64_t scaledFrames = uint64_t{format.m_frames} * 1000;
    period = scaledFrames / format.m_sampleRate;
    if (!period)
    {
      // Both sides in thousandths of a frame. Rounding the period up
      // to 1 ms would reserve only half the audio for a 0.5 ms period.
      requested *= format.m_sampleRate;
      period = scaledFrames;
    }
  }
  return std::max<uint64_t>(5, requested / period + (requested % period != 0));
}

bool CActiveAEBufferPool::Create(unsigned int totaltime)
{
  const uint64_t count = BufferCount(m_format, totaltime);
  if (!count)
    return false;

  CSampleBuffer *buffer;
  SampleConfig config;
  config.fmt = CAEUtil::GetAVSampleFormat(m_format.m_dataFormat);
  config.bits_per_sample = CAEUtil::DataFormatToUsedBits(m_format.m_dataFormat);
  config.dither_bits = CAEUtil::DataFormatToDitherBits(m_format.m_dataFormat);
  config.channels = m_format.m_channelLayout.Count();
  config.sample_rate = m_format.m_sampleRate;
  config.channel_layout = CAEUtil::GetAVChannelLayout(m_format.m_channelLayout);

  for (uint64_t i = 0; i < count; ++i)
  {
    buffer = new CSampleBuffer();
    buffer->pool = this;
    buffer->pkt = std::make_unique<CSoundPacket>(config, m_format.m_frames);

    m_allSamples.push_back(buffer);
    m_freeSamples.push_back(buffer);
  }

  return true;
}

// ----------------------------------------------------------------------------------
// Resample
// ----------------------------------------------------------------------------------

CActiveAEBufferPoolResample::CActiveAEBufferPoolResample(const AEAudioFormat& inputFormat,
                                                         const AEAudioFormat& outputFormat,
                                                         AEQuality quality)
  : CActiveAEBufferPool(outputFormat), m_inputFormat(inputFormat)
{
  if (m_inputFormat.m_dataFormat == AE_FMT_RAW)
  {
    m_format.m_frameSize = 1;
    m_format.m_frames = MAX_IEC61937_PACKET;
    m_inputFormat.m_channelLayout.Reset();
    m_inputFormat.m_channelLayout += AE_CH_FC;
  }
  m_resampleQuality = quality;
}

CActiveAEBufferPoolResample::~CActiveAEBufferPoolResample()
{
  Flush();
}

bool CActiveAEBufferPoolResample::Create(
    unsigned int totaltime, bool remap, bool upmix, bool normalize, float sublevel)
{
  if (!CActiveAEBufferPool::Create(totaltime))
  {
    m_resamplerFailed = true;
    return false;
  }

  m_remap = remap;
  m_stereoUpmix = upmix;
  m_mixSubLevel = sublevel;

  m_normalize = true;
  if ((m_format.m_channelLayout.Count() < m_inputFormat.m_channelLayout.Count() && !normalize))
    m_normalize = false;

  if (m_inputFormat.m_channelLayout != m_format.m_channelLayout ||
      m_inputFormat.m_sampleRate != m_format.m_sampleRate ||
      m_inputFormat.m_dataFormat != m_format.m_dataFormat ||
      m_inputFormat.m_frames != m_format.m_frames || m_changeResampler)
  {
    ChangeResampler();
  }
  // Hades: and false where the resampler did not open (ChangeResampler())
  return !m_resamplerFailed;
}

void CActiveAEBufferPoolResample::ChangeResampler()
{
  m_resampler = CAEResampleFactory::Create();

  SampleConfig dstConfig, srcConfig;
  dstConfig.channel_layout = CAEUtil::GetAVChannelLayout(m_format.m_channelLayout);
  dstConfig.channels = m_format.m_channelLayout.Count();
  dstConfig.sample_rate = m_format.m_sampleRate;
  dstConfig.fmt = CAEUtil::GetAVSampleFormat(m_format.m_dataFormat);
  dstConfig.bits_per_sample = CAEUtil::DataFormatToUsedBits(m_format.m_dataFormat);
  dstConfig.dither_bits = CAEUtil::DataFormatToDitherBits(m_format.m_dataFormat);

  srcConfig.channel_layout = CAEUtil::GetAVChannelLayout(m_inputFormat.m_channelLayout);
  srcConfig.channels = m_inputFormat.m_channelLayout.Count();
  srcConfig.sample_rate = m_inputFormat.m_sampleRate;
  srcConfig.fmt = CAEUtil::GetAVSampleFormat(m_inputFormat.m_dataFormat);
  srcConfig.bits_per_sample = CAEUtil::DataFormatToUsedBits(m_inputFormat.m_dataFormat);
  srcConfig.dither_bits = CAEUtil::DataFormatToDitherBits(m_inputFormat.m_dataFormat);

  // Hades: a resampler that did not open is never used: the input would go on in another format
  // than the pool's (the samples of a stream into the sink as they are), or into libswresample
  // without a context. The engine opens its output again (CActiveAE::ResamplerFailed()).
  m_resamplerFailed =
      !m_resampler->Init(dstConfig, srcConfig, m_stereoUpmix, m_normalize, m_centerMixLevel,
                         m_surroundMixLevel, m_remap ? &m_format.m_channelLayout : nullptr,
                         m_resampleQuality, m_forceResampler, m_mixSubLevel);
  if (m_resamplerFailed)
    CLog::Log(LOGERROR,
              "CActiveAEBufferPoolResample - the resampler from {} to {} did not open: nothing "
              "goes through it",
              SampleConfigText(srcConfig), SampleConfigText(dstConfig));

  m_changeResampler = false;
}

bool CActiveAEBufferPoolResample::ResampleBuffers(std::optional<double> timestamp)
{
  bool busy = false;
  CSampleBuffer *in;

  // (Hades: see ChangeResampler())
  if (m_resamplerFailed)
    return false;

  if (!m_resampler)
  {
    if (m_changeResampler)
    {
      if (m_changeResampler)
        ChangeResampler();
      return true;
    }
    while(!m_inputSamples.empty())
    {
      in = m_inputSamples.front();
      m_inputSamples.pop_front();
      if (timestamp)
      {
        in->timestamp = timestamp;
      }
      m_outputSamples.push_back(in);
      busy = true;
    }
  }
  else if (m_procSample || !m_freeSamples.empty())
  {
    int free_samples;
    if (m_procSample)
      free_samples = m_procSample->pkt->max_nb_samples - m_procSample->pkt->nb_samples;
    else
      free_samples = m_format.m_frames;

    bool skipInput = false;
    // avoid that ffmpeg resample buffer grows too large
    if (!m_resampler->WantsNewSamples(free_samples) && !m_empty)
      skipInput = true;

    bool hasInput = !m_inputSamples.empty();

    if (hasInput || skipInput || m_drain || m_changeResampler)
    {
      if (!m_procSample)
      {
        m_procSample = GetFreeBuffer();
      }

      if (hasInput && !skipInput && !m_changeResampler)
      {
        in = m_inputSamples.front();
        if (in->centerMixLevel != m_centerMixLevel || in->surroundMixLevel != m_surroundMixLevel)
        {
          m_centerMixLevel = in->centerMixLevel;
          m_surroundMixLevel = in->surroundMixLevel;
          m_changeResampler = true;
          in = nullptr;
        }
        else
          m_inputSamples.pop_front();
      }
      else
        in = nullptr;

      int start = m_procSample->pkt->nb_samples *
                  m_procSample->pkt->bytes_per_sample *
                  m_procSample->pkt->config.channels /
                  m_procSample->pkt->planes;

      for(int i=0; i<m_procSample->pkt->planes; i++)
      {
        m_planes[i] = m_procSample->pkt->data[i] + start;
      }

      int out_samples = m_resampler->Resample(m_planes,
                                              m_procSample->pkt->max_nb_samples - m_procSample->pkt->nb_samples,
                                              in ? in->pkt->data : NULL,
                                              in ? in->pkt->nb_samples : 0,
                                              m_resampleRatio);
      // in case of error, trigger re-create of resampler
      if (out_samples < 0)
      {
        out_samples = 0;
        m_changeResampler = true;
      }

      m_procSample->pkt->nb_samples += out_samples;
      busy = true;
      m_empty = (out_samples == 0);

      if (in)
      {
        if (!timestamp)
        {
          if (in->timestamp)
            m_lastSamplePts = in->timestamp;
          else
            in->pkt_start_offset = 0;
        }
        else
        {
          m_lastSamplePts = timestamp;
          in->pkt_start_offset = 0;
        }

        // pts of last sample we added to the buffer
        if (m_lastSamplePts)
          *m_lastSamplePts += static_cast<double>(in->pkt->nb_samples - in->pkt_start_offset) *
                              1000 / in->pkt->config.sample_rate;
      }

      // calculate pts for last sample in m_procSample
      int bufferedSamples = m_resampler->GetBufferedSamples();
      // Only a one-to-one format conversion can carry the other version.
      // Never pair across a delayed, partial, joined or rate-converted packet.
      if (in && in->HasPcmPair() && !m_fillPackets && !bufferedSamples && start == 0 &&
          m_resampleRatio == 1.0 && m_inputFormat.m_sampleRate == m_format.m_sampleRate &&
          out_samples > 0 && out_samples == in->pkt->nb_samples)
        in->TransferPcm(*m_procSample);
      m_procSample->pkt_start_offset = m_procSample->pkt->nb_samples;
      m_procSample->timestamp.reset();
      if (m_lastSamplePts)
        m_procSample->timestamp =
            *m_lastSamplePts - static_cast<double>(bufferedSamples) * 1000 / m_format.m_sampleRate;

      if ((m_drain || m_changeResampler) && m_empty)
      {
        if (m_fillPackets && m_procSample->pkt->nb_samples != 0)
        {
          // pad with zero
          start = m_procSample->pkt->nb_samples *
                  m_procSample->pkt->bytes_per_sample *
                  m_procSample->pkt->config.channels /
                  m_procSample->pkt->planes;
          for(int i=0; i<m_procSample->pkt->planes; i++)
          {
            memset(m_procSample->pkt->data[i]+start, 0, m_procSample->pkt->linesize-start);
          }
        }

        // check if draining is finished
        if (m_drain && m_procSample->pkt->nb_samples == 0)
        {
          m_procSample->Return();
          busy = false;
        }
        else
          m_outputSamples.push_back(m_procSample);

        m_procSample = NULL;
        if (m_changeResampler)
          ChangeResampler();
      }
      // some methods like encode require completely filled packets
      else if (!m_fillPackets || (m_procSample->pkt->nb_samples == m_procSample->pkt->max_nb_samples))
      {
        m_outputSamples.push_back(m_procSample);
        m_procSample = NULL;
      }

      if (in)
        in->Return();
    }
  }
  return busy;
}

void CActiveAEBufferPoolResample::ConfigureResampler(bool normalizelevels,
                                                     bool stereoupmix,
                                                     AEQuality quality,
                                                     float sublevel)
{
  bool normalize = true;
  if ((m_format.m_channelLayout.Count() < m_inputFormat.m_channelLayout.Count()) && !normalizelevels)
  {
    normalize = false;
  }

  // (Hades: and the upmix of stereo and the LFE in a downmix, which are the resampler's too:
  // m_resampler->Init(); see AudioSettingsLive.h)
  if (LIVEAUDIO::SETTINGS::RemakeResampler(m_resampler != nullptr, m_normalize != normalize,
                                           m_resampleQuality != quality,
                                           m_stereoUpmix != stereoupmix, m_mixSubLevel != sublevel))
  {
    m_changeResampler = true;
  }

  m_resampleQuality = quality;
  m_normalize = normalize;
  m_stereoUpmix = stereoupmix;
  m_mixSubLevel = sublevel;
}

float CActiveAEBufferPoolResample::GetDelay()
{
  float delay = 0;
  std::deque<CSampleBuffer*>::iterator itBuf;

  if (m_procSample)
    delay += (float)m_procSample->pkt->nb_samples / m_procSample->pkt->config.sample_rate;

  for(itBuf=m_inputSamples.begin(); itBuf!=m_inputSamples.end(); ++itBuf)
  {
    delay += (float)(*itBuf)->pkt->nb_samples / (*itBuf)->pkt->config.sample_rate;
  }

  for(itBuf=m_outputSamples.begin(); itBuf!=m_outputSamples.end(); ++itBuf)
  {
    delay += (float)(*itBuf)->pkt->nb_samples / (*itBuf)->pkt->config.sample_rate;
  }

  if (m_resampler)
  {
    int samples = m_resampler->GetBufferedSamples();
    delay += (float)samples / m_format.m_sampleRate;
  }

  return delay;
}

void CActiveAEBufferPoolResample::Flush()
{
  // An untimed PCM packet after a seek cannot continue the discarded timeline.
  if (m_inputFormat.m_dataFormat != AE_FMT_RAW)
    m_lastSamplePts.reset();

  if (m_procSample)
  {
    m_procSample->Return();
    m_procSample = NULL;
  }
  while (!m_inputSamples.empty())
  {
    m_inputSamples.front()->Return();
    m_inputSamples.pop_front();
  }
  while (!m_outputSamples.empty())
  {
    m_outputSamples.front()->Return();
    m_outputSamples.pop_front();
  }
  // (Hades: one that did not open is made anew by the engine, not here: ChangeResampler())
  if (m_resampler && !m_resamplerFailed)
    ChangeResampler();
}

void CActiveAEBufferPoolResample::SetDrain(bool drain)
{
  m_drain = drain;
}

void CActiveAEBufferPoolResample::SetRR(double rr)
{
  m_resampleRatio = rr;
}

double CActiveAEBufferPoolResample::GetRR() const
{
  return m_resampleRatio;
}

void CActiveAEBufferPoolResample::FillBuffer()
{
  m_fillPackets = true;
}

bool CActiveAEBufferPoolResample::DoesNormalize() const
{
  return m_normalize;
}

void CActiveAEBufferPoolResample::ForceResampler(bool force)
{
  m_forceResampler = force;
}


// ----------------------------------------------------------------------------------
// Atempo
// ----------------------------------------------------------------------------------

CActiveAEBufferPoolAtempo::CActiveAEBufferPoolAtempo(const AEAudioFormat& format) : CActiveAEBufferPool(format)
{
  m_drain = false;
  m_empty = true;
  m_tempo = 1.0;
  m_changeFilter = false;
  m_procSample = nullptr;
  m_fillPackets = false;
}

CActiveAEBufferPoolAtempo::~CActiveAEBufferPoolAtempo()
{
  // Return pending buffers without opening a new graph during destruction.
  m_tempo = 1.0f;
  Flush();
}

bool CActiveAEBufferPoolAtempo::Create(unsigned int totaltime)
{
  const bool created = CActiveAEBufferPool::Create(totaltime);

  // GetDelay can still query this stage before the engine handles the error.
  m_pTempoFilter = std::make_unique<CActiveAEFilter>();
  m_pTempoFilter->Init(CAEUtil::GetAVSampleFormat(m_format.m_dataFormat), m_format.m_sampleRate, CAEUtil::GetAVChannelLayout(m_format.m_channelLayout));

  return created;
}

void CActiveAEBufferPoolAtempo::ChangeFilter()
{
  // Remember a failed request so repeating the same ratio on every packet
  // cannot keep reopening the filter. Flush or a different request can retry.
  m_filterFailed = !m_pTempoFilter->SetTempo(m_tempo);
  m_changeFilter = false;
}

bool CActiveAEBufferPoolAtempo::ProcessBuffers()
{
  bool busy = false;
  CSampleBuffer *in;

  if (!m_pTempoFilter->IsActive())
  {
    if (m_changeFilter)
    {
      ChangeFilter();
      return true;
    }
    while(!m_inputSamples.empty())
    {
      in = m_inputSamples.front();
      m_inputSamples.pop_front();

      // A raw TrueHD buffer counts bytes, not samples. Only the player
      // knows whether its clock is anchored since the last seek.
      if (m_format.m_dataFormat == AE_FMT_RAW &&
          m_format.m_streamInfo.m_type == CAEStreamInfo::STREAM_TYPE_TRUEHD)
      {
        m_outputSamples.push_back(in);
        busy = true;
        continue;
      }

      // Update sample PTS and extrapolate missing timestamps for atempo processing
      if (in->timestamp)
      {
        m_lastSamplePts = in->timestamp;
      }
      else
      {
        in->pkt_start_offset = 0;
        in->timestamp = m_lastSamplePts;
      }

      if (m_lastSamplePts)
        *m_lastSamplePts += static_cast<double>(in->pkt->nb_samples - in->pkt_start_offset) * 1000 /
                            m_format.m_sampleRate;

      m_outputSamples.push_back(in);
      busy = true;
    }
  }
  else if (m_procSample || !m_freeSamples.empty())
  {
    bool skipInput = false;

    // avoid that bufferscr grows too large
    if (!m_pTempoFilter->NeedData())
      skipInput = true;

    bool hasInput = !m_inputSamples.empty();

    if (hasInput || skipInput || m_drain || m_changeFilter)
    {
      if (!m_procSample)
      {
        m_procSample = GetFreeBuffer();
      }

      if (hasInput && !skipInput && !m_changeFilter)
      {
        in = m_inputSamples.front();
        m_inputSamples.pop_front();
      }
      else
        in = nullptr;

      int start = m_procSample->pkt->nb_samples *
                  m_procSample->pkt->bytes_per_sample *
                  m_procSample->pkt->config.channels /
                  m_procSample->pkt->planes;

      for (int i=0; i<m_procSample->pkt->planes; i++)
      {
        m_planes[i] = m_procSample->pkt->data[i] + start;
      }

      int out_samples = m_pTempoFilter->ProcessFilter(m_planes,
                                                      m_procSample->pkt->max_nb_samples - m_procSample->pkt->nb_samples,
                                                      in ? in->pkt->data : nullptr,
                                                      in ? in->pkt->nb_samples : 0,
                                                      in ? in->pkt->linesize * in->pkt->planes : 0);

      // in case of error, trigger re-create of filter
      if (out_samples < 0)
      {
        out_samples = 0;
        m_changeFilter = true;
      }

      m_procSample->pkt->nb_samples += out_samples;
      busy = true;
      m_empty = m_pTempoFilter->IsEof();

      if (in)
      {
        if (in->timestamp)
          m_lastSamplePts = in->timestamp;
        else
          in->pkt_start_offset = 0;

        // pts of last sample we added to the buffer
        if (m_lastSamplePts)
          *m_lastSamplePts += static_cast<double>(in->pkt->nb_samples - in->pkt_start_offset) *
                              1000 / m_format.m_sampleRate;
      }

      // calculate pts for last sample in m_procSample
      int bufferedSamples = m_pTempoFilter->GetBufferedSamples();
      m_procSample->pkt_start_offset = m_procSample->pkt->nb_samples;
      m_procSample->timestamp.reset();
      if (m_lastSamplePts)
        m_procSample->timestamp =
            *m_lastSamplePts - static_cast<double>(bufferedSamples) * 1000 / m_format.m_sampleRate;

      if ((m_drain || m_changeFilter) && m_empty)
      {
        if (m_fillPackets && m_procSample->pkt->nb_samples != 0)
        {
          // pad with zero
          start = m_procSample->pkt->nb_samples *
          m_procSample->pkt->bytes_per_sample *
          m_procSample->pkt->config.channels /
          m_procSample->pkt->planes;
          for (int i=0; i<m_procSample->pkt->planes; i++)
          {
            memset(m_procSample->pkt->data[i]+start, 0, m_procSample->pkt->linesize-start);
          }
        }

        // check if draining is finished
        if (m_procSample->pkt->nb_samples == 0)
        {
          m_procSample->Return();
          if (m_drain)
            busy = false;
        }
        else
          m_outputSamples.push_back(m_procSample);

        m_procSample = nullptr;

        if (m_changeFilter)
        {
          ChangeFilter();
        }
      }
      // some methods like encode require completely filled packets
      else if (!m_fillPackets || (m_procSample->pkt->nb_samples == m_procSample->pkt->max_nb_samples))
      {
        if (m_procSample->pkt->nb_samples == 0)
        {
          m_procSample->Return();
        }
        else
        {
          m_outputSamples.push_back(m_procSample);
        }
        m_procSample = nullptr;
      }

      if (in)
        in->Return();
    }
  }
  return busy;
}

void CActiveAEBufferPoolAtempo::Flush()
{
  // This stage also extrapolates PCM timestamps when the filter is inactive.
  if (m_format.m_dataFormat != AE_FMT_RAW)
    m_lastSamplePts.reset();

  if (m_procSample)
  {
    m_procSample->Return();
    m_procSample = nullptr;
  }
  while (!m_inputSamples.empty())
  {
    m_inputSamples.front()->Return();
    m_inputSamples.pop_front();
  }
  while (!m_outputSamples.empty())
  {
    m_outputSamples.front()->Return();
    m_outputSamples.pop_front();
  }
  if (m_pTempoFilter)
    ChangeFilter();
}

float CActiveAEBufferPoolAtempo::GetDelay()
{
  float delay = 0;

  if (m_procSample)
    delay += (float)m_procSample->pkt->nb_samples / m_procSample->pkt->config.sample_rate;

  for (auto &buf : m_inputSamples)
  {
    delay += (float)buf->pkt->nb_samples / buf->pkt->config.sample_rate;
  }

  for (auto &buf : m_outputSamples)
  {
    delay += (float)buf->pkt->nb_samples / buf->pkt->config.sample_rate;
  }

  if (m_pTempoFilter->IsActive())
  {
    int samples = m_pTempoFilter->GetBufferedSamples();
    delay += (float)samples / m_format.m_sampleRate;
  }

  return delay;
}

void CActiveAEBufferPoolAtempo::SetTempo(float tempo)
{
  if (tempo > 2.0f)
    tempo = 2.0;
  else if (tempo < 0.5f)
    tempo = 0.5;

  if (tempo != m_tempo)
    m_changeFilter = true;

  m_tempo = tempo;
}

float CActiveAEBufferPoolAtempo::GetTempo() const
{
  return m_filterFailed ? 1.0f : m_tempo;
}

void CActiveAEBufferPoolAtempo::FillBuffer()
{
  m_fillPackets = true;
}

void CActiveAEBufferPoolAtempo::SetDrain(bool drain)
{
  m_drain = drain;
  if (!m_drain)
    m_changeFilter = true;
}
