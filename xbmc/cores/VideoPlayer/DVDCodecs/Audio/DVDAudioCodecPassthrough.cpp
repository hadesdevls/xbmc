/*
 *  Copyright (C) 2010-2018 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "DVDAudioCodecPassthrough.h"

#include "DVDCodecs/DVDCodecs.h"
#include "DVDStreamInfo.h"
#include "ServiceBroker.h"
#include "cores/AudioEngine/Utils/PackerMAT.h"
#include "cores/DataCacheCore.h"
#include "settings/Settings.h"
#include "settings/SettingsComponent.h"
#include "utils/log.h"

#include <algorithm>
#include <cstring>
#include <limits>

extern "C"
{
#include <libavcodec/avcodec.h>
}

namespace
{
constexpr auto TRUEHD_BUF_SIZE = 61440;
}

CDVDAudioCodecPassthrough::CDVDAudioCodecPassthrough(CProcessInfo &processInfo, CAEStreamInfo::DataType streamType) :
  CDVDAudioCodec(processInfo)
{
  m_isDTS = streamType == CAEStreamInfo::STREAM_TYPE_DTSHD_CORE ||
            streamType == CAEStreamInfo::STREAM_TYPE_DTSHD ||
            streamType == CAEStreamInfo::STREAM_TYPE_DTSHD_MA;
  if (streamType == CAEStreamInfo::STREAM_TYPE_EAC3 || m_isDTS)
    m_packetTimes.emplace();
  m_format.m_streamInfo.m_type = streamType;
  m_deviceIsRAW = processInfo.WantsRawPassthrough();

  if (m_format.m_streamInfo.m_type == CAEStreamInfo::STREAM_TYPE_TRUEHD)
  {
    m_trueHDBuffer.resize(TRUEHD_BUF_SIZE);

    if (!m_deviceIsRAW)
      m_packerMAT = std::make_unique<CPackerMAT>();
  }
}

CDVDAudioCodecPassthrough::~CDVDAudioCodecPassthrough(void)
{
  Dispose();
}

bool CDVDAudioCodecPassthrough::Open(CDVDStreamInfo &hints, CDVDCodecOptions &options)
{
  m_knownDTSCore = hints.codec == AV_CODEC_ID_DTS &&
                   (hints.profile == AV_PROFILE_DTS || hints.profile == AV_PROFILE_DTS_ES ||
                    hints.profile == AV_PROFILE_DTS_96_24);
  m_parser.SetCoreOnly(false);
  m_parser.SetDTSHDMA(m_format.m_streamInfo.m_type == CAEStreamInfo::STREAM_TYPE_DTSHD_MA);
  // After a seek, TrueHD data can contain bytes that pass as an E-AC3 header.
  m_parser.SetExpectedType(m_format.m_streamInfo.m_type);
  switch (m_format.m_streamInfo.m_type)
  {
    case CAEStreamInfo::STREAM_TYPE_AC3:
      m_codecName = "pt-ac3";
      break;

    case CAEStreamInfo::STREAM_TYPE_EAC3:
      m_codecName = "pt-eac3";
      break;

    case CAEStreamInfo::STREAM_TYPE_DTSHD_MA:
      m_codecName = "pt-dtshd";
      break;

    case CAEStreamInfo::STREAM_TYPE_DTSHD:
      m_codecName = "pt-dtshd";
      break;

    case CAEStreamInfo::STREAM_TYPE_DTSHD_CORE:
      m_codecName = "pt-dts";
      m_parser.SetCoreOnly(true);
      break;

    case CAEStreamInfo::STREAM_TYPE_TRUEHD:
      m_codecName = "pt-truehd";
      CLog::LogF(LOGDEBUG, "passthrough output device is {}", m_deviceIsRAW ? "RAW" : "IEC");
      break;

    default:
      return false;
  }

  // Hades: a new stream for the dialogue normalisation (DialnormOverride.h); its demuxer's profile
  // says whether it is E-AC-3 with Dolby Atmos
  m_dialnorm.Reset();
  m_dialnorm.SetAtmos(hints.codec == AV_CODEC_ID_EAC3 &&
                      hints.profile == AV_PROFILE_EAC3_DDP_ATMOS);
  m_dialnormOn.reset();

  m_dataSize = 0;
  m_bufferSize = 0;
  m_backlogSize = 0;
  m_currentPts = DVD_NOPTS_VALUE;
  m_nextPts = DVD_NOPTS_VALUE;
  m_trueHDTimes.Reset();
  m_parsedBytes = 0;
  m_dtsEnded = false;
  m_matEnded = false;
  if (m_packetTimes)
    m_packetTimes->clear();
  m_trueHDPts = DVD_NOPTS_VALUE;
  m_extendingEAC3 = false;
  m_shortUnitSize = 0;
  m_eac3Burst.Reset();
  return true;
}

void CDVDAudioCodecPassthrough::Dispose()
{
  DialnormSummary();
  m_extendingEAC3 = false;
  m_shortUnitSize = 0;

  if (m_buffer)
  {
    delete[] m_buffer;
    m_buffer = NULL;
  }

  free(m_backlogBuffer);
  m_backlogBuffer = nullptr;
  m_backlogBufferSize = 0;

  m_bufferSize = 0;
}

void CDVDAudioCodecPassthrough::SetNextPacket(const DemuxPacket* next)
{
  if (m_packetTimes && !m_isDTS && !m_backlogSize)
    m_parser.SetNextAC3(next && next->iSize > 0
                           ? CAEStreamParser::NextAC3Header(next->pData, next->iSize)
                           : CAEStreamParser::NextAC3::UNKNOWN);
}

void CDVDAudioCodecPassthrough::EndOfStream()
{
  if (m_isDTS)
    m_dtsEnded = true;
  else if (m_packerMAT)
    m_matEnded = true;
  else if (m_shortUnitSize || m_extendingEAC3)
    Reset(); // This incomplete burst cannot produce any output.
  else if (m_packetTimes)
    m_parser.SetNextAC3(CAEStreamParser::NextAC3::INDEPENDENT);
}

bool CDVDAudioCodecPassthrough::AddData(const DemuxPacket &packet)
{
  // A priority message may have interrupted GetData. Ask the player to
  // retry after draining the old packet instead of overwriting its output.
  if ((m_packetTimes || m_packerMAT) && packet.pData && (m_dataSize || m_backlogSize))
    return false;
  if (m_packerMAT && (m_packerMAT->HasOutput() || (packet.pData && m_matEnded)))
    return false;

  if (m_packetTimes && !m_isDTS)
  {
    if (packet.m_inputDropped)
    {
      if (m_dataSize || m_backlogSize)
        return false;
      return FinishEAC3Source();
    }
    if (packet.pData && packet.iSize > 0)
    {
      const PacketSource source{packet.demuxerId, packet.iStreamId, packet.iGroupId};
      if (source != m_eac3Source) [[unlikely]]
      {
        if (m_parsedBytes && !FinishEAC3Source())
          return false;
        m_eac3Source = source;
      }
    }
  }

  if (m_shortUnitSize) [[unlikely]]
  {
    if (!packet.pData || packet.iSize <= 0)
      return true;

    // Leave the complete short unit in the output buffer until the next
    // header is known. Only a possible continuation needs another copy.
    const auto size = m_shortUnitSize;
    m_shortUnitSize = 0;
    const auto next = CAEStreamParser::NextAC3Header(packet.pData, packet.iSize);
    if ((next != CAEStreamParser::NextAC3::DEPENDENT && next != CAEStreamParser::NextAC3::PARTIAL) ||
        !m_parser.ExtendEAC3(m_buffer, size))
    {
      m_dataSize = size;
      if (!TakeParsedUnit() || m_dataSize)
        return false;
    }
    else
      m_extendingEAC3 = true;
  }

  if (m_backlogSize)
  {
    m_dataSize = m_bufferSize;
    unsigned int consumed = m_parser.AddData(m_backlogBuffer, m_backlogSize, &m_buffer, &m_dataSize);
    m_bufferSize = std::max(m_bufferSize, m_dataSize);
    m_parsedBytes += consumed;
    if (consumed != m_backlogSize)
    {
      memmove(m_backlogBuffer, m_backlogBuffer+consumed, m_backlogSize-consumed);
    }
    m_backlogSize -= consumed;
  }

  unsigned char *pData(const_cast<uint8_t*>(packet.pData));
  int iSize(packet.iSize);

  if (pData && iSize > 0 && !m_trueHDBuffer.empty())
    m_trueHDTimes.AddPacket(iSize, packet.pts != DVD_NOPTS_VALUE
                                       ? std::optional<double>(packet.pts / DVD_TIME_BASE)
                                       : std::nullopt);

  if (m_packetTimes && pData && iSize > 0)
  {
    m_dtsEnded = false;
    // A partial header can belong to the next unit while the previous
    // one is still buffered. Keep the packet containing each start.
    auto& packets = *m_packetTimes;
    const uint64_t oldest = m_parsedBytes - m_parser.GetBufferSize();
    const PacketTime stamp{m_parsedBytes + m_backlogSize, packet.pts};
    while (packets.size() > 1 && packets[1].start <= oldest)
      packets.pop_front();
    if (oldest == stamp.start && !packets.empty())
      packets.front() = stamp;
    else
      packets.push_back(stamp);
  }
  else if (pData)
  {
    if (m_currentPts == DVD_NOPTS_VALUE)
    {
      if (m_nextPts != DVD_NOPTS_VALUE)
      {
        m_currentPts = m_nextPts;
        m_nextPts = packet.pts;
      }
      else if (packet.pts != DVD_NOPTS_VALUE)
      {
        m_currentPts = packet.pts;
      }
    }
    else
    {
      m_nextPts = packet.pts;
    }
  }

  if (pData && !m_backlogSize)
  {
    if (iSize <= 0)
      return true;

    m_dataSize = m_bufferSize;
    int used = m_parser.AddData(pData, iSize, &m_buffer, &m_dataSize);
    m_bufferSize = std::max(m_bufferSize, m_dataSize);
    m_parsedBytes += used;

    // Hades: kept where the buffer can hold it (ReserveBacklog())
    if (used != iSize && ReserveBacklog(static_cast<std::size_t>(iSize - used)))
    {
      m_backlogSize = iSize - used;
      memcpy(m_backlogBuffer, pData + used, m_backlogSize);
    }
  }
  else if (pData && iSize > 0 &&
           ReserveBacklog(static_cast<std::size_t>(m_backlogSize) + static_cast<std::size_t>(iSize)))
  {
    memcpy(m_backlogBuffer + m_backlogSize, pData, iSize);
    m_backlogSize += iSize;
  }

  if ((m_packetTimes || m_packerMAT) && !pData && !m_dataSize && !m_backlogSize &&
      m_parser.GetBufferSize() >= 8)
  {
    // The remaining bytes of a large packet must precede the end marker.
    if (m_dtsEnded)
      m_parser.FinishDTS(m_knownDTSCore);
    m_dataSize = m_bufferSize;
    m_parser.AddData(nullptr, 0, &m_buffer, &m_dataSize);
    m_bufferSize = std::max(m_bufferSize, m_dataSize);
  }

  if (!m_dataSize)
    return true;

  m_extendingEAC3 = false;
  // At an empty queue another dependent can still arrive. Keep the
  // original bytes and timestamp together for dialnorm, but never wait
  // for more input if this unit could complete the six-block burst.
  if (m_parser.CanExtendEAC3() && !m_backlogSize &&
      m_eac3Burst.NeedsAnotherFrame(m_parser.GetEAC3BlocksDiv())) [[unlikely]]
  {
    m_shortUnitSize = m_dataSize;
    m_dataSize = 0;
    return true;
  }

  return TakeParsedUnit();
}

bool CDVDAudioCodecPassthrough::FinishEAC3Source()
{
  // The new lookahead cannot describe the end of the previous stream.
  // A final independent frame may complete a burst. Offer it before
  // accepting the new packet and keep the new hint for its retry.
  const auto following = m_parser.FollowingAC3();
  m_parser.SetNextAC3(CAEStreamParser::NextAC3::INDEPENDENT);
  while (m_parser.GetBufferSize() >= 8)
  {
    const auto before = m_parser.GetBufferSize();
    m_dataSize = m_bufferSize;
    m_parser.AddData(nullptr, 0, &m_buffer, &m_dataSize);
    m_bufferSize = std::max(m_bufferSize, m_dataSize);
    if (m_dataSize && (!TakeParsedUnit() || m_dataSize))
    {
      m_parser.SetNextAC3(following);
      return false;
    }
    if (m_parser.GetBufferSize() >= before)
      break;
  }
  Reset();
  m_parser.SetNextAC3(following);
  return true;
}

bool CDVDAudioCodecPassthrough::TakeParsedUnit()
{
  if (m_packetTimes)
  {
    const auto& info = m_parser.GetStreamInfo();
    const unsigned int consumed =
        info.m_type == CAEStreamInfo::STREAM_TYPE_DTSHD_CORE ? info.m_frameSize : m_dataSize;
    const uint64_t start = m_parsedBytes - m_parser.GetBufferSize() - consumed;
    auto& packets = *m_packetTimes;
    while (packets.size() > 1 && packets[1].start <= start)
      packets.pop_front();
    m_currentPts = DVD_NOPTS_VALUE;
    if (!packets.empty() && packets.front().start <= start)
    {
      m_currentPts = packets.front().pts;
      packets.front().pts = DVD_NOPTS_VALUE;
    }
  }
  Dialnorm();

  m_format.m_dataFormat = AE_FMT_RAW;
  m_format.m_streamInfo = m_parser.GetStreamInfo();
  if (m_format.m_streamInfo.m_type == CAEStreamInfo::STREAM_TYPE_DTSHD_CORE)
    m_format.m_streamInfo.m_frameSize = m_dataSize;
  m_format.m_sampleRate = m_parser.GetSampleRate();
  m_format.m_frameSize = 1;
  // Every passthrough channel is raw. Only the count can change.
  const auto channels = m_parser.GetChannels();
  if (m_format.m_channelLayout.Count() != channels)
  {
    m_format.m_channelLayout.Reset();
    for (unsigned int i = 0; i < channels; ++i)
      m_format.m_channelLayout += AE_CH_RAW;
  }

  if (m_format.m_streamInfo.m_type == CAEStreamInfo::STREAM_TYPE_EAC3 &&
      m_eac3Burst.NeedsAssembly(m_format.m_streamInfo.m_repeat))
    JoinEAC3();

  if (m_format.m_streamInfo.m_type == CAEStreamInfo::STREAM_TYPE_TRUEHD)
  {
    if (m_trueHDBuffer.empty())
    {
      m_trueHDBuffer.resize(TRUEHD_BUF_SIZE);

      if (!m_deviceIsRAW && !m_packerMAT)
        m_packerMAT = std::make_unique<CPackerMAT>();
    }

    // Hades: the unit starts here in the bytes that came since the last reset
    const double unitSeconds = AE::CTrueHDTimes::UnitSeconds(m_parser.GetSampleRate());
    const double frameSeconds = 24 * unitSeconds;
    const int64_t unit = m_trueHDTimes.AddUnit(
        m_parsedBytes - m_parser.GetBufferSize() - m_dataSize, m_dataSize, unitSeconds);

    if (m_deviceIsRAW) // RAW
    {
      if (m_trueHDoffset == 0)
        m_trueHDFirstUnit = unit;
      m_dataSize = PackTrueHD();
      if (m_dataSize)
        SetTrueHDPts(m_trueHDFirstUnit, 0.0, frameSeconds);
    }
    else // IEC
    {
      if (!m_packerMAT->TryPackTrueHD(m_buffer, m_dataSize, unit))
        return false;
      if (m_packerMAT->Restarted())
      {
        m_trueHDTimes.BreakBeforeLastUnit();
        m_trueHDPts = DVD_NOPTS_VALUE;
      }
      if (m_packerMAT->HasOutput())
        TakeMATFrame();
      else
        m_dataSize = 0;
    }
  }

  return true;
}

void CDVDAudioCodecPassthrough::TakeMATFrame()
{
  CPackerMAT::SFrameStart start;
  m_trueHDBuffer = m_packerMAT->GetOutputFrame(&start);
  m_dataSize = TRUEHD_BUF_SIZE;
  m_format.m_streamInfo.m_frameSize = m_dataSize;
  const double unitSeconds = AE::CTrueHDTimes::UnitSeconds(m_format.m_streamInfo.m_sampleRate);
  const double before = static_cast<double>(start.offset) - CPackerMAT::FIRST_OFFSET;
  SetTrueHDPts(start.unit, before / CPackerMAT::UNIT_BYTES * unitSeconds, 24 * unitSeconds);
}

void CDVDAudioCodecPassthrough::JoinEAC3()
{
  // Hades: each part of a burst went on as a packet of the whole burst (32 ms at 48 kHz), to be
  // joined by the packer of the sink: the engine took a stream of one block for six times as long
  // as it is. A burst is now one packet, of the time that it lasts and with that of its first frame.
  const unsigned int perBurst = m_format.m_streamInfo.m_repeat;
  m_format.m_streamInfo.m_repeat = 1;
  const double frameTime =
      DVD_MSEC_TO_TIME(m_format.m_streamInfo.GetDuration()) / std::max(perBurst, 1u);
  const std::optional<double> time =
      m_currentPts != DVD_NOPTS_VALUE ? std::optional<double>(m_currentPts) : std::nullopt;

  // the first burst after a start, a seek or a change of the stream begins a set of six blocks
  const bool beginsSet = !m_eac3Burst.SeeksSet(perBurst) ||
                         KODI::AE::DIALNORM::DETAIL::EAC3BeginsSet(m_buffer, m_dataSize);
  switch (m_eac3Burst.Add(m_buffer, m_dataSize, perBurst, time, frameTime, beginsSet))
  {
    case AE::CEAC3Burst::Result::FRAME:
      return;
    case AE::CEAC3Burst::Result::PART:
    case AE::CEAC3Burst::Result::BEFORE_SET:
      break;
    case AE::CEAC3Burst::Result::TOO_LARGE:
      CLog::Log(LOGWARNING,
                "CDVDAudioCodecPassthrough: {} E-AC-3 frames of {} blocks are larger than a burst "
                "can carry ({} bytes): they are not sent",
                perBurst, 6 / perBurst, AE::CEAC3Burst::MAX_SIZE);
      break;
    case AE::CEAC3Burst::Result::BURST:
      if (m_bufferSize < m_eac3Burst.Size())
      {
        delete[] m_buffer;
        m_bufferSize = m_eac3Burst.Size();
        m_buffer = new uint8_t[m_bufferSize];
      }
      std::memcpy(m_buffer, m_eac3Burst.Data(), m_eac3Burst.Size());
      m_dataSize = m_eac3Burst.Size();
      m_format.m_streamInfo.m_frameSize = m_dataSize;
      m_currentPts = m_eac3Burst.Time().value_or(DVD_NOPTS_VALUE);
      return;
  }
  // (the time that comes is that of the next frame)
  m_dataSize = 0;
  m_currentPts = DVD_NOPTS_VALUE;
}

void CDVDAudioCodecPassthrough::Dialnorm()
{
  // the frame as the parser handed it over, before it is packed for the receiver
  const auto settings = CServiceBroker::GetSettingsComponent()->GetSettings();
  const bool on = settings && settings->GetBool(CSettings::SETTING_AUDIOOUTPUT_HADESDIALNORM);
  const bool trueHD = m_parser.GetStreamInfo().m_type == CAEStreamInfo::STREAM_TYPE_TRUEHD;
  if (m_dialnormOn != on)
  {
    // (said when it is on, and when it changes; not for a stream that starts with it off)
    if (on || m_dialnormOn.has_value())
      CLog::Log(
          LOGINFO,
          "CDVDAudioCodecPassthrough: the dialogue normalisation of the stream passed through "
          "({}) is {} (setting \"{}\")",
          m_codecName, on ? "sent as 0 dB where its form allows it" : "left as the stream says",
          CSettings::SETTING_AUDIOOUTPUT_HADESDIALNORM);
    if (on && trueHD)
      CLog::Log(LOGINFO, "CDVDAudioCodecPassthrough: TrueHD passed through: dialogue normalisation "
                         "left as the stream says: nothing public describes its dialogue norm");
    m_dialnormOn = on;
  }
  if (on && !trueHD)
    if (const auto line = m_dialnorm.Apply(m_buffer, m_dataSize))
      CLog::Log(LOGINFO, "CDVDAudioCodecPassthrough: {}", *line);
  // what the player information says is sent in place of the stream's own
  PublishDialnormSent(on && !trueHD ? m_dialnorm.Sent() : std::nullopt);
}

void CDVDAudioCodecPassthrough::PublishDialnormSent(std::optional<int> sent)
{
  // (told again where the audio engine cleared it when its format changed: ActiveAE::Configure(),
  // CDataCacheCore::ResetAudioCache())
  if (sent == m_dialnormSent && CServiceBroker::GetDataCacheCore().GetAudioDialnormSent() == sent)
    return;
  m_dialnormSent = sent;
  CServiceBroker::GetDataCacheCore().SetAudioDialnormSent(sent);
}

void CDVDAudioCodecPassthrough::DialnormSummary()
{
  if (m_dialnorm.Frames())
    CLog::Log(
        LOGINFO,
        "CDVDAudioCodecPassthrough: dialogue normalisation sent as 0 dB in {} of the {} frames "
        "passed through with the setting on",
        m_dialnorm.Rewritten(), m_dialnorm.Frames());
  m_dialnorm.Reset();
  m_dialnormOn.reset();
  PublishDialnormSent(std::nullopt);
}

void CDVDAudioCodecPassthrough::SetTrueHDPts(int64_t unit,
                                             double secondsBefore,
                                             double frameSeconds)
{
  // Hades: It had the time of the first packet that came after the one before it: at the start and
  // after a seek, that of units that were skipped, up to two major syncs earlier, and otherwise
  // that of the unit before its first one. See CTrueHDTimes.
  if (const auto time = m_trueHDTimes.TimeOf(unit))
    m_trueHDPts = (*time - secondsBefore) * DVD_TIME_BASE;
  else if (unit < 0 && m_trueHDPts != DVD_NOPTS_VALUE)
    m_trueHDPts += frameSeconds * DVD_TIME_BASE; // (only padding)
  else
    m_trueHDPts = DVD_NOPTS_VALUE;
}

bool CDVDAudioCodecPassthrough::ReserveBacklog(std::size_t size)
{
  // Hades: the buffer of the bytes that the parser has not taken grows to hold size where its new
  // block is there; otherwise it stays as it was, with what it held, and the bytes that do not fit
  // are not kept (the parser finds its way at the next frame). realloc()'s answer went into the
  // pointer unchecked, and was then copied to; the sizes were added as an int.
  if (size <= m_backlogBufferSize)
    return true;
  const std::size_t grown = std::max(static_cast<std::size_t>(TRUEHD_BUF_SIZE), size);
  auto* buffer = grown <= std::numeric_limits<unsigned int>::max()
                     ? static_cast<uint8_t*>(realloc(m_backlogBuffer, grown))
                     : nullptr;
  if (!buffer)
  {
    CLog::Log(LOGERROR, "CDVDAudioCodecPassthrough: no room for {} bytes of the stream: not kept",
              size);
    return false;
  }
  m_backlogBuffer = buffer;
  m_backlogBufferSize = static_cast<unsigned int>(grown);
  return true;
}

unsigned int CDVDAudioCodecPassthrough::PackTrueHD()
{
  unsigned int dataSize{0};

  if (m_trueHDoffset == 0)
    m_trueHDframes = 0;

  // Hades: 24 units of a stream out of TrueHD's limits do not fit in the frame of a RAW device:
  // they are not sent (each unit was copied in after the one before, past the end of the frame)
  if (m_dataSize > m_trueHDBuffer.size() - m_trueHDoffset)
  {
    CLog::Log(LOGWARNING,
              "CDVDAudioCodecPassthrough: TrueHD units larger than a frame of {} bytes: not sent",
              m_trueHDBuffer.size());
    m_trueHDoffset = 0;
    m_trueHDframes = 0;
    return 0;
  }

  memcpy(m_trueHDBuffer.data() + m_trueHDoffset, m_buffer, m_dataSize);

  m_trueHDoffset += m_dataSize;
  m_trueHDframes++;

  if (m_trueHDframes == 24)
  {
    dataSize = m_trueHDoffset;
    m_trueHDoffset = 0;
    m_trueHDframes = 0;
    return dataSize;
  }

  return 0;
}

void CDVDAudioCodecPassthrough::GetData(DVDAudioFrame &frame)
{
  frame.nb_frames = GetData(frame.data);
  frame.framesOut = 0;

  if (frame.nb_frames == 0)
    return;

  frame.passthrough = true;
  frame.format = m_format;
  frame.planes = 1;
  frame.bits_per_sample = 8;
  frame.duration = DVD_MSEC_TO_TIME(frame.format.m_streamInfo.GetDuration());
  frame.pts = frame.format.m_streamInfo.m_type == CAEStreamInfo::STREAM_TYPE_TRUEHD ? m_trueHDPts
                                                                                    : m_currentPts;
  m_currentPts = DVD_NOPTS_VALUE;
}

int CDVDAudioCodecPassthrough::GetData(uint8_t** dst)
{
  // Drain complete MAT bursts before parsing more input. A packet may
  // contain many units and a single unit can complete several bursts.
  if (!m_dataSize && m_packerMAT && m_packerMAT->HasOutput())
    TakeMATFrame();
  const bool drain = m_packetTimes || m_packerMAT;
  while (!m_dataSize)
  {
    const auto held = m_parser.GetBufferSize();
    const auto backlog = m_backlogSize;
    if (drain && !backlog && held < 8)
      break;
    AddData(DemuxPacket());
    if (!drain || (m_backlogSize >= backlog && m_parser.GetBufferSize() >= held))
      break;
  }

  if (!m_dataSize && m_matEnded)
  {
    m_matEnded = false;
    m_packerMAT->Finish();
    if (m_packerMAT->HasOutput())
      TakeMATFrame();
    // A partial unit at the end cannot belong to the next stream.
    m_parser.Reset();
    m_trueHDTimes.Reset();
    m_parsedBytes = 0;
  }
  if (m_format.m_streamInfo.m_type == CAEStreamInfo::STREAM_TYPE_TRUEHD)
    *dst = m_trueHDBuffer.data();
  else
    *dst = m_buffer;

  int bytes = m_dataSize;
  m_dataSize = 0;
  return bytes;
}

void CDVDAudioCodecPassthrough::Reset()
{
  m_trueHDoffset = 0;
  m_dataSize = 0;
  m_bufferSize = 0;
  m_backlogSize = 0;
  m_currentPts = DVD_NOPTS_VALUE;
  m_nextPts = DVD_NOPTS_VALUE;
  m_parser.Reset();

  // Hades: nor the MAT frame that was being filled, which came out after a seek with the sound
  // from before it and with the time of what comes after it
  m_trueHDTimes.Reset();
  m_parsedBytes = 0;
  m_dtsEnded = false;
  m_matEnded = false;
  if (m_packetTimes)
    m_packetTimes->clear();
  m_trueHDPts = DVD_NOPTS_VALUE;
  if (m_packerMAT)
    m_packerMAT->Reset();
  m_shortUnitSize = 0;
  m_extendingEAC3 = false;
  m_eac3Burst.Reset();
}

int CDVDAudioCodecPassthrough::GetBufferSize()
{
  return (int)m_parser.GetBufferSize();
}
