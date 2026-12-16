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
  m_trueHDParsed = 0;
  m_trueHDPts = DVD_NOPTS_VALUE;
  m_eac3Burst.Reset();
  return true;
}

void CDVDAudioCodecPassthrough::Dispose()
{
  DialnormSummary();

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

bool CDVDAudioCodecPassthrough::AddData(const DemuxPacket &packet)
{
  if (m_backlogSize)
  {
    m_dataSize = m_bufferSize;
    unsigned int consumed = m_parser.AddData(m_backlogBuffer, m_backlogSize, &m_buffer, &m_dataSize);
    m_bufferSize = std::max(m_bufferSize, m_dataSize);
    m_trueHDParsed += consumed;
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

  if (pData)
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
    m_trueHDParsed += used;

    if (used != iSize)
    {
      if (m_backlogBufferSize < static_cast<unsigned int>(iSize - used))
      {
        m_backlogBufferSize = std::max(TRUEHD_BUF_SIZE, iSize - used);
        m_backlogBuffer = static_cast<uint8_t*>(realloc(m_backlogBuffer, m_backlogBufferSize));
      }
      m_backlogSize = iSize - used;
      memcpy(m_backlogBuffer, pData + used, m_backlogSize);
    }
  }
  else if (pData)
  {
    if (m_backlogBufferSize < (m_backlogSize + iSize))
    {
      m_backlogBufferSize = std::max(TRUEHD_BUF_SIZE, static_cast<int>(m_backlogSize + iSize));
      m_backlogBuffer = static_cast<uint8_t*>(realloc(m_backlogBuffer, m_backlogBufferSize));
    }
    memcpy(m_backlogBuffer + m_backlogSize, pData, iSize);
    m_backlogSize += iSize;
  }

  if (!m_dataSize)
    return true;

  Dialnorm();

  m_format.m_dataFormat = AE_FMT_RAW;
  m_format.m_streamInfo = m_parser.GetStreamInfo();
  m_format.m_sampleRate = m_parser.GetSampleRate();
  m_format.m_frameSize = 1;
  CAEChannelInfo layout;
  for (unsigned int i = 0; i < m_parser.GetChannels(); i++)
  {
    layout += AE_CH_RAW;
  }
  m_format.m_channelLayout = layout;

  if (m_format.m_streamInfo.m_type == CAEStreamInfo::STREAM_TYPE_EAC3)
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
        m_trueHDParsed - m_parser.GetBufferSize() - m_dataSize, m_dataSize, unitSeconds);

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
      if (m_packerMAT->PackTrueHD(m_buffer, m_dataSize, unit))
      {
        CPackerMAT::SFrameStart start;
        m_trueHDBuffer = m_packerMAT->GetOutputFrame(&start);
        m_dataSize = TRUEHD_BUF_SIZE;
        const double before = static_cast<double>(start.offset) - CPackerMAT::FIRST_OFFSET;
        SetTrueHDPts(start.unit, before / CPackerMAT::UNIT_BYTES * unitSeconds, frameSeconds);
      }
      else
        m_dataSize = 0;
    }
  }

  return true;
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

unsigned int CDVDAudioCodecPassthrough::PackTrueHD()
{
  unsigned int dataSize{0};

  if (m_trueHDoffset == 0)
    m_trueHDframes = 0;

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
  if (!m_dataSize)
    AddData(DemuxPacket());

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
  m_trueHDParsed = 0;
  m_trueHDPts = DVD_NOPTS_VALUE;
  if (m_packerMAT)
    m_packerMAT->Reset();
  m_eac3Burst.Reset();
}

int CDVDAudioCodecPassthrough::GetBufferSize()
{
  return (int)m_parser.GetBufferSize();
}
