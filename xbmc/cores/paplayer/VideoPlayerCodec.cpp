/*
 *  Copyright (C) 2005-2018 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "VideoPlayerCodec.h"

#include "ServiceBroker.h"
#include "cores/AudioEngine/Interfaces/AE.h"
#include "cores/AudioEngine/Utils/AEUtil.h"
#include "cores/AudioEngine/Utils/DownmixLevels.h"
#include "cores/VideoPlayer/DVDCodecs/DVDFactoryCodec.h"
#include "cores/VideoPlayer/DVDDemuxers/DVDDemuxFFmpeg.h"
#include "cores/VideoPlayer/DVDDemuxers/DVDDemuxUtils.h"
#include "cores/VideoPlayer/DVDDemuxers/DVDFactoryDemuxer.h"
#include "cores/VideoPlayer/DVDInputStreams/DVDFactoryInputStream.h"
#include "cores/VideoPlayer/DVDInputStreams/DVDInputStreamFile.h"
#include "cores/VideoPlayer/DVDStreamInfo.h"
#include "music/tags/TagLoaderTagLib.h"
#include "settings/Settings.h"
#include "settings/SettingsComponent.h"
#include "utils/AudioPlaybackTime.h"
#include "utils/StringUtils.h"
#include "utils/log.h"

#include <algorithm>
#include <climits>
#include <cmath>
#include <cstring>

extern "C"
{
#include <libavcodec/defs.h>
#include <libavutil/intreadwrite.h>
}

VideoPlayerCodec::VideoPlayerCodec() : m_processInfo(CProcessInfo::CreateInstance())
{
  m_CodecName = "VideoPlayer";
}

VideoPlayerCodec::~VideoPlayerCodec()
{
  DeInit();
}

AEAudioFormat VideoPlayerCodec::GetFormat()
{
  AEAudioFormat format;
  if (m_pAudioCodec)
  {
    format = m_pAudioCodec->GetFormat();
  }
  return format;
}

void VideoPlayerCodec::SetContentType(const std::string &strContent)
{
  m_strContentType = strContent;
  StringUtils::ToLower(m_strContentType);
}

void  VideoPlayerCodec::SetPassthroughStreamType(CAEStreamInfo::DataType streamType)
{
  m_srcFormat.m_streamInfo.m_type = streamType;
}

bool VideoPlayerCodec::Init(const CFileItem &file, unsigned int filecache)
{
  // take precaution if Init()ialized earlier
  if (m_bInited)
  {
    // keep things as is if Init() was done with known strFile
    if (m_strFileName == file.GetDynPath())
      return true;

    // got differing filename, so cleanup before starting over
    DeInit();
  }

  m_nDecodedLen = 0;

  CFileItem fileitem(file);
  fileitem.SetMimeType(m_strContentType);
  fileitem.SetMimeTypeForInternetFile();
  m_pInputStream = CDVDFactoryInputStream::CreateInputStream(NULL, fileitem);
  if (!m_pInputStream)
  {
    CLog::Log(LOGERROR, "{}: Error creating input stream for {}", __FUNCTION__, file.GetDynPath());
    return false;
  }

  // Hades: the player's flag, so that its close ends a read that waits for the source
  if (m_readAbort)
  {
    if (auto fileStream = std::dynamic_pointer_cast<CDVDInputStreamFile>(m_pInputStream))
      fileStream->SetReadAbort(m_readAbort);
  }

  //! @todo
  //! convey CFileItem::ContentLookup() into Open()
  if (!m_pInputStream->Open())
  {
    CLog::Log(LOGERROR, "{}: Error opening file {}", __FUNCTION__, file.GetDynPath());
    if (m_pInputStream.use_count() > 1)
      throw std::runtime_error("m_pInputStream reference count is greater than 1");
    m_pInputStream.reset();
    return false;
  }

  m_pDemuxer = NULL;

  try
  {
    m_pDemuxer = CDVDFactoryDemuxer::CreateDemuxer(m_pInputStream);
    if (!m_pDemuxer)
    {
      if (m_pInputStream.use_count() > 1)
        throw std::runtime_error("m_pInputStream reference count is greater than 1");
      m_pInputStream.reset();
      CLog::Log(LOGERROR, "{}: Error creating demuxer", __FUNCTION__);
      return false;
    }
  }
  catch(...)
  {
    CLog::Log(LOGERROR, "{}: Exception thrown when opening demuxer", __FUNCTION__);
    if (m_pDemuxer)
    {
      delete m_pDemuxer;
      m_pDemuxer = NULL;
    }
    return false;
  }

  CDemuxStream* pStream = NULL;
  m_nAudioStream = -1;
  for (auto stream : m_pDemuxer->GetStreams())
  {
    if (stream && stream->type == StreamType::AUDIO)
    {
      m_nAudioStream = stream->uniqueId;
      pStream = stream;
      break;
    }
  }

  if (m_nAudioStream == -1)
  {
    CLog::Log(LOGERROR, "{}: Could not find audio stream", __FUNCTION__);
    delete m_pDemuxer;
    m_pDemuxer = NULL;
    if (m_pInputStream.use_count() > 1)
      throw std::runtime_error("m_pInputStream reference count is greater than 1");
    m_pInputStream.reset();
    return false;
  }

  CDVDStreamInfo hint(*pStream, true);

  CAEStreamInfo::DataType ptStreamTye =
      GetPassthroughStreamType(hint.codec, hint.samplerate, hint.profile);
  m_pAudioCodec = CDVDFactoryCodec::CreateAudioCodec(hint, *m_processInfo, true, true, ptStreamTye);
  if (!m_pAudioCodec)
  {
    CLog::Log(LOGERROR, "{}: Could not create audio codec", __FUNCTION__);
    delete m_pDemuxer;
    m_pDemuxer = NULL;
    if (m_pInputStream.use_count() > 1)
      throw std::runtime_error("m_pInputStream reference count is greater than 1");
    m_pInputStream.reset();
    return false;
  }

  // Extract ReplayGain info
  // tagLoaderTagLib.Load will try to determine tag type by file extension, so set fallback by contentType
  std::string strFallbackFileExtension = "";
  if (m_strContentType == "audio/aacp" ||
      m_strContentType == "audio/aac")
    strFallbackFileExtension = "m4a";
  else if (m_strContentType == "audio/x-ms-wma")
    strFallbackFileExtension = "wma";
  else if (m_strContentType == "audio/x-ape" ||
           m_strContentType == "audio/ape")
    strFallbackFileExtension = "ape";
  CTagLoaderTagLib tagLoaderTagLib;
  tagLoaderTagLib.Load(file.GetDynPath(), m_tag, strFallbackFileExtension);

  if (!InitFormatFromStream(static_cast<CDemuxStreamAudio*>(pStream), true))
    return false;

  // Test seeking is supported (and rewind stream)
  m_bCanSeek = false;
  if (m_pInputStream->Seek(0, DVDSTREAM_SEEK_POSSIBLE))
  {
    if (Seek(1))
    {
      Seek(0);
      m_bCanSeek = true;
    }
    else
    {
      m_pInputStream->Seek(0, SEEK_SET);
      if (!m_pDemuxer->Reset())
        return false;
    }
  }

  // Without a usable test seek, the demuxer may still be at the start
  // after resetting. Let the first packet prove it, without another read.
  m_checkCueOrigin = !m_bCanSeek;
  m_strFileName = file.GetDynPath();
  m_bInited = true;

  return true;
}

bool VideoPlayerCodec::InitFormatFromStream(CDemuxStreamAudio* stream, bool allowFormatFallback)
{
  // A demuxer may rebuild its stream objects as it reads, so take what the probe below needs
  // rather than holding the pointer across the reads it makes
  const int64_t demuxerId = stream->demuxerId;
  const int uniqueId = stream->uniqueId;
  const int bitsPerCodedSample = stream->iBitsPerSample;
  m_seekCodec = stream->codec;

  // Reset format information
  m_srcFormat = {};
  m_format = {};
  m_channels = 0;
  m_bitsPerSample = 0;
  m_bitsPerCodedSample = 0;

  // The probe loop calls ReadPCM() (Hades: which only decodes while the converter is closed)
  m_converter.Close();

  // The probe has to consume whatever it reads, so a skip left over from an earlier seek must not
  // eat those packets. The caller seeks after us, which sets it again.
  m_skipToPts = DVD_NOPTS_VALUE;
  m_skipDecodedOutput = false;
  m_checkCueOrigin = false;
  m_seekCue = nullptr;

  // Decode up to 10 packets to let the codec describe its output.
  // The first frame decoded may not reflect true format (eg. a partial DTS frame decodes as the 48kHz
  // core while the frames after it carry the 96kHz extension). Keep reading until two consecutive
  // frames agree.
  //
  // On a stream change this reads from demuxer current position rather than from the
  // point we are about to seek to, so ffmpeg can log container parse errors here before the caller's Seek()
  // puts it back on a cluster boundary. They are expected and recovered from. Probing after the seek
  // would silence them, at the cost of a second seek to undo the packets the probe consumes.
  int nErrors = 0;
  bool stable = false;
  AEAudioFormat probed{};
  for (int nPacket = 0; nPacket < 10 && !stable; nPacket++)
  {
    uint8_t dummy[256];
    size_t nSize = 256;
    const int read = ReadPCM(dummy, nSize, &nSize);
    if (read == READ_ERROR)
      ++nErrors;
    else if (read == READ_EOF)
      break; // there is nothing left to describe the stream with

    const AEAudioFormat previous = probed;
    probed = m_pAudioCodec->GetFormat();

    stable = probed.m_channelLayout.Count() != 0 && probed.m_sampleRate != 0 &&
             probed.m_frameSize != 0 && probed.m_sampleRate == previous.m_sampleRate &&
             probed.m_channelLayout.Count() == previous.m_channelLayout.Count() &&
             probed.m_dataFormat == previous.m_dataFormat;

    // Force move to next frame
    m_nDecodedLen = 0;
  }
  if (nErrors >= 10)
  {
    CLog::Log(LOGDEBUG, "{}: Could not decode data", __FUNCTION__);
    return false;
  }

  if (!stable)
    CLog::Log(LOGDEBUG,
              "{}: Format of audio stream uniqueId={} did not settle, using {} Hz, {} channels",
              __FUNCTION__, uniqueId, probed.m_sampleRate, probed.m_channelLayout.Count());

  m_srcFormat = probed;
  m_format = m_srcFormat;
  m_channels = m_srcFormat.m_channelLayout.Count();
  m_bitsPerSample = CAEUtil::DataFormatToBits(m_srcFormat.m_dataFormat);
  m_bitsPerCodedSample = bitsPerCodedSample;

  if (m_channels == 0 || m_srcFormat.m_sampleRate == 0)
  {
    // Guessing only when opening the file
    if (!allowFormatFallback)
    {
      CLog::Log(LOGERROR, "{}: Could not determine the format of audio stream uniqueId={}",
                __FUNCTION__, uniqueId);
      return false;
    }

    if (m_channels == 0) // no data - just guess and hope for the best
    {
      m_srcFormat.m_channelLayout = CAEChannelInfo(AE_CH_LAYOUT_2_0);
      m_channels = m_srcFormat.m_channelLayout.Count();
    }

    if (m_srcFormat.m_sampleRate == 0)
      m_srcFormat.m_sampleRate = 44100;
  }

  m_format = m_srcFormat;

  // Update duration, bitrate and codec name for this stream
  m_TotalTime = m_pDemuxer->GetStreamLength();
  m_bitRate = m_pAudioCodec->GetBitRate();
  if (!m_bitRate && m_TotalTime)
    m_bitRate = (int)(((m_pInputStream->GetLength() * 1000) / m_TotalTime) * 8);

  m_CodecName = m_pDemuxer->GetStreamCodecName(demuxerId, m_nAudioStream);

  if (NeedConvert(m_srcFormat.m_dataFormat))
  {
    m_format.m_dataFormat = AE_FMT_FLOAT;
    m_bitsPerSample = CAEUtil::DataFormatToBits(m_format.m_dataFormat);
  }

  // Hades: every frame is converted by its own format (PcmFrameConverter.h). A stream whose frames
  // cannot be converted, or that gave none with a format of samples, fails here, as a format that
  // cannot be read does.
  if (m_srcFormat.m_dataFormat != AE_FMT_RAW)
  {
    const bool normalize = !CServiceBroker::GetSettingsComponent()->GetSettings()->GetBool(
        CSettings::SETTING_AUDIOOUTPUT_MAINTAINORIGINALVOLUME);
    if (!m_converter.Open(m_format, normalize) || !m_converter.Accepts(m_srcFormat))
    {
      CLog::Log(LOGERROR, "{}: audio stream uniqueId={} has no samples that can be read",
                __FUNCTION__, uniqueId);
      m_converter.Close();
      m_format = {};
      m_bitsPerSample = 0;
      return false;
    }
  }

  // Drop partial frame so ReadPCM() starts on a frame boundary
  m_nDecodedLen = 0;
  m_audioFrame = {};
  m_pAudioCodec->Reset();
  m_rawEnded = false;

  return true;
}

void VideoPlayerCodec::DeInit()
{
  if (m_pDemuxer != NULL)
  {
    delete m_pDemuxer;
    m_pDemuxer = NULL;
  }

  if (m_pInputStream.use_count() > 1)
    throw std::runtime_error("m_pInputStream reference count is greater than 1");
  m_pInputStream.reset();

  m_pAudioCodec.reset();

  m_converter.Close();

  // cleanup format information
  m_TotalTime = 0;
  m_bitsPerSample = 0;
  m_bitRate = 0;
  m_channels = 0;
  m_format.m_dataFormat = AE_FMT_INVALID;

  m_nDecodedLen = 0;

  m_strFileName = "";
  m_bInited = false;
}

bool VideoPlayerCodec::Seek(int64_t iSeekTime)
{
  // default to announce backwards seek if !m_pPacket to not make FFmpeg
  // skip mpeg audio frames at playback start
  bool seekback = true;

  m_checkCueOrigin = false;
  m_seekCue = nullptr;
  bool ret = m_pDemuxer->SeekTime((int)iSeekTime, seekback);
  m_pAudioCodec->Reset();
  m_rawEnded = false;
  m_converter.Reset();

  m_nDecodedLen = 0;

  // A container can generally only seek to a point at or before the time asked for - for matroska
  // the start of a cluster, which can be a second or more earlier. Decoding straight from there
  // replays audio the caller believes it is already past, and since the caller keeps counting from
  // the time it requested, so times drift.
  // Note where we were asked to be so ReadPCM() can drop the packets in between.
  m_skipToPts = ret ? DVD_MSEC_TO_TIME(iSeekTime) : DVD_NOPTS_VALUE;
  m_skipDecodedOutput = false;

  return ret;
}

void VideoPlayerCodec::PrepareCue(KODI::UTILS::AUDIO_TIME::CueCut& cut,
                                  KODI::UTILS::AUDIO_TIME::CueIndices indices,
                                  int64_t position,
                                  unsigned int capacity)
{
  const bool opening = m_checkCueOrigin && position == 0 && m_skipToPts == DVD_NOPTS_VALUE;
  m_checkCueOrigin = false;
  m_seekCue = nullptr;
  cut.Cancel();
  if ((!opening && m_skipToPts != DVD_MSEC_TO_TIME(position)) ||
      (m_seekCodec != AV_CODEC_ID_FLAC && m_seekCodec != AV_CODEC_ID_WAVPACK))
    return;

  if (cut.Begin(indices, position, m_format.m_sampleRate, (m_bitsPerSample / 8) * m_channels,
                capacity))
    m_seekCue = &cut;
}

bool VideoPlayerCodec::PacketIsBeforeSeek(const DemuxPacket& packet)
{
  if (m_skipToPts == DVD_NOPTS_VALUE)
    return false;

  const double pts = packet.pts != DVD_NOPTS_VALUE ? packet.pts : packet.dts;
  if (pts == DVD_NOPTS_VALUE)
  {
    // Nothing to compare against, so hand the packet over and stop trying for this seek
    m_skipToPts = DVD_NOPTS_VALUE;
    return false;
  }

  // Keep the packet the requested time falls in, and any that starts at or after it.
  if (pts >= m_skipToPts || pts + packet.duration > m_skipToPts)
  {
    m_skipToPts = DVD_NOPTS_VALUE;
    return false;
  }

  return true;
}

// WavPack may also carry DSD or hybrid data. For PCM require the first
// block's own sample index and count to agree with the packet clock.
// A container may supply a synthetic header with a zero block index.
static bool IsWavPackPCM(const DemuxPacket& packet, double start, unsigned int rate)
{
  const auto* data = packet.pData;
  if (!data || packet.iSize < 32 || std::memcmp(data, "wvpk", 4) != 0)
    return false;

  constexpr uint32_t initial = 1u << 11;
  constexpr uint32_t hybrid = 1u << 3;
  constexpr uint32_t dsd = 1u << 31;
  const uint32_t flags = AV_RL32(data + 24);
  if ((flags & (initial | hybrid | dsd)) != initial || data[10] != 0)
    return false;

  return std::round(start / DVD_TIME_BASE * rate) == AV_RL32(data + 16) &&
         std::round(packet.duration / DVD_TIME_BASE * rate) == AV_RL32(data + 20);
}

// Only trim a complete frame whose packet starts on the sample clock
// and describes exactly that many samples. A coarse container clock or
// a change of rate cannot establish this.
static size_t LosslessSeekPrefix(double target,
                                 double start,
                                 double duration,
                                 unsigned int rate,
                                 unsigned int samples)
{
  if (!rate || !samples || !(start >= 0 && start < target && target <= DVD_MSEC_TO_TIME(INT_MAX)))
    return 0;

  const double first = start / DVD_TIME_BASE * rate;
  const double nearest = std::round(first);
  const double count = duration / DVD_TIME_BASE * rate;
  constexpr double tolerance = 0.0001; // Fraction of a sample for timestamp roundoff.
  if (!(std::abs(first - nearest) <= tolerance && std::abs(count - samples) <= tolerance))
    return 0;

  // Use the same whole-frame boundary as the CUE interval. At 44.1 kHz
  // a millisecond need not fall on a sample.
  const auto wanted = ::KODI::UTILS::AUDIO_TIME::WholeFrames(DVD_TIME_TO_MSEC(target), rate);
  const double skip = static_cast<double>(wanted) - nearest;
  return skip > 0 && skip <= samples ? static_cast<size_t>(skip) : 0;
}

int VideoPlayerCodec::ReadPCM(uint8_t* pBuffer, size_t size, size_t* actualsize)
{
  if (m_nDecodedLen == 0)
  {
    size_t prefix = 0;
    double start = DVD_NOPTS_VALUE;
    double duration = 0;
    m_pAudioCodec->GetData(m_audioFrame);

    if (!m_audioFrame.nb_frames)
    {
      DemuxPacket* pPacket = nullptr;
      do
      {
        if (pPacket)
          CDVDDemuxUtils::FreeDemuxPacket(pPacket);
        pPacket = m_pDemuxer->Read();
      } while (pPacket && pPacket->iStreamId != m_nAudioStream);

      if (!pPacket)
      {
        return READ_EOF;
      }

      const double target = m_skipToPts;
      m_skipDecodedOutput = PacketIsBeforeSeek(*pPacket);
      const bool checkPacket = target != DVD_NOPTS_VALUE || m_seekCue;
      if (checkPacket && !m_skipDecodedOutput && !pPacket->iSideDataElems)
      {
        const double pts = pPacket->pts != DVD_NOPTS_VALUE ? pPacket->pts : pPacket->dts;
        if (m_seekCodec == AV_CODEC_ID_FLAC ||
            (m_seekCodec == AV_CODEC_ID_WAVPACK &&
             IsWavPackPCM(*pPacket, pts, m_format.m_sampleRate)))
        {
          start = pts;
          duration = pPacket->duration;
        }
      }

      pPacket->pts = DVD_NOPTS_VALUE;
      pPacket->dts = DVD_NOPTS_VALUE;

      int ret = m_pAudioCodec->AddData(*pPacket);
      CDVDDemuxUtils::FreeDemuxPacket(pPacket);
      if (ret < 0)
      {
        return READ_ERROR;
      }

      m_pAudioCodec->GetData(m_audioFrame);
      if (start != DVD_NOPTS_VALUE && m_audioFrame.nb_frames &&
          m_audioFrame.format.m_sampleRate == m_format.m_sampleRate)
      {
        prefix = LosslessSeekPrefix(target, start, duration, m_format.m_sampleRate,
                                    m_audioFrame.nb_frames);
      }
    }

    if (m_audioFrame.nb_frames && m_skipDecodedOutput)
    {
      // Audio from before the seek is decoded rather than skipped, so that a codec carrying state
      // from one frame to the next has it, and dropped here instead. A codec that needs more than
      // one packet to produce anything relies on returning without data, so do the same.
      m_audioFrame = {};
      *actualsize = 0;
      return READ_SUCCESS;
    }

    // Hades: the levels of a downmix of this frame (DownmixLevels.h), for the converter and the
    // engine (GetDownmixLevels())
    {
      const auto settings = CServiceBroker::GetSettingsComponent()->GetSettings();
      m_hasDownmixLevels = KODI::AE::DOWNMIX::MusicLevels(
          m_audioFrame.hasDownmix, m_audioFrame.centerMixLevel, m_audioFrame.surroundMixLevel,
          settings->GetBool(CSettings::SETTING_AUDIOOUTPUT_HADESDOWNMIXLEVELS),
          settings->GetNumber(CSettings::SETTING_AUDIOOUTPUT_HADESCENTRELEVEL), m_downmixCentre,
          m_downmixSurround);
      if (!m_hasDownmixLevels)
        m_downmixCentre = m_downmixSurround = M_SQRT1_2;
      if (m_hasDownmixLevels &&
          (m_downmixCentre != m_downmixCentreSaid || m_downmixSurround != m_downmixSurroundSaid))
      {
        m_downmixCentreSaid = m_downmixCentre;
        m_downmixSurroundSaid = m_downmixSurround;
        CLog::Log(LOGINFO,
                  "VideoPlayerCodec: in a downmix of this track, the centre is mixed at {:.1f} dB "
                  "and the surround channels at {:.1f} dB ({})",
                  20 * std::log10(m_downmixCentre),
                  m_downmixSurround > 0 ? 20 * std::log10(m_downmixSurround)
                                        : -std::numeric_limits<double>::infinity(),
                  m_audioFrame.hasDownmix ? "the levels of the track, and the setting of the centre"
                                          : "the setting of the centre");
      }
      m_converter.SetDownmixLevels(m_downmixCentre, m_downmixSurround);
    }
    // Hades: the whole frame, by its own format, as samples of m_format
    m_converter.Convert(m_audioFrame, m_decoded, m_nDecodedLen);
    if (m_seekCue && !m_seekCue->Inspect(start, duration, m_audioFrame.format.m_sampleRate,
                                         m_audioFrame.nb_frames, m_decoded ? m_nDecodedLen : 0,
                                         prefix))
      m_seekCue = nullptr;
    if (prefix && m_decoded && m_nDecodedLen)
    {
      const size_t stride = static_cast<size_t>(m_bitsPerSample / 8) * m_channels;
      if (stride && m_nDecodedLen == stride * m_audioFrame.nb_frames)
      {
        m_decoded += prefix * stride;
        m_nDecodedLen -= prefix * stride;
      }
    }
  }

  *actualsize = std::min(size, m_nDecodedLen);
  if (*actualsize > 0)
  {
    memcpy(pBuffer, m_decoded, *actualsize);
    m_decoded += *actualsize;
    m_nDecodedLen -= *actualsize;
  }

  return READ_SUCCESS;
}

int VideoPlayerCodec::ReadRaw(uint8_t** pBuffer, int* bufferSize)
{
  m_nDecodedLen = 0;
  *pBuffer = nullptr;
  *bufferSize = 0;

  // One demuxer packet can contain several complete bursts. Return the next
  // one before asking for more input, even after the last packet.
  m_pAudioCodec->GetData(m_audioFrame);
  if (!m_audioFrame.nb_frames)
  {
    if (m_rawEnded)
      return READ_EOF;

    DemuxPacket* packet = nullptr;
    do
    {
      if (packet)
        CDVDDemuxUtils::FreeDemuxPacket(packet);
      packet = m_pDemuxer->Read();
      if (packet && packet->iStreamId == -1 && !packet->m_inputDropped && !packet->iSize)
      {
        // FFmpeg would like a retry. Yield to the player instead of waiting
        // for another read with its stream lock held.
        CDVDDemuxUtils::FreeDemuxPacket(packet);
        return READ_SUCCESS;
      }
    } while (packet && (packet->iStreamId != m_nAudioStream || PacketIsBeforeSeek(*packet)));

    if (packet)
    {
      packet->pts = DVD_NOPTS_VALUE;
      packet->dts = DVD_NOPTS_VALUE;
      const bool accepted = m_pAudioCodec->AddData(*packet);
      CDVDDemuxUtils::FreeDemuxPacket(packet);
      if (!accepted)
        return READ_ERROR;
    }
    else
    {
      // A null packet alone can also mean a read error. Only a confirmed
      // end may finish an incomplete MAT burst or the final sync frame.
      if ((m_readAbort && *m_readAbort) || m_pInputStream->Aborted())
        return READ_EOF;
      auto* ffmpeg = dynamic_cast<CDVDDemuxFFmpeg*>(m_pDemuxer);
      if (!(ffmpeg ? ffmpeg->ReadEnded() : m_pInputStream->IsEOF()))
        return READ_EOF;
      m_rawEnded = true;
      m_pAudioCodec->EndOfStream();
    }
    m_pAudioCodec->GetData(m_audioFrame);
    if (!m_audioFrame.nb_frames)
      return m_rawEnded ? READ_EOF : READ_SUCCESS;
  }

  *bufferSize = m_audioFrame.nb_frames;
  *pBuffer = m_audioFrame.data[0];
  return READ_SUCCESS;
}

bool VideoPlayerCodec::CanInit()
{
  return true;
}

bool VideoPlayerCodec::CanSeek()
{
  return m_bCanSeek;
}

bool VideoPlayerCodec::NeedConvert(AEDataFormat fmt)
{
  if (fmt == AE_FMT_RAW)
    return false;

  switch(fmt)
  {
    case AE_FMT_U8:
    case AE_FMT_S16NE:
    case AE_FMT_S32NE:
    case AE_FMT_FLOAT:
    case AE_FMT_DOUBLE:
      return false;
    default:
      return true;
  }
}

CAEStreamInfo::DataType VideoPlayerCodec::GetPassthroughStreamType(AVCodecID codecId,
                                                                   int samplerate,
                                                                   int profile)
{
  AEAudioFormat format;
  format.m_dataFormat = AE_FMT_RAW;
  format.m_sampleRate = samplerate;
  format.m_streamInfo.m_type = CAEStreamInfo::DataType::STREAM_TYPE_NULL;
  switch (codecId)
  {
    case AV_CODEC_ID_AC3:
      format.m_streamInfo.m_type = CAEStreamInfo::STREAM_TYPE_AC3;
      format.m_streamInfo.m_sampleRate = samplerate;
      break;

    case AV_CODEC_ID_EAC3:
      format.m_streamInfo.m_type = CAEStreamInfo::STREAM_TYPE_EAC3;
      format.m_streamInfo.m_sampleRate = samplerate;
      break;

    case AV_CODEC_ID_DTS:
      if (profile == AV_PROFILE_DTS_HD_HRA)
        format.m_streamInfo.m_type = CAEStreamInfo::STREAM_TYPE_DTSHD;
      else if (profile == AV_PROFILE_DTS_HD_MA || profile == AV_PROFILE_DTS_HD_MA_X ||
               profile == AV_PROFILE_DTS_HD_MA_X_IMAX)
        format.m_streamInfo.m_type = CAEStreamInfo::STREAM_TYPE_DTSHD_MA;
      else
        format.m_streamInfo.m_type = CAEStreamInfo::STREAM_TYPE_DTSHD_CORE;
      format.m_streamInfo.m_sampleRate = samplerate;
      break;

    case AV_CODEC_ID_TRUEHD:
      format.m_streamInfo.m_type = CAEStreamInfo::STREAM_TYPE_TRUEHD;
      format.m_streamInfo.m_sampleRate = samplerate;
      break;

    default:
      format.m_streamInfo.m_type = CAEStreamInfo::STREAM_TYPE_NULL;
  }

  bool supports = CServiceBroker::GetActiveAE()->SupportsRaw(format);

  if (!supports && codecId == AV_CODEC_ID_DTS &&
      format.m_streamInfo.m_type != CAEStreamInfo::STREAM_TYPE_DTSHD_CORE &&
      CServiceBroker::GetActiveAE()->UsesDtsCoreFallback())
  {
    format.m_streamInfo.m_type = CAEStreamInfo::STREAM_TYPE_DTSHD_CORE;
    supports = CServiceBroker::GetActiveAE()->SupportsRaw(format);
  }

  if (supports)
    return format.m_streamInfo.m_type;
  else
    return CAEStreamInfo::DataType::STREAM_TYPE_NULL;
}

CDemuxStreamAudio* VideoPlayerCodec::GetAudioStream(int uniqueId) const
{
  const std::vector<CDemuxStreamAudio*> audioStreams = GetAudioStreams();
  const auto it = std::ranges::find_if(audioStreams, [uniqueId](const CDemuxStreamAudio* stream)
                                       { return stream->uniqueId == uniqueId; });
  return it != audioStreams.end() ? *it : nullptr;
}

std::vector<CDemuxStreamAudio*> VideoPlayerCodec::GetAudioStreams() const
{
  std::vector<CDemuxStreamAudio*> audioStreams;
  if (!m_pDemuxer)
    return audioStreams;

  for (auto* stream : m_pDemuxer->GetStreams())
  {
    if (stream && stream->type == StreamType::AUDIO)
      audioStreams.push_back(static_cast<CDemuxStreamAudio*>(stream));
  }
  return audioStreams;
}

int VideoPlayerCodec::GetStreamCount() const
{
  return static_cast<int>(GetAudioStreams().size());
}

bool VideoPlayerCodec::GetDownmixLevels(double& centre, double& surround) const
{
  if (!m_hasDownmixLevels)
    return false;
  centre = m_downmixCentre;
  surround = m_downmixSurround;
  return true;
}

void VideoPlayerCodec::GetStreamInfo(int index, AudioStreamInfo& info) const
{
  auto audioStreams = GetAudioStreams();
  if (index < 0 || index >= static_cast<int>(audioStreams.size()))
  {
    info.valid = false;
    return;
  }

  CDemuxStreamAudio* stream = audioStreams[index];
  info.valid = true;
  info.language = stream->language;
  info.name = stream->GetStreamName();
  info.codecName = stream->codecName;
  info.codecDesc = stream->GetStreamType();
  info.channels = stream->iChannels;
  info.samplerate = stream->iSampleRate;
  info.bitspersample = stream->iBitsPerSample;
  info.bitrate = stream->iBitRate;
  info.flags = stream->flags;
}

std::optional<std::pair<int64_t, int>> VideoPlayerCodec::GetStreamId(int index,
                                                                    bool requireSelected) const
{
  const auto streams = GetAudioStreams();
  if (index < 0 || index >= static_cast<int>(streams.size()))
    return std::nullopt;

  // The packet reader selects by uniqueId alone. A duplicate would
  // make it impossible to tell which stream we are decoding.
  const auto* selected = streams[index];
  if ((requireSelected && selected->uniqueId != m_nAudioStream) ||
      std::ranges::count(streams, selected->uniqueId, &CDemuxStreamAudio::uniqueId) != 1)
    return std::nullopt;
  return std::pair{selected->demuxerId, selected->uniqueId};
}

bool VideoPlayerCodec::SetStream(int index)
{
  const std::vector<CDemuxStreamAudio*> audioStreams = GetAudioStreams();
  if (index < 0 || index >= static_cast<int>(audioStreams.size()))
  {
    CLog::Log(LOGERROR, "{}: Invalid audio stream index {}", __FUNCTION__, index);
    return false;
  }

  CDemuxStreamAudio* newStream = audioStreams[index];
  if (newStream->uniqueId == m_nAudioStream)
    return true;

  // Remember the current stream so we can fall back to it if the switch goes bad
  CDemuxStreamAudio* oldStream = nullptr;
  for (auto* stream : audioStreams)
  {
    if (stream->uniqueId == m_nAudioStream)
    {
      oldStream = stream;
      break;
    }
  }

  const int newUniqueId = newStream->uniqueId;
  const int oldUniqueId = m_nAudioStream;

  const SwitchResult result = SwitchToStream(newStream, oldStream);
  if (result == SwitchResult::NOT_STARTED)
    return false;

  if (result == SwitchResult::FAILED)
  {
    // The codec has already been destroyed, so try and restore. The switch may have rebuilt the
    // stream objects, so take them again rather than reusing the pointers from before.
    CDemuxStreamAudio* const restoreStream = GetAudioStream(oldUniqueId);
    if (restoreStream &&
        SwitchToStream(restoreStream, GetAudioStream(newUniqueId)) == SwitchResult::OK)
      CLog::Log(LOGWARNING, "{}: Restored audio stream uniqueId={} after a failed switch",
                __FUNCTION__, oldUniqueId);
    else
      CLog::Log(LOGERROR, "{}: Audio codec left unusable after a failed switch", __FUNCTION__);

    return false;
  }

  CLog::Log(LOGDEBUG, "{}: Switched to audio stream {} (uniqueId={})", __FUNCTION__, index,
            m_nAudioStream);
  return true;
}

VideoPlayerCodec::SwitchResult VideoPlayerCodec::SwitchToStream(CDemuxStreamAudio* newStream,
                                                                CDemuxStreamAudio* oldStream)
{
  const int64_t demuxerId = newStream->demuxerId;
  const int uniqueId = newStream->uniqueId;
  const bool hasOldStream = oldStream != nullptr;
  const int64_t oldDemuxerId = hasOldStream ? oldStream->demuxerId : 0;
  const int oldUniqueId = hasOldStream ? oldStream->uniqueId : -1;

  // Open the stream before describing it. A demuxer is free to complete or correct a stream's
  // properties as it opens it, and to rebuild the stream object while doing so.
  m_pDemuxer->EnableStream(demuxerId, uniqueId, true);
  m_pDemuxer->OpenStream(demuxerId, uniqueId);
  newStream = GetAudioStream(uniqueId);

  // Build the codec before anything else is disturbed, so that failure leaves the stream that
  // is playing untouched
  std::unique_ptr<CDVDAudioCodec> codec;
  if (newStream)
  {
    CDVDStreamInfo hint(*newStream, true);
    const CAEStreamInfo::DataType ptStreamType =
        GetPassthroughStreamType(hint.codec, hint.samplerate, hint.profile);

    codec = CDVDFactoryCodec::CreateAudioCodec(hint, *m_processInfo, true, true, ptStreamType);
  }

  if (!codec)
  {
    CLog::Log(LOGERROR, "{}: Could not create audio codec for stream uniqueId={}", __FUNCTION__,
              uniqueId);
    if (uniqueId != m_nAudioStream)
      m_pDemuxer->EnableStream(demuxerId, uniqueId, false);
    return SwitchResult::NOT_STARTED;
  }

  // Past this point we are committed to the new stream

  if (hasOldStream)
    m_pDemuxer->EnableStream(oldDemuxerId, oldUniqueId, false);

  m_nAudioStream = uniqueId;

  // m_audioFrame borrows buffers owned by the codec, so it must be dropped first
  m_nDecodedLen = 0;
  m_audioFrame = {};
  m_pAudioCodec = std::move(codec);

  m_pDemuxer->Flush();

  return InitFormatFromStream(newStream, false) ? SwitchResult::OK : SwitchResult::FAILED;
}
