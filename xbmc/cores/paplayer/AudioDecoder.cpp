/*
 *  Copyright (C) 2005-2018 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "AudioDecoder.h"

#include "CodecFactory.h"
#include "CueDocument.h"
#include "FileItem.h"
#include "ICodec.h"
#include "ServiceBroker.h"
#include "VideoPlayerCodec.h"
#include "application/ApplicationComponents.h"
#include "application/ApplicationVolumeHandling.h"
#include "cores/AudioEngine/Utils/AEUtil.h"
#include "music/tags/MusicInfoTag.h"
#include "settings/Settings.h"
#include "settings/SettingsComponent.h"
#include "utils/URIUtils.h"
#include "utils/log.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <limits>
#include <mutex>

using namespace KODI;

CAudioDecoder::CAudioDecoder()
{
  m_codec = NULL;
  m_rawBuffer = nullptr;

  m_eof = false;

  m_status = STATUS_NO_FILE;
  m_canPlay = false;
  m_startThresholdBytes = 0;

  m_rawBufferSize = 0;
}

CAudioDecoder::~CAudioDecoder()
{
  Destroy();
}

void CAudioDecoder::Destroy()
{
  std::unique_lock lock(m_critSection);
  m_status = STATUS_NO_FILE;

  m_cue.Cancel();
  m_pcmBuffer.Destroy();
  m_rawBuffer = nullptr;
  m_rawBufferSize = 0;
  m_streamIndex = 0;

  if ( m_codec )
    delete m_codec;
  m_codec = NULL;

  m_canPlay = false;
}

bool CAudioDecoder::Create(const CFileItem& file,
                           int64_t seekOffset,
                           int streamIndex,
                           const std::atomic<bool>* readAbort)
{
  Destroy();

  std::unique_lock lock(m_critSection);

  // reset our playback timing variables
  m_eof = false;

  // get correct cache size
  const std::shared_ptr<CSettings> settings = CServiceBroker::GetSettingsComponent()->GetSettings();
  unsigned int filecache = settings->GetInt(CSettings::SETTING_CACHEAUDIO_INTERNET);
  const std::string& path{file.GetDynPath()};
  if (URIUtils::IsHD(path))
    filecache = settings->GetInt(CSettings::SETTING_CACHE_HARDDISK);
  else if (URIUtils::IsOnDVD(path) || file.GetDriveType() == SourceType::OPTICAL_DISC)
    filecache = settings->GetInt(CSettings::SETTING_CACHEAUDIO_DVDROM);
  else if (URIUtils::IsOnLAN(path))
    filecache = settings->GetInt(CSettings::SETTING_CACHEAUDIO_LAN);

  // create our codec
  m_codec=CodecFactory::CreateCodecDemux(file, filecache * 1024);

  if (m_codec)
    m_codec->SetReadAbort(readAbort);

  if (!m_codec || !m_codec->Init(file, filecache * 1024))
  {
    CLog::Log(LOGERROR, "CAudioDecoder: Unable to Init Codec while loading file {}",
              file.GetDynPath());
    Destroy();
    return false;
  }
  // Init starts on the first audio stream, which also plays when the
  // preferred one is missing or cannot be opened.
  const bool selected =
      streamIndex > 0 && streamIndex < m_codec->GetStreamCount() && SetStream(streamIndex);
  if (!selected && (!m_codec || !CreatePcmBuffer()))
  {
    Destroy();
    return false;
  }

  if (file.HasMusicInfoTag())
  {
    // set total time from the given tag
    if (file.GetMusicInfoTag()->GetDuration())
      m_codec->SetTotalTime(file.GetMusicInfoTag()->GetDuration());

    // update ReplayGain from the given tag if it's better then original (cuesheet)
    ReplayGain rgInfo = m_codec->m_tag.GetReplayGain();
    bool anySet = false;
    if (!rgInfo.Get(ReplayGain::ALBUM).Valid()
      && file.GetMusicInfoTag()->GetReplayGain().Get(ReplayGain::ALBUM).Valid())
    {
      rgInfo.Set(ReplayGain::ALBUM, file.GetMusicInfoTag()->GetReplayGain().Get(ReplayGain::ALBUM));
      anySet = true;
    }
    if (!rgInfo.Get(ReplayGain::TRACK).Valid()
      && file.GetMusicInfoTag()->GetReplayGain().Get(ReplayGain::TRACK).Valid())
    {
      rgInfo.Set(ReplayGain::TRACK, file.GetMusicInfoTag()->GetReplayGain().Get(ReplayGain::TRACK));
      anySet = true;
    }
    if (anySet)
      m_codec->m_tag.SetReplayGain(rgInfo);
  }

  // Selecting a stream probes it, which consumes packets, so seek back
  if (seekOffset || streamIndex > 0)
    m_codec->Seek(seekOffset);

  UpdateStartThreshold();

  m_status = STATUS_QUEUING;

  m_rawBufferSize = 0;

  return true;
}

bool CAudioDecoder::CreatePcmBuffer()
{
  const AEAudioFormat& format = m_codec->m_format;
  const unsigned int channels = format.m_channelLayout.Count();
  const unsigned int bits = CAEUtil::DataFormatToBits(format.m_dataFormat);
  if (!format.m_sampleRate || !channels || channels > INPUT_SAMPLES || !bits ||
      bits > sizeof(double) * 8 || bits % 8 || m_codec->m_bitsPerSample != static_cast<int>(bits))
  {
    CLog::Log(LOGERROR, "CAudioDecoder: Invalid audio format ({} Hz, {} channels, {} bits)",
              format.m_sampleRate, channels, m_codec->m_bitsPerSample);
    return false;
  }

  // Raw packets belong to the codec and never enter the PCM queue.
  if (format.m_dataFormat == AE_FMT_RAW)
  {
    m_pcmBuffer.Destroy();
    return true;
  }

  // Keep two seconds of PCM. Ring offsets and the addition of one
  // packet to an offset both have to fit in an unsigned int.
  const uint64_t bytes = uint64_t{2} * format.m_sampleRate * channels * (bits / 8);
  if (bytes > std::numeric_limits<unsigned int>::max() - sizeof(m_pcmPacket))
  {
    CLog::Log(LOGERROR, "CAudioDecoder: {} bytes for PCM do not fit in the queue", bytes);
    return false;
  }

  if (m_pcmBuffer.getSize() == bytes)
  {
    m_pcmBuffer.Clear();
    return true;
  }

  m_pcmBuffer.Destroy();
  if (!m_pcmBuffer.Create(static_cast<unsigned int>(bytes)))
  {
    CLog::Log(LOGERROR, "CAudioDecoder: Could not allocate {} bytes for PCM", bytes);
    return false;
  }
  return true;
}

void CAudioDecoder::UpdateStartThreshold()
{
  // Pre-compute the startup-buffer threshold, so that the per-packet recomputation in ReadSamples
  // is not wasted work. 64-bit intermediate prevents wrap for extreme hi-res multichannel (see
  // ReadSamples for the original sizing rationale).
  constexpr unsigned int STARTUP_BUFFER_MS = 200;
  m_startThresholdBytes = (static_cast<uint64_t>(STARTUP_BUFFER_MS) *
                           static_cast<uint64_t>(m_codec->m_bitsPerSample >> 3) *
                           static_cast<uint64_t>(m_codec->m_format.m_channelLayout.Count()) *
                           static_cast<uint64_t>(m_codec->m_format.m_sampleRate)) /
                          1000;
}

AEAudioFormat CAudioDecoder::GetFormat()
{
  AEAudioFormat format;
  if (!m_codec)
    return format;
  return m_codec->m_format;
}

unsigned int CAudioDecoder::GetChannels()
{
  return GetFormat().m_channelLayout.Count();
}

void CAudioDecoder::PrepareCue(const CFileItem& file, int64_t position)
{
  const auto cue = CCueDocument::GetTrackIndices(file);
  if (cue.start < 0 || m_streamIndex || !m_codec || m_codec->m_format.m_dataFormat == AE_FMT_RAW)
    return;

  auto* codec = dynamic_cast<VideoPlayerCodec*>(m_codec);
  if (codec)
    codec->PrepareCue(m_cue, cue, position, m_pcmBuffer.getSize());
}

void CAudioDecoder::ContinueCue(const CFileItem& file, int64_t& remaining)
{
  m_cue.Continue(CCueDocument::GetTrackIndices(file), file.GetEndOffset(), remaining);
}

int64_t CAudioDecoder::Seek(int64_t time)
{
  m_cue.Cancel();
  m_pcmBuffer.Clear();
  m_rawBufferSize = 0;
  if (!m_codec)
    return 0;
  if (time < 0) time = 0;
  if (time > m_codec->m_TotalTime) time = m_codec->m_TotalTime;
  if (!m_codec->Seek(time))
    return 0;

  // The decoder can reach the end while the stream is still playing.
  // A seek back must allow the next read on that same decoder.
  m_eof = false;
  if (m_status == STATUS_ENDING || m_status == STATUS_ENDED)
    m_status = STATUS_PLAYING;
  return 1;
}

void CAudioDecoder::SetTotalTime(int64_t time)
{
  if (m_codec)
    m_codec->m_TotalTime = time;
}

int64_t CAudioDecoder::TotalTime()
{
  if (m_codec)
    return m_codec->m_TotalTime;
  return 0;
}

unsigned int CAudioDecoder::GetDataSize()
{
  if (m_status == STATUS_QUEUING || m_status == STATUS_NO_FILE)
    return 0;

  if (m_codec->m_format.m_dataFormat == AE_FMT_RAW)
  {
    if (m_status == STATUS_ENDING)
      m_status = STATUS_ENDED;
    return m_rawBufferSize;
  }

  // An entire short track can fit in the first read. Let the output
  // accept its last frame before declaring the decoder finished.
  const unsigned int bytes = m_pcmBuffer.getMaxReadSize();
  const unsigned int width = m_codec->m_bitsPerSample >> 3;
  if (!width || width > sizeof(double))
    return 0;
  const unsigned int samples = bytes / width;
  if (m_status == STATUS_ENDING && samples < m_codec->m_format.m_channelLayout.Count())
    m_status = STATUS_ENDED;
  return std::min<unsigned int>(samples, OUTPUT_SAMPLES);
}

const uint8_t* CAudioDecoder::PeekData(unsigned int samples)
{
  const unsigned int width = m_codec->m_bitsPerSample >> 3;
  if (!samples || samples > OUTPUT_SAMPLES || !width || width > sizeof(double))
    return nullptr;

  const unsigned int bytes = samples * width;
  if (bytes > m_pcmBuffer.getMaxReadSize())
    return nullptr;

  // The player owns the decoder throughout QueueData. ActiveAE copies
  // synchronously. Only a packet crossing the ring boundary needs a copy.
  const auto* data = reinterpret_cast<const uint8_t*>(m_pcmBuffer.getBuffer());
  const unsigned int offset = m_pcmBuffer.getReadPtr();
  const unsigned int tail = m_pcmBuffer.getSize() - offset;
  if (bytes <= tail)
    return data + offset;

  std::memcpy(m_pcmPacket, data + offset, tail);
  std::memcpy(m_pcmPacket + tail, data, bytes - tail);
  return m_pcmPacket;
}

bool CAudioDecoder::ConsumeData(unsigned int samples)
{
  const unsigned int width = m_codec->m_bitsPerSample >> 3;
  if (samples > OUTPUT_SAMPLES || !width || width > sizeof(double) ||
      !m_pcmBuffer.SkipBytes(samples * width))
    return false;
  if (m_status == STATUS_ENDING && m_pcmBuffer.getMaxReadSize() == 0)
    m_status = STATUS_ENDED;
  return true;
}

uint8_t *CAudioDecoder::GetRawData(int &size)
{
  if (m_status == STATUS_ENDING)
    m_status = STATUS_ENDED;

  if (m_rawBufferSize)
  {
    size = m_rawBufferSize;
    m_rawBufferSize = 0;
    return m_rawBuffer;
  }
  return nullptr;
}

int CAudioDecoder::ReadSamples(int numsamples)
{
  if (m_status == STATUS_NO_FILE || m_status == STATUS_ENDING || m_status == STATUS_ENDED)
    return RET_SLEEP;             // nothing loaded yet

  // start playing once we're fully queued and we're ready to go
  if (m_status == STATUS_QUEUED && m_canPlay)
    m_status = STATUS_PLAYING;

  // grab a lock to ensure the codec is created at this point.
  std::unique_lock lock(m_critSection);

  if (m_codec->m_format.m_dataFormat != AE_FMT_RAW)
  {
    const unsigned int width = m_codec->m_bitsPerSample >> 3;
    const unsigned int channels = m_codec->m_format.m_channelLayout.Count();
    if (!width || width > sizeof(double) || !channels || channels > INPUT_SAMPLES)
      return RET_ERROR;

    const unsigned int available = m_pcmBuffer.getMaxWriteSize() / width;
    const int limit = std::min<unsigned int>(INPUT_SAMPLES, available);
    numsamples = std::min(numsamples, limit);
    if (numsamples >= static_cast<int>(channels))
    {
      // Hand the codec only complete frames, including seven-channel PCM.
      const size_t bytes = (numsamples - numsamples % channels) * width;
      size_t readSize = 0;
      const int result = m_codec->ReadPCM(m_pcmPacket, bytes, &readSize);
      if (result != READ_ERROR && readSize)
      {
        if (readSize > bytes ||
            !m_pcmBuffer.WriteData(reinterpret_cast<const char*>(m_pcmPacket), readSize))
          return RET_ERROR;

        // Declare queued once we have a fixed amount of decoded PCM ready.
        // Time-based (not a percentage of the 2-s buffer) so startup latency is
        // decoupled from buffer-capacity choices: enlarging the buffer for
        // playback resilience does not silently increase the play-start delay.
        // The original threshold required 90% of the 2-s buffer (~1.8 s of PCM)
        // which on multichannel hi-res content (Atmos/TrueHD) over NFS at a
        // chapter offset took ~4 s to fill. VideoPlayer has no equivalent
        // threshold and starts on the first decoded frame; this brings PaPlayer
        // closer to that feel without sacrificing the resilience the remaining
        // buffer-fill provides during playback. Threshold is computed once in
        // Create() since the contributing format values are immutable.
        if (m_status == STATUS_QUEUING && m_pcmBuffer.getMaxReadSize() > m_startThresholdBytes)
        {
          CLog::Log(LOGINFO, "AudioDecoder: File is queued");
          m_status = STATUS_QUEUED;
        }

        if (result == READ_EOF) // EOF reached
        {
          // setup ending if we're within set time of the end (currently just EOF)
          m_eof = true;
          if (m_status < STATUS_ENDING)
            m_status = STATUS_ENDING;
        }

        return RET_SUCCESS;
      }
      if (result == READ_ERROR)
      {
        // error decoding, lets finish up and get out
        CLog::Log(LOGERROR, "CAudioDecoder: Error while decoding {}", result);
        return RET_ERROR;
      }
      if (result == READ_EOF)
      {
        m_eof = true;
        // setup ending if we're within set time of the end (currently just EOF)
        if (m_status < STATUS_ENDING)
          m_status = STATUS_ENDING;
      }
    }
  }
  else
  {
    if (m_rawBufferSize == 0)
    {
      int result = m_codec->ReadRaw(&m_rawBuffer, &m_rawBufferSize);
      if (result == READ_SUCCESS && m_rawBufferSize)
      {
        //! @todo trash this useless ringbuffer
        if (m_status == STATUS_QUEUING)
        {
          m_status = STATUS_QUEUED;
        }
        return RET_SUCCESS;
      }
      else if (result == READ_ERROR)
      {
        // error decoding, lets finish up and get out
        CLog::Log(LOGERROR, "CAudioDecoder: Error while decoding {}", result);
        return RET_ERROR;
      }
      else if (result == READ_EOF)
      {
        m_eof = true;
        // setup ending if we're within set time of the end (currently just EOF)
        if (m_status < STATUS_ENDING)
          m_status = STATUS_ENDING;
      }
    }
  }
  return RET_SLEEP; // nothing to do
}

bool CAudioDecoder::CanSeek()
{
  if (m_codec)
    return m_codec->CanSeek();
  else
    return false;
}

float CAudioDecoder::GetReplayGain(float &peakVal)
{
  auto& components = CServiceBroker::GetAppComponents();
  const auto appVolume = components.GetComponent<CApplicationVolumeHandling>();

  const auto& replayGainSettings = appVolume->GetReplayGainSettings();
  if (replayGainSettings.m_type == ReplayGain::NONE)
    return 1.0f;

  // Compute amount of gain
  float replaydB = replayGainSettings.m_noGainPreAmp;
  float peak = 1.0f;
  const ReplayGain& rgInfo = m_codec->m_tag.GetReplayGain();
  if (replayGainSettings.m_type == ReplayGain::ALBUM)
  {
    if (rgInfo.Get(ReplayGain::ALBUM).HasGain())
    {
      replaydB = replayGainSettings.m_preAmp + rgInfo.Get(ReplayGain::ALBUM).Gain();
      if (rgInfo.Get(ReplayGain::ALBUM).HasPeak())
        peak = rgInfo.Get(ReplayGain::ALBUM).Peak();
    }
    else if (rgInfo.Get(ReplayGain::TRACK).HasGain())
    {
      replaydB = replayGainSettings.m_preAmp + rgInfo.Get(ReplayGain::TRACK).Gain();
      if (rgInfo.Get(ReplayGain::TRACK).HasPeak())
        peak = rgInfo.Get(ReplayGain::TRACK).Peak();
    }
  }
  else if (replayGainSettings.m_type == ReplayGain::TRACK)
  {
    if (rgInfo.Get(ReplayGain::TRACK).HasGain())
    {
      replaydB = replayGainSettings.m_preAmp + rgInfo.Get(ReplayGain::TRACK).Gain();
      if (rgInfo.Get(ReplayGain::TRACK).HasPeak())
        peak = rgInfo.Get(ReplayGain::TRACK).Peak();
    }
    else if (rgInfo.Get(ReplayGain::ALBUM).HasGain())
    {
      replaydB = replayGainSettings.m_preAmp + rgInfo.Get(ReplayGain::ALBUM).Gain();
      if (rgInfo.Get(ReplayGain::ALBUM).HasPeak())
        peak = rgInfo.Get(ReplayGain::ALBUM).Peak();
    }
  }
  // convert to a gain type
  float replaygain = std::pow(10.0f, replaydB * 0.05f);

  CLog::Log(LOGDEBUG,
            "AudioDecoder::GetReplayGain - Final Replaygain applied: {:f} ({:.2f} dB), "
            "Peak {:f}",
            replaygain, replaydB, peak);

  peakVal = peak;
  return replaygain;
}

int CAudioDecoder::GetStreamCount() const
{
  std::unique_lock lock(m_critSection);
  if (m_codec)
    return m_codec->GetStreamCount();
  return 0;
}

int CAudioDecoder::GetStreamIndex() const
{
  std::unique_lock lock(m_critSection);
  return m_streamIndex;
}

bool CAudioDecoder::IsUsable() const
{
  std::unique_lock lock(m_critSection);

  // A codec describing neither a rate nor a sample size has nothing to decode through - which is
  // what one left behind by a failed stream switch reports.
  return m_codec && m_codec->m_format.m_sampleRate != 0 && m_codec->m_bitsPerSample != 0;
}

bool CAudioDecoder::SetStream(int index)
{
  std::unique_lock lock(m_critSection);
  // VideoPlayerCodec is the only codec with selectable streams.
  auto* codec = dynamic_cast<VideoPlayerCodec*>(m_codec);
  if (!codec)
    return false;

  // Nothing has been touched yet, so what is playing can carry on
  const auto previous = codec->GetStreamId(m_streamIndex, true);
  const auto target = codec->GetStreamId(index, false);
  if (!previous || !target)
    return false;

  const AEAudioFormat format = codec->m_format;
  const int bits = codec->m_bitsPerSample;
  const int codedBits = codec->m_bitsPerCodedSample;
  const int64_t totalTime = codec->m_TotalTime;

  // Probing can replace the codec, including any borrowed packet.
  m_rawBuffer = nullptr;
  m_rawBufferSize = 0;
  const bool switched = codec->SetStream(index);
  if (!switched || codec->GetStreamId(index, true) != target || !CreatePcmBuffer())
  {
    // A failed probe already tries to restore the old stream. If we
    // rejected a successful probe, reopen it ourselves. PAPlayer will
    // keep the old output and index only if we can still feed both.
    const bool restored =
        !switched || (m_status != STATUS_NO_FILE &&
                      codec->GetStreamId(m_streamIndex, false) == previous &&
                      codec->SetStream(m_streamIndex));
    const auto& info = codec->m_format.m_streamInfo;
    if (!restored || codec->GetStreamId(m_streamIndex, true) != previous ||
        codec->m_bitsPerSample != bits || codec->m_bitsPerCodedSample != codedBits ||
        codec->m_format != format || info.m_pcmSource != format.m_streamInfo.m_pcmSource ||
        info.m_sampleRate != format.m_streamInfo.m_sampleRate ||
        info.m_dtsSamples != format.m_streamInfo.m_dtsSamples ||
        info.m_dtsPeriod != format.m_streamInfo.m_dtsPeriod ||
        (switched && !CreatePcmBuffer()))
      Destroy();
    else
      codec->m_TotalTime = totalTime;
    return false;
  }

  // Preserve the current cue duration on a live switch. At open the
  // preferred stream supplies its own duration before tag overrides.
  if (m_status != STATUS_NO_FILE)
    codec->m_TotalTime = totalTime;
  m_cue.Cancel();
  m_streamIndex = index;
  m_eof = false;
  if (m_status == STATUS_ENDING || m_status == STATUS_ENDED)
    m_status = STATUS_PLAYING;

  UpdateStartThreshold();
  return true;
}

void CAudioDecoder::GetStreamInfo(int index, AudioStreamInfo& info) const
{
  std::unique_lock lock(m_critSection);
  if (m_codec)
    m_codec->GetStreamInfo(index, info);
  else
    info.valid = false;
}
