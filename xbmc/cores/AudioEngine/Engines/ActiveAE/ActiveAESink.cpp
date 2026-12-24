/*
 *  Copyright (C) 2010-2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "ActiveAESink.h"

#include "ActiveAE.h"
#include "ActiveAEFollowDisplay.h"
#include "ServiceBroker.h"
#include "cores/AudioEngine/AEResampleFactory.h"
#include "cores/AudioEngine/Sinks/AESinkNULL.h"
#include "cores/AudioEngine/Utils/AEBitstreamPacker.h"
#include "cores/AudioEngine/Utils/AEStreamInfo.h"
#include "cores/AudioEngine/Utils/AEUtil.h"
#include "cores/AudioEngine/Utils/PassthroughPause.h"
#include "settings/Settings.h"
#include "settings/SettingsComponent.h"
#include "utils/EndianSwap.h"
#include "utils/MemUtils.h"
#include "utils/StringUtils.h"
#include "utils/log.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <new> // for std::bad_alloc
#include <sstream>
#include <utility>

using namespace AE;
using namespace ActiveAE;
using namespace std::chrono_literals;

CActiveAESink::CActiveAESink(CEvent* inMsgEvent)
  : CThread("AESink"),
    m_controlPort("SinkControlPort", inMsgEvent, &m_outMsgEvent),
    m_dataPort("SinkDataPort", inMsgEvent, &m_outMsgEvent),
    m_sink(nullptr),
    m_packer(nullptr)
{
  m_inMsgEvent = inMsgEvent;
  m_stats = nullptr;
  m_volume = 0.0;
  m_streamNoise = true;
}

CActiveAESink::~CActiveAESink() = default;

namespace
{
//! the file that says that a hold of the clocks was made (GpuClockHold.h, RecoverStale())
//! Hades: the longest that a packet is waited for when there is no output (the pools have shorter
//! ones)
constexpr std::chrono::milliseconds MAX_PACKET_DURATION{200};

constexpr const char* GPU_HOLD_MARKER = "/run/hades-gpu-clock-hold";
} // namespace

AE::GPUHOLD::CAsyncHold& CActiveAESink::GpuHold()
{
  if (!m_gpuHold)
    m_gpuHold = std::make_unique<AE::GPUHOLD::CAsyncHold>(
        [](const std::string& pci) -> std::unique_ptr<AE::GPUHOLD::IClocks>
        { return std::make_unique<AE::GPUHOLD::CNvmlClocks>(pci, GPU_HOLD_MARKER); },
        [](const std::string& said) { CLog::Log(LOGINFO, "GPU clock hold: {}", said); });
  return *m_gpuHold;
}

void CActiveAESink::Start()
{
  if (!IsRunning())
  {
    // a lock of the clocks that a crash of Kodi left lets go, whatever the setting says, on the
    // thread of the hold: this is the thread of the audio engine, whose start Kodi waits for, and
    // NVML can take a while or not come back. With no marker (the usual case) this reads one file
    // that is not there, and makes nothing
    if (AE::GPUHOLD::StaleLockMarked(GPU_HOLD_MARKER))
      GpuHold().Recover(GPU_HOLD_MARKER);
    Create();
    SetPriority(ThreadPriority::ABOVE_NORMAL);
  }
}

void CActiveAESink::Dispose()
{
  m_bStop = true;
  m_outMsgEvent.Set();
  StopThread();
  m_controlPort.Purge();
  m_dataPort.Purge();

  CloseSink();

  m_sampleOfSilence.pkt.reset();

  m_packer.reset();

  CAESinkFactory::Cleanup();
}

AEDeviceType CActiveAESink::GetDeviceType(const std::string &device)
{
  const AESinkDevice dev = CAESinkFactory::ParseDevice(device);
  const auto sinks = SinkInfo();

  for (auto itt = sinks->begin(); itt != sinks->end(); ++itt)
  {
    for (AEDeviceInfoList::const_iterator itt2 = itt->m_deviceInfoList.begin(); itt2 != itt->m_deviceInfoList.end(); ++itt2)
    {
      const CAEDeviceInfo& info = *itt2;
      if (info.m_deviceName == dev.name)
        return info.m_deviceType;
    }
  }
  return AE_DEVTYPE_PCM;
}

bool CActiveAESink::GetDisplayAudio(const std::string& device,
                                    AE::PCM::DisplayAudio& audio,
                                    bool& displayThere) const
{
  const AESinkDevice dev = CAESinkFactory::ParseDevice(device);
  const auto sinks = SinkInfo();

  for (const auto& sink : *sinks)
  {
    if (sink.m_sinkName != dev.driver)
      continue;

    for (const auto& info : sink.m_deviceInfoList)
    {
      if (info.m_deviceName == dev.name)
      {
        audio = AE::PCM::DisplayAudio{};
        audio.pcm = info.m_maxPcmChannels;
        audio.ac3 = info.m_maxAc3Channels;
        audio.eac3 = info.m_maxEac3Channels;
        audio.pcmBits = info.m_maxPcmBits;
        audio.pcmRates = info.m_maxPcmRates;
        if (info.m_deviceType == AE_DEVTYPE_HDMI || info.m_deviceType == AE_DEVTYPE_DP)
          audio.pcmProfiles = AE::PCM::PcmProfilesOfEld(info.m_eld.data(), info.m_eld.size(),
                                                       info.m_sampleRates);
        displayThere = info.m_display == CAEDeviceInfo::Display::PRESENT;
        return true;
      }
    }
  }
  return false;
}

CAEChannelInfo CActiveAESink::GetDeviceChannels(const std::string& device) const
{
  const AESinkDevice dev = CAESinkFactory::ParseDevice(device);
  const auto sinks = SinkInfo();

  for (const auto& sink : *sinks)
  {
    if (sink.m_sinkName != dev.driver)
      continue;

    for (const auto& info : sink.m_deviceInfoList)
    {
      if (info.m_deviceName == dev.name)
        return info.m_channels;
    }
  }
  return {};
}

bool CActiveAESink::HasPassthroughDevice()
{
  const auto sinks = SinkInfo();
  for (auto itt = sinks->begin(); itt != sinks->end(); ++itt)
  {
    for (AEDeviceInfoList::const_iterator itt2 = itt->m_deviceInfoList.begin(); itt2 != itt->m_deviceInfoList.end(); ++itt2)
    {
      const CAEDeviceInfo& info = *itt2;
      if (info.m_deviceType != AE_DEVTYPE_PCM && !info.m_streamTypes.empty())
        return true;
    }
  }
  return false;
}

bool CActiveAESink::SupportsFormat(const std::string &device, AEAudioFormat &format)
{
  const AESinkDevice dev = CAESinkFactory::ParseDevice(device);
  const auto sinks = SinkInfo();

  for (auto itt = sinks->begin(); itt != sinks->end(); ++itt)
  {
    if (dev.driver == itt->m_sinkName)
    {
      for (auto itt2 = itt->m_deviceInfoList.begin(); itt2 != itt->m_deviceInfoList.end(); ++itt2)
      {
        const CAEDeviceInfo& info = *itt2;
        if (info.m_deviceName == dev.name)
        {
          bool isRaw = format.m_dataFormat == AE_FMT_RAW;
          bool formatExists = false;

          // PCM sample rate
          unsigned int samplerate = format.m_sampleRate;

          if (isRaw && info.m_wantsIECPassthrough)
          {
            switch (format.m_streamInfo.m_type)
            {
              case CAEStreamInfo::STREAM_TYPE_EAC3:
                samplerate = 192000;
                break;

              case CAEStreamInfo::STREAM_TYPE_TRUEHD:
                if (format.m_streamInfo.m_sampleRate == 48000 || format.m_streamInfo.m_sampleRate == 96000 || format.m_streamInfo.m_sampleRate == 192000)
                  samplerate = 192000;
                else
                  samplerate = 176400;
                break;

              case CAEStreamInfo::STREAM_TYPE_DTSHD:
              case CAEStreamInfo::STREAM_TYPE_DTSHD_MA:
                samplerate = CAEBitstreamPacker::GetOutputRate(format.m_streamInfo);
                break;

              default:
                break;
            }
            AEDataTypeList::const_iterator iit3;
            iit3 = find(info.m_streamTypes.begin(), info.m_streamTypes.end(), format.m_streamInfo.m_type);
            formatExists = (iit3 != info.m_streamTypes.end());
          }
          else if (isRaw && !info.m_wantsIECPassthrough)
          {
            samplerate = 48000;
            AEDataTypeList::const_iterator iit3;
            iit3 = find(info.m_streamTypes.begin(), info.m_streamTypes.end(), format.m_streamInfo.m_type);
            formatExists = (iit3 != info.m_streamTypes.end());
          }
          else // PCM case
          {
            AEDataFormatList::const_iterator itt3;
            itt3 = find(info.m_dataFormats.begin(), info.m_dataFormats.end(), format.m_dataFormat);
            formatExists = (itt3 != info.m_dataFormats.end());
          }

          // check if samplerate is available
          if (formatExists)
          {
            AESampleRateList::const_iterator itt4;
            itt4 = find(info.m_sampleRates.begin(), info.m_sampleRates.end(), samplerate);
            return itt4 != info.m_sampleRates.end();
          }
          else // format is not existent
          {
            return false;
          }
        }
      }
    }
  }
  return false;
}

bool CActiveAESink::NeedIECPacking()
{
  // the null sink only handles pcm, let a raw stream be packed for it
  if (m_extReserved)
    return true;

  const AESinkDevice dev = CAESinkFactory::ParseDevice(m_device);
  const auto sinks = SinkInfo();

  for (auto itt = sinks->begin(); itt != sinks->end(); ++itt)
  {
    if (dev.driver == itt->m_sinkName)
    {
      for (auto itt2 = itt->m_deviceInfoList.begin(); itt2 != itt->m_deviceInfoList.end(); ++itt2)
      {
        const CAEDeviceInfo& info = *itt2;
        if (info.m_deviceName == dev.name)
        {
          return info.m_wantsIECPassthrough;
        }
      }
    }
  }
  return true;
}

bool CActiveAESink::DeviceExist(std::string driver, const std::string& device)
{
  if (driver.empty() && m_sink)
    driver = m_sink->GetName();
  const auto sinks = SinkInfo();

  for (const auto& itt : *sinks)
  {
    if (itt.m_sinkName != driver)
      continue;

    for (const CAEDeviceInfo& info : itt.m_deviceInfoList)
    {
      if (info.m_deviceName == device)
        return true;
    }
  }
  return false;
}

enum SINK_STATES
{
  S_TOP = 0,                      // 0
  S_TOP_UNCONFIGURED,             // 1
  S_TOP_CONFIGURED,               // 2
  S_TOP_CONFIGURED_SUSPEND,       // 3
  S_TOP_CONFIGURED_IDLE,          // 4
  S_TOP_CONFIGURED_PLAY,          // 5
  S_TOP_CONFIGURED_SILENCE,       // 6
};

int SINK_parentStates[] = {
    -1,
    0, //TOP_UNCONFIGURED
    0, //TOP_CONFIGURED
    2, //TOP_CONFIGURED_SUSPEND
    2, //TOP_CONFIGURED_IDLE
    2, //TOP_CONFIGURED_PLAY
    2, //TOP_CONFIGURED_SILENCE
};

void CActiveAESink::StateMachine(int signal, Protocol *port, Message *msg)
{
  for (int state = m_state; ; state = SINK_parentStates[state])
  {
    switch (state)
    {
    case S_TOP: // TOP
      if (port == &m_controlPort)
      {
        switch (signal)
        {
        case CSinkControlProtocol::CONFIGURE:
          SinkConfig *data;
          data = reinterpret_cast<SinkConfig*>(msg->data);
          if (data)
          {
            m_requestedFormat = data->format;
            m_stats = data->stats;
            m_device = *(data->device);
          }
          m_extError = false;
          m_extSilenceTimer.Set(0ms);
          m_extStreaming = false;
          m_extPaused = false; // (Hades)
          m_extHeldPause = false; // (Hades)
          m_extPlaceWait = false; // (Hades)
          m_resumeGap.reset();
          LetHeldPcmGo(); // (Hades)
          ReturnBuffers();
          OpenSink();

          if (!m_extError)
          {
            SinkReply reply;
            reply.format = m_sinkFormat;
            reply.device = &m_device;
            reply.played = &m_played;
            //! @todo
            //! use max raw packet size, for now use max size of an IEC packed packet
            //! maxIECPpacket > maxRawPacket
            //! for raw packets frameSize is set to 1
            if (m_requestedFormat.m_dataFormat == AE_FMT_RAW)
            {
              reply.format.m_frames = MAX_IEC61937_PACKET;
            }
            reply.cacheTotal = m_sink->GetCacheTotal();
            reply.latency = m_sink->GetLatency();
            reply.hasVolume = m_sink->HasVolume();
            m_state = S_TOP_CONFIGURED_IDLE;
            m_extTimeout = 10s;
            m_sinkLatency = (int64_t)(reply.latency * 1000);
            msg->Reply(CSinkControlProtocol::ACC, &reply, sizeof(SinkReply));
          }
          else
          {
            m_state = S_TOP_UNCONFIGURED;
            msg->Reply(CSinkControlProtocol::ERR);
          }
          return;

        case CSinkControlProtocol::UNCONFIGURE:
          m_extPaused = false; // (Hades)
          m_extHeldPause = false; // (Hades)
          m_extPlaceWait = false; // (Hades)
          m_resumeGap.reset();
          LetHeldPcmGo(); // (Hades)
          ReturnBuffers();
          CloseSink();
          m_state = S_TOP_UNCONFIGURED;
          msg->Reply(CSinkControlProtocol::ACC);
          return;

        case CSinkControlProtocol::FLUSH:
          m_extHeldPause = false; // (Hades)
          m_extPlaceWait = false; // (Hades)
          m_holdWanted = false; // (Hades: CActiveAE::FlushEngine())
          m_orderWake.Reset();
          m_resumeGap.reset();
          LetHeldPcmGo(); // (Hades)
          ReturnBuffers();
          // Only discards device audio when asked to, as on a stream flush or pause.
          if (*reinterpret_cast<const bool*>(msg->data))
          {
            if (m_sink)
              m_sink->Flush();
            // Hades: the device holds nothing: the output starts again with the next write that
            // it takes. Told before the answer, so before any write of the sink after the flush
            // (CEngineStats::SinkFlushed(), Reset()).
            if (m_stats)
              m_stats->SinkFlushed();
          }
          msg->Reply(CSinkControlProtocol::ACC);
          return;

        // Hades: a passthrough stream is paused with its sound kept (CActiveAE::HoldRawStream()).
        // What was not written goes back as a flush has it, but marked so (RETURNUNWRITTEN), in
        // order; the answer says what the device holds, which plays out. Until the stream streams
        // again, the silence that keeps the device alive goes out as pause bursts
        // (PassthroughPause.h).
        case CSinkControlProtocol::HOLD:
        {
          SinkHeldRaw held;
          held.gapPending = m_resumeGap.has_value();
          m_heldPlaceMs = PlaceMs();
          m_resumeGap.reset();
          ReturnBuffers(true);
          if (!m_sink || m_requestedFormat.m_dataFormat != AE_FMT_RAW || !m_needIecPack)
          {
            msg->Reply(CSinkControlProtocol::ERR);
            return;
          }
          m_sink->GetDelay(held.device);
          held.ranDry = !held.gapPending && RanDry(held.device);
          m_lowSilence = held.gapPending || held.ranDry;
          SetHeldPause();
          msg->Reply(CSinkControlProtocol::ACC, &held, sizeof(held));
          return;
        }

        // Hades: a PCM stream is paused with its sound kept (CActiveAE::HoldPcmStream(), PcmPause.h)
        case CSinkControlProtocol::HOLDPCM:
          HoldPcm(msg);
          return;

        // Hades: it resumes: the pause that goes before the next packet written
        case CSinkControlProtocol::RESUMEGAP:
        {
          m_orderWake.Reset(); // (WakeForOrder() for it)
          SinkResumeGap gap;
          if (msg->data)
          {
            memcpy(&gap, msg->data, sizeof(gap));
            m_resumeGap = gap;
            m_heldPlaceMs.reset();
            m_lowSilence = true;
          }
          return;
        }

        // Hades: what the engine kept at the pause was let go (a seek, a stop, the output opened
        // again): the silence goes out as after a pause that keeps nothing (AsBursts(); the packer
        // packs it again when it is asked for zeros, CAEBitstreamPacker::PackPause())
        case CSinkControlProtocol::HOLDDROPPED:
          m_extHeldPause = false;
          m_resumeGap.reset();
          LetHeldPcmGo();
          return;

        // Hades: a passthrough stream waits for its new place after a seek: its silence goes out
        // as pause bursts until a stream streams again (CActiveAE::PauseWithOutput())
        case CSinkControlProtocol::PLACEWAIT:
          m_extPlaceWait = true;
          return;

        case CSinkControlProtocol::APPFOCUSED:
          m_extAppFocused = *(bool*)msg->data;
          SetSilenceTimer();
          m_extTimeout = 0ms;
          return;

        case CSinkControlProtocol::RESERVE:
        {
          const bool reserve = *reinterpret_cast<bool*>(msg->data);
          if (reserve != m_extReserved)
          {
            m_extReserved = reserve;
            CloseSink(false);
            if (m_state == S_TOP_CONFIGURED_IDLE || m_state == S_TOP_CONFIGURED_PLAY ||
                m_state == S_TOP_CONFIGURED_SILENCE)
            {
              m_state = S_TOP_CONFIGURED_SUSPEND;
              m_extTimeout = 0ms;
            }
          }
          msg->Reply(CSinkControlProtocol::ACC);
          return;
        }

        case CSinkControlProtocol::STREAMING:
        case CSinkControlProtocol::STREAMPAUSED: // (Hades)
          SetStreaming(signal == CSinkControlProtocol::STREAMING && *reinterpret_cast<bool*>(msg->data),
                       signal == CSinkControlProtocol::STREAMPAUSED); // (Hades)
          return;

        case CSinkControlProtocol::SETSILENCETIMEOUT:
        {
          const std::chrono::minutes timeout{*reinterpret_cast<int*>(msg->data)};
          const bool changed{timeout != m_silenceTimeOut};
          m_silenceTimeOut = timeout;
          // Hades: "Keep audio device alive" changed in a pause, which held the output for as long as
          // it lasts: held no more once it is off (the output is let go, as at a pause with it off)
          if (changed && m_extPaused &&
              (m_state == S_TOP_CONFIGURED_PLAY || m_state == S_TOP_CONFIGURED_SILENCE))
          {
            SetSilenceTimer();
            m_extTimeout = 0ms;
          }
          return;
        }

        // Hades: the receiver woken before the first frame (AsBursts())
        case CSinkControlProtocol::SETWAKERECEIVER:
          m_wakeReceiver = *reinterpret_cast<bool*>(msg->data);
          return;

        case CSinkControlProtocol::SETNOISETYPE:
          m_streamNoise = *(bool*)msg->data;
          return;

        default:
          break;
        }
      }
      else if (port == &m_dataPort)
      {
        switch (signal)
        {
        case CSinkDataProtocol::DRAIN:
          msg->Reply(CSinkDataProtocol::ACC);
          m_state = S_TOP_UNCONFIGURED;
          m_extTimeout = 0ms;
          return;
        default:
          break;
        }
      }
      {
        std::string portName = port == nullptr ? "timer" : port->portName;
        CLog::Log(LOGWARNING,
                  "CActiveAESink::{} - signal: {} form port: {} not handled for state: {}",
                  __FUNCTION__, signal, portName, m_state);
      }
      return;

    case S_TOP_UNCONFIGURED:
      if (port == nullptr) // timeout
      {
        switch (signal)
        {
        case CSinkControlProtocol::TIMEOUT:
          m_extTimeout = 1000ms;
          return;
        default:
          break;
        }
      }
      else if (port == &m_dataPort)
      {
        switch (signal)
        {
        case CSinkDataProtocol::SAMPLE:
          CSampleBuffer *samples;
          samples = *((CSampleBuffer**)msg->data);
          CThread::Sleep(PacketDuration(*samples->pkt));
          // An output that could not reopen will be configured again. Retire this packet now,
          // without starting the clock or clearing the samples still queued ahead of the reset.
          if (m_stats && samples->pool)
          {
            const auto& packet = *samples->pkt;
            const bool raw = m_requestedFormat.m_dataFormat == AE_FMT_RAW;
            m_stats->SinkFailed(raw ? (packet.nb_samples > 0 || packet.pause_burst_ms > 0)
                                    : packet.nb_samples);
            m_stats->ReleaseSilence();
          }
          msg->Reply(CSinkDataProtocol::RETURNSAMPLE, &samples, sizeof(CSampleBuffer*));
          m_extTimeout = 0ms;
          return;
        default:
          break;
        }
      }
      break;

    case S_TOP_CONFIGURED:
      if (port == &m_controlPort)
      {
        switch (signal)
        {
        case CSinkControlProtocol::STREAMING:
        case CSinkControlProtocol::STREAMPAUSED: // (Hades)
        {
          // The delay read while waiting at a seek includes the idle
          // device's first IEC period. Keep that promise even when the
          // streaming message overtakes the first packet. Otherwise
          // the clock can add a pause for that period and the sink can
          // still send a second one before the packet reaches it.
          // The same with PCM, wherever it starts on a stopped output: the
          // player starts its clock by that delay, and a packet that was
          // here by now went out without the period (CountPriming()), up
          // to 50 ms ahead of the picture, which is under Kodi's threshold.
          // (The gap of a resume is measured as it goes out.)
          const bool primePcm = m_state == S_TOP_CONFIGURED_IDLE && !m_resumeGap &&
                                m_requestedFormat.m_dataFormat != AE_FMT_RAW;
          const bool prime = primePcm || (m_extPlaceWait && m_state == S_TOP_CONFIGURED_IDLE &&
                                          m_needIecPack &&
                                          m_requestedFormat.m_dataFormat == AE_FMT_RAW);
          const bool wasPaused = m_extPaused; // (Hades)
          SetStreaming(signal == CSinkControlProtocol::STREAMING && *reinterpret_cast<bool*>(msg->data),
                       signal == CSinkControlProtocol::STREAMPAUSED); // (Hades)
          SetSilenceTimer();
          // Hades: a stream that waited paused goes on, and its first packet is on its way: a few ms
          // where it has a tempo, as its filter takes some sound in before it gives any. The player
          // starts its clock counting on what the output has by now, so no more silence goes before
          // that packet unless it is late: past half of what the output has left, as between two
          // packets. A stopped output has one period to go first (CountPriming(), below).
          const bool firstPacketDue = wasPaused && m_extStreaming;
          m_firstPacketDue = firstPacketDue && m_state == S_TOP_CONFIGURED_IDLE;
          if (prime && m_extStreaming && !m_extSilenceTimer.IsTimePast())
          {
            const auto delay = OutputSamples(&m_sampleOfSilence);
            if (m_extError)
            {
              CloseSink(false);
              m_state = S_TOP_CONFIGURED_SUSPEND;
              m_extTimeout = 0ms;
            }
            else
            {
              m_state = S_TOP_CONFIGURED_PLAY;
              // (a stream that did not wait paused has more silence until its first packet, as
              // S_TOP_CONFIGURED_SILENCE has it)
              m_extTimeout = std::chrono::milliseconds(primePcm && !firstPacketDue ? 0 : delay / 2);
            }
            m_firstPacketDue = false;
            return;
          }
          if (firstPacketDue && !m_firstPacketDue)
          {
            AEDelayStatus left;
            m_sink->GetDelay(left);
            m_state = S_TOP_CONFIGURED_PLAY;
            m_extTimeout = std::chrono::milliseconds(static_cast<int>(left.GetDelay() * 1000 / 2));
            return;
          }
          if (!m_extSilenceTimer.IsTimePast())
          {
            m_state = S_TOP_CONFIGURED_SILENCE;
          }
          // Hades: a pause that the sink had already stopped the output for (SetHeldPause()): it is
          // closed when it would have been
          else if (m_extPaused && m_state == S_TOP_CONFIGURED_IDLE)
            return;
          m_extTimeout = 0ms;
          return;
        }
        case CSinkControlProtocol::VOLUME:
          m_volume = *(float*)msg->data;
          m_sink->SetVolume(m_volume);
          return;

        case CSinkControlProtocol::SETNOISETYPE:
        {
          bool streamNoise = *(bool*)msg->data;
          if (streamNoise != m_streamNoise)
          {
            m_streamNoise = streamNoise;
            GenerateNoise();
          }
        }
        return;
        default:
          break;
        }
      }
      else if (port == &m_dataPort)
      {
        switch (signal)
        {
        case CSinkDataProtocol::DRAIN:
          m_sink->Drain();
          msg->Reply(CSinkDataProtocol::ACC);
          m_state = S_TOP_CONFIGURED_IDLE;
          m_extTimeout = 10s;
          return;
        case CSinkDataProtocol::SAMPLE:
          CSampleBuffer *samples;
          unsigned int delay;
          samples = *((CSampleBuffer**)msg->data);
          m_firstPacketDue = false; // (Hades)
          // Hades: a PCM stream is being paused with its sound kept (HOLDPCM comes next): nothing
          // more is written, and this goes back unwritten, in its order (PcmPause.h)
          if (m_holdWanted && m_requestedFormat.m_dataFormat != AE_FMT_RAW)
          {
            msg->Reply(CSinkDataProtocol::RETURNUNWRITTEN, &samples, sizeof(CSampleBuffer*));
            return;
          }
          // (PCM that the sync left out whole comes empty: there is no sound yet to put in place)
          if (m_resumeGap && samples->pkt->nb_samples == 0 &&
              m_requestedFormat.m_dataFormat != AE_FMT_RAW)
          {
            msg->Reply(CSinkDataProtocol::RETURNSAMPLE, &samples, sizeof(CSampleBuffer*));
            return;
          }
          // Hades: the first packet after a stream resumed from a pause that kept its sound: the
          // pause (passthrough) or the silence (PCM) before it that puts it where the picture is
          if (m_resumeGap)
          {
            if (m_requestedFormat.m_dataFormat == AE_FMT_RAW)
              OutputResumeGap();
            else
              OutputResumeGapPcm();
            if (m_extError)
            {
              RetryPendingSample();
              return;
            }
            // (the pause comes before all of the silence went out: this packet did not have it, and
            // goes back unwritten)
            if (m_holdWanted && m_requestedFormat.m_dataFormat != AE_FMT_RAW)
            {
              msg->Reply(CSinkDataProtocol::RETURNUNWRITTEN, &samples, sizeof(CSampleBuffer*));
              return;
            }
            m_resumeGap.reset();
          }
          delay = OutputSamples(samples, MakeUpForSilence(*samples)); // (Hades)
          msg->Reply(CSinkDataProtocol::RETURNSAMPLE, &samples, sizeof(CSampleBuffer*));
          if (m_extError)
          {
            CloseSink(false);
            m_state = S_TOP_CONFIGURED_SUSPEND;
            m_extTimeout = 0ms;
          }
          else
          {
            m_state = S_TOP_CONFIGURED_PLAY;
            m_extTimeout = std::chrono::milliseconds(delay / 2);
            m_extSilenceTimer.Set(m_extSilenceTimeout);
          }
          return;
        default:
          break;
        }
      }
      break;

    case S_TOP_CONFIGURED_SUSPEND:
      if (port == &m_controlPort)
      {
        switch (signal)
        {
        case CSinkControlProtocol::STREAMING:
        case CSinkControlProtocol::STREAMPAUSED: // (Hades)
          SetStreaming(signal == CSinkControlProtocol::STREAMING && *reinterpret_cast<bool*>(msg->data),
                       signal == CSinkControlProtocol::STREAMPAUSED); // (Hades)
          SetSilenceTimer();
          m_extTimeout = 0ms;
          return;
        case CSinkControlProtocol::VOLUME:
          m_volume = *(float*)msg->data;
          return;
        default:
          break;
        }
      }
      else if (port == &m_dataPort)
      {
        switch (signal)
        {
        case CSinkDataProtocol::SAMPLE:
          m_extError = false;
          OpenSink();
          if (!m_extError)
            PrimePendingSample();
          else
            NoOutputForSample();
          return;
        case CSinkDataProtocol::DRAIN:
          msg->Reply(CSinkDataProtocol::ACC);
          return;
        default:
          break;
        }
      }
      else if (port == nullptr) // timeout
      {
        switch (signal)
        {
        case CSinkControlProtocol::TIMEOUT:
          m_extTimeout = 10s;
          return;
        default:
          break;
        }
      }
      break;

    case S_TOP_CONFIGURED_IDLE:
      if (port == &m_dataPort)
      {
        switch (signal)
        {
        case CSinkDataProtocol::SAMPLE:
          PrimePendingSample();
          return;
        default:
          break;
        }
      }
      else if (port == nullptr) // timeout
      {
        switch (signal)
        {
        case CSinkControlProtocol::TIMEOUT:
          CloseSink(false);
          m_state = S_TOP_CONFIGURED_SUSPEND;
          m_extTimeout = 10s;
          return;
        default:
          break;
        }
      }
      break;

    case S_TOP_CONFIGURED_PLAY:
      if (port == nullptr) // timeout
      {
        switch (signal)
        {
        case CSinkControlProtocol::TIMEOUT:
          if (!m_extSilenceTimer.IsTimePast())
          {
            m_state = S_TOP_CONFIGURED_SILENCE;
            m_extTimeout = 0ms;
          }
          else
          {
            m_sink->Drain();
            m_state = S_TOP_CONFIGURED_IDLE;
            if (m_extAppFocused)
              m_extTimeout = 10s;
            else
              m_extTimeout = 0ms;
          }
          return;
        default:
          break;
        }
      }
      break;

    case S_TOP_CONFIGURED_SILENCE:
      if (port == nullptr) // timeout
      {
        unsigned int silenceDelay;
        switch (signal)
        {
        case CSinkControlProtocol::TIMEOUT:
          // Hades: while a pause keeps the sound of a passthrough stream, its silence keeps the
          // device under what it held of sound (PassthroughPause.h, HeldSilenceWaitMs())
          if (const auto wait = HeldSilenceWait())
          {
            m_state = S_TOP_CONFIGURED_PLAY;
            m_extTimeout = *wait;
            return;
          }
          // Hades: not between the measure of a placed start and its packet
          if (const auto wait = PlacedStartWait())
          {
            m_state = S_TOP_CONFIGURED_PLAY;
            m_extTimeout = *wait;
            return;
          }
          silenceDelay = OutputSamples(&m_sampleOfSilence);
          if (m_extError)
          {
            CloseSink(false);
            m_state = S_TOP_CONFIGURED_SUSPEND;
          }
          else
            m_state = S_TOP_CONFIGURED_PLAY;
          m_extTimeout = 0ms;
          // Hades: the period of silence of a stopped output has gone, and the first packet of the
          // stream is on its way (STREAMING)
          if (std::exchange(m_firstPacketDue, false) && !m_extError)
            m_extTimeout = std::chrono::milliseconds(silenceDelay / 2);
          return;
        default:
          break;
        }
      }
      break;

    default: // we are in no state, should not happen
      CLog::Log(LOGERROR, "CActiveAESink::{} - no valid state: {}", __FUNCTION__, m_state);
      return;
    }
  } // for
}

void CActiveAESink::OnStartup()
{
  SetTask(ThreadTask::AUDIO);
}

void CActiveAESink::Process()
{
  Message *msg = nullptr;
  Protocol *port = nullptr;
  bool gotMsg;
  XbmcThreads::EndTime<> timer;

  m_state = S_TOP_UNCONFIGURED;
  m_extTimeout = 1000ms;
  m_bStateMachineSelfTrigger = false;
  m_extAppFocused = true;
  m_extReserved = false;

  while (!m_bStop)
  {
    gotMsg = false;
    timer.Set(m_extTimeout);

    if (m_bStateMachineSelfTrigger)
    {
      m_bStateMachineSelfTrigger = false;
      // self trigger state machine
      StateMachine(msg->signal, port, msg);
      CountPriming(); // (Hades)
      if (!m_bStateMachineSelfTrigger)
      {
        msg->Release();
        msg = nullptr;
      }
      continue;
    }
    // check control port
    else if (m_controlPort.ReceiveOutMessage(&msg))
    {
      gotMsg = true;
      port = &m_controlPort;
    }
    // check data port
    else if (m_dataPort.ReceiveOutMessage(&msg))
    {
      gotMsg = true;
      port = &m_dataPort;
    }

    if (gotMsg)
    {
      StateMachine(msg->signal, port, msg);
      CountPriming(); // (Hades)
      if (!m_bStateMachineSelfTrigger)
      {
        msg->Release();
        msg = nullptr;
      }
      continue;
    }

    // wait for message
    else if (m_outMsgEvent.Wait(m_extTimeout))
    {
      m_extTimeout = timer.GetTimeLeft();
      continue;
    }
    // time out
    else
    {
      msg = m_controlPort.GetMessage();
      msg->signal = CSinkControlProtocol::TIMEOUT;
      port = 0;
      // signal timeout to state machine
      StateMachine(msg->signal, port, msg);
      CountPriming(); // (Hades)
      if (!m_bStateMachineSelfTrigger)
      {
        msg->Release();
        msg = nullptr;
      }
    }
  }
}

// Hades: a stopped output (S_TOP_CONFIGURED_IDLE) or a closed one (S_TOP_CONFIGURED_SUSPEND) takes
// one period of the sink's own silence before the next packet: OutputSamples(&m_sampleOfSilence) as
// the packet comes, as Kodi has it. The engine is told as the output stops, and counts it until the
// sink writes (CEngineStats::SinkStops()). (Without the IEC packer, passthrough pauses are the
// device's own, AddPause(), and are not counted while they are written either.)
void CActiveAESink::CountPriming()
{
  if (m_state == m_primingState)
    return;
  m_primingState = m_state;
  if (!m_stats)
    return;
  if (m_state == S_TOP_UNCONFIGURED)
    m_stats->SinkStops(0.0);
  else if (m_state == S_TOP_CONFIGURED_IDLE || m_state == S_TOP_CONFIGURED_SUSPEND)
  {
    double seconds{0.0};
    if (m_sampleOfSilence.pkt && m_sinkFormat.m_sampleRate > 0)
    {
      if (m_requestedFormat.m_dataFormat != AE_FMT_RAW)
        seconds =
            static_cast<double>(m_sampleOfSilence.pkt->nb_samples) / m_sinkFormat.m_sampleRate;
      else if (m_needIecPack)
        seconds = m_sampleOfSilence.pkt->pause_burst_ms / 1000;
    }
    m_stats->SinkStops(seconds);
  }
  // A stopped output told that a stream streams (STREAMING in S_TOP_CONFIGURED_IDLE) puts that
  // period out there and then for PCM. Where it does not (passthrough, the gap of a resume), it
  // streams its silence instead: it writes a period of it when no packet comes first, counted as it
  // writes, and a packet that comes first goes out with nothing before it.
  else if (m_state == S_TOP_CONFIGURED_SILENCE)
    m_stats->SinkPrimes(0.0);
}

void CActiveAESink::OnExit()
{
  RevertTask();
}

std::shared_ptr<const CActiveAESink::SinkInfoList> CActiveAESink::SinkInfo() const
{
  return m_sinkInfo.load();
}

void CActiveAESink::EnumerateSinkList(bool force, std::string driver)
{
  const auto before = SinkInfo();
  if (!before->empty() && !force)
    return;

  if (!CAESinkFactory::HasSinks())
    return;

  // Hades: the next list is made apart, with no lock held (the drivers may take seconds, and try
  // again), and published whole when it is done (m_sinkInfo): a reader goes on with the list it has
  // meanwhile, and never sees one half made.
  SinkInfoList list;
  unsigned int c_retry = 4;

  if (!driver.empty())
  {
    for (auto const& info : *before)
    {
      if (info.m_sinkName != driver)
        list.push_back(info);
    }
  }

  CAESinkFactory::EnumerateEx(list, false, driver);
  while (list.empty() && c_retry > 0)
  {
    CLog::Log(LOGINFO, "No Devices found - retry: {}", c_retry);
    CThread::Sleep(1500ms);
    c_retry--;
    // retry the enumeration
    CAESinkFactory::EnumerateEx(list, true, driver);
  }
  CLog::Log(LOGINFO, "Found {} Lists of Devices", list.size());
  m_sinkInfo.store(std::make_shared<const SinkInfoList>(std::move(list)));
  PrintSinks(driver);
}

void CActiveAESink::PrintSinks(std::string& driver)
{
  const auto sinks = SinkInfo();
  for (auto itt = sinks->begin(); itt != sinks->end(); ++itt)
  {
    if (!driver.empty() && itt->m_sinkName != driver)
      continue;

    CLog::Log(LOGINFO, "Enumerated {} devices:", itt->m_sinkName);
    int count = 0;
    for (auto itt2 = itt->m_deviceInfoList.begin(); itt2 != itt->m_deviceInfoList.end(); ++itt2)
    {
      CLog::Log(LOGINFO, "    Device {}", ++count);
      // (a copy: its text is made by a member that is not const)
      CAEDeviceInfo info = *itt2;
      std::stringstream ss((std::string)info);
      std::string line;
      while(std::getline(ss, line, '\n'))
        CLog::Log(LOGINFO, "        {}", line);
    }
  }
}

namespace
{
bool IsUsableFor(const CAEDeviceInfo& d, bool passthrough)
{
  if (passthrough && (d.m_deviceType == AE_DEVTYPE_PCM || d.m_onlyPCM))
    return false;

  return passthrough || !d.m_onlyPassthrough;
}

// The outputs of a driver that have a display and can be used for this kind of output: how many,
// and the first of them.
unsigned int DisplayOutputs(const AE::AESinkInfo& sink,
                            bool passthrough,
                            const CAEDeviceInfo*& first)
{
  unsigned int count = 0;
  first = nullptr;
  for (const auto& other : sink.m_deviceInfoList)
  {
    if (other.m_display != CAEDeviceInfo::Display::PRESENT || !IsUsableFor(other, passthrough))
      continue;

    if (count++ == 0)
      first = &other;
  }
  return count;
}

// An HDMI or DisplayPort output without a display plays to nothing, and with some drivers cannot
// even be opened, which leaves the engine without a sink. When the driver says that the output
// has no display, and exactly one other output of the same driver has one, that one is used in
// its place: the TV of a machine with two GPUs was moved from one to the other, or the default
// of a first start is an output of the GPU without the TV. With no display anywhere, with
// several, or with an output whose driver cannot tell, nothing changes.
const CAEDeviceInfo* DisplayOutputInstead(const AE::AESinkInfo& sink,
                                          const CAEDeviceInfo& d,
                                          bool passthrough)
{
  if (d.m_display != CAEDeviceInfo::Display::ABSENT)
    return nullptr;

  const CAEDeviceInfo* found = nullptr;
  // several displays: the choice stays with the user
  return DisplayOutputs(sink, passthrough, found) == 1 ? found : nullptr;
}

// Hades: whether a device that is not there was an HDMI or DisplayPort output, by its name: the
// ALSA sink names those outputs "hdmi:CARD=...,DEV=..." (CAESinkALSA, from the "hdmi" PCM of each
// card, HDMI and DisplayPort alike). Other sinks have no such names: their devices that are not
// there are not followed away from.
bool NamesDisplayOutput(const AESinkDevice& dev)
{
  return dev.driver == "ALSA" && dev.name.starts_with("hdmi:");
}

// Hades: the outputs of a driver as the decisions by the displays know them (ActiveAEFollowDisplay.h)
std::vector<INTERNAL::FollowCandidate> CandidatesOf(const AE::AESinkInfo& sink, bool passthrough)
{
  using INTERNAL::FollowCandidate;
  std::vector<FollowCandidate> outputs;
  outputs.reserve(sink.m_deviceInfoList.size());
  for (const auto& d : sink.m_deviceInfoList)
  {
    FollowCandidate candidate;
    candidate.name = d.m_deviceName;
    candidate.display =
        d.m_display == CAEDeviceInfo::Display::PRESENT  ? FollowCandidate::Display::PRESENT
        : d.m_display == CAEDeviceInfo::Display::ABSENT ? FollowCandidate::Display::ABSENT
                                                        : FollowCandidate::Display::UNKNOWN;
    candidate.usable = IsUsableFor(d, passthrough);
    candidate.family = INTERNAL::OutputFamily(d.m_deviceName, d.GetFriendlyName());
    candidate.identity = d.m_displayIdentity;
    candidate.usbCard = d.m_cardOnUsb;
    candidate.cardName = d.m_displayName;
    outputs.push_back(std::move(candidate));
  }
  return outputs;
}
} // unnamed namespace

std::optional<KODI::UTILS::DisplayIdentity> CActiveAESink::OwnDeviceOfChosenPort(
    const std::string& device,
    const KODI::UTILS::DisplayIdentity& remembered,
    bool passthrough) const
{
  const AESinkDevice dev = CAESinkFactory::ParseDevice(device);
  if (dev.driver.empty() || dev.name.empty() || !NamesDisplayOutput(dev))
    return std::nullopt;
  const auto sinks = SinkInfo();
  for (const auto& sink : *sinks)
  {
    if (sink.m_sinkName == dev.driver)
      return INTERNAL::RelearnedDisplay(CandidatesOf(sink, passthrough), dev.name, remembered);
  }
  return std::nullopt;
}

// Used every time the engine loads its settings, so that everything it does with the device (the
// formats it may pass through, the sink it opens) is about the output in use. The setting itself
// is not touched: when the configured output has a display again, it is the one in use again
// (a change of the display's audio data is a device change, which reloads the settings).
//
// While no output has a display, the output that was followed to stays in use. That is the state
// of a TV that is switched off, and for an instant of every change of the display mode: going
// back to the configured output, which has no display either, made the engine fail to open its
// sink (two times of 0.65 s in a session of 2026-10-03, when the output returned from HDR to
// SDR). Only an output that was followed to is kept: the configured output is never left for one
// without a display.
//
// Hades: a configured HDMI or DisplayPort output that is not there at all is followed away from
// the same way: the output of the integrated graphics of a laptop that was started with its
// dedicated graphics only (no such device in this start). Kodi validated it to another output of
// the same card when it started (ValidateOutputDevices(), its analog output there), but every new
// stream reloads the settings and opened the device that is not there, which left the engine
// without a sink (a report of 2026-10-17: no sound in a whole session, with the TV on the only
// HDMI output that had a display). The decision is ActiveAE::INTERNAL::FollowedDisplayOutput().
//
// Hades: before that, by the displays (ActiveAE::INTERNAL::OutputForDisplayInUse(), when displays
// is given): the output of the display that the setting was chosen with, whatever its number now,
// and, where only the display in use is lit, the output of that display in place of an output of
// another display.
std::string CActiveAESink::FollowDisplay(const std::string& device,
                                         const std::string& followed,
                                         bool passthrough,
                                         bool* missing,
                                         bool* familyListed,
                                         const INTERNAL::SoundDisplays* displays,
                                         INTERNAL::DisplayInUseChoice* choice) const
{
  if (missing)
    *missing = false;
  if (familyListed)
    *familyListed = false;
  if (choice)
    *choice = INTERNAL::DisplayInUseChoice::NONE;
  const AESinkDevice dev = CAESinkFactory::ParseDevice(device);
  const auto sinks = SinkInfo();
  if (dev.driver.empty() || dev.name.empty())
    return device;

  for (const auto& sink : *sinks)
  {
    if (sink.m_sinkName != dev.driver)
      continue;

    const std::vector<INTERNAL::FollowCandidate> outputs = CandidatesOf(sink, passthrough);
    const bool there = std::ranges::any_of(outputs, [&dev](const INTERNAL::FollowCandidate& c)
                                           { return c.name == dev.name; });

    // (only an output of the same driver is followed to)
    const AESinkDevice was = CAESinkFactory::ParseDevice(followed);
    const std::string family = INTERNAL::OutputFamily(dev.name, dev.friendlyName);
    INTERNAL::DisplayInUseChoice decided = INTERNAL::DisplayInUseChoice::NONE;
    int other = displays ? INTERNAL::OutputForDisplayInUse(
                               outputs, dev.name, NamesDisplayOutput(dev), displays->remembered,
                               displays->driven, displays->lightOthers, decided,
                               displays->chosenByUser, displays->rememberedChosen)
                         : -1;
    // Hades: the user's output kept lit for its sound stays the output while its display is away
    // (issue #43)
    if (other < 0 && displays && INTERNAL::KeptWhileItsDisplayIsAway(outputs, dev.name, *displays))
      decided = INTERNAL::DisplayInUseChoice::KEPT_WHILE_AWAY;
    else if (other < 0)
      other = INTERNAL::FollowedDisplayOutput(
          outputs, dev.name, NamesDisplayOutput(dev),
          was.driver == sink.m_sinkName ? was.name : std::string(), family);
    if (choice)
      *choice = decided;
    if (missing)
      *missing = !there;
    if (familyListed)
      *familyListed = !there && INTERNAL::FamilyListed(outputs, family);
    return other >= 0 ? sink.m_deviceInfoList[other].ToDeviceString(sink.m_sinkName) : device;
  }
  // (a driver that lists no output, or none in this start)
  if (missing)
    *missing = true;
  return device;
}

bool CActiveAESink::IsMissingBesideItsFamily(const std::string& device) const
{
  bool missing = false;
  bool familyListed = false;
  FollowDisplay(device, std::string(), false, &missing, &familyListed);
  return missing && familyListed;
}

// Hades: as OpenSink() falls back
std::string CActiveAESink::FallbackOutput(bool passthrough) const
{
  const auto sinks = SinkInfo();
  if (sinks->empty() || sinks->front().m_deviceInfoList.empty())
    return {};

  const AE::AESinkInfo& firstSink = sinks->front();
  const CAEDeviceInfo& first = firstSink.m_deviceInfoList.front();
  const CAEDeviceInfo* other = DisplayOutputInstead(firstSink, first, passthrough);
  return (other ? *other : first).ToDeviceString(firstSink.m_sinkName);
}

// Hades: the outputs as EnumerateOutputDevices() lists them for the settings, of every driver
std::string CActiveAESink::OutputOfTheDisplay(bool passthrough,
                                              const KODI::UTILS::DisplayIdentity& driven,
                                              INTERNAL::DisplayOutputFound& found) const
{
  const auto sinks = SinkInfo();
  using INTERNAL::FollowCandidate;
  std::vector<INTERNAL::DisplayOutputCandidate> outputs;
  std::vector<std::string> devices;
  for (const auto& sink : *sinks)
  {
    for (const auto& d : sink.m_deviceInfoList)
    {
      if ((passthrough && d.m_deviceType == AE_DEVTYPE_PCM) ||
          (d.m_onlyPassthrough && !passthrough) || (d.m_onlyPCM && passthrough))
        continue;

      INTERNAL::DisplayOutputCandidate candidate;
      candidate.display = d.m_display == CAEDeviceInfo::Display::PRESENT
                              ? FollowCandidate::Display::PRESENT
                          : d.m_display == CAEDeviceInfo::Display::ABSENT
                              ? FollowCandidate::Display::ABSENT
                              : FollowCandidate::Display::UNKNOWN;
      candidate.usable = IsUsableFor(d, passthrough);
      candidate.identity = d.m_displayIdentity;
      outputs.push_back(std::move(candidate));
      devices.push_back(d.ToDeviceString(sink.m_sinkName));
    }
  }
  const int at = INTERNAL::OutputOfTheDisplay(outputs, driven, found);
  return at >= 0 ? devices[at] : std::string();
}

std::vector<std::pair<std::string, CAEDeviceInfo>> CActiveAESink::ListedOutputs() const
{
  const auto sinks = SinkInfo();
  std::vector<std::pair<std::string, CAEDeviceInfo>> outputs;
  for (const auto& sink : *sinks)
  {
    for (const auto& d : sink.m_deviceInfoList)
      outputs.emplace_back(sink.m_sinkName + ':' + d.m_deviceName, d);
  }
  return outputs;
}

std::string CActiveAESink::ValidateOuputDevice(const std::string& device, bool passthrough) const
{
  const auto sinks = SinkInfo();
  if (sinks->empty())
    return {};

  const AESinkDevice dev = CAESinkFactory::ParseDevice(device);

  // find exact match of deviceName in same driver
  if (!dev.driver.empty() && !dev.name.empty())
  {
    for (const auto& sink : *sinks)
    {
      if (sink.m_sinkName != dev.driver)
        continue;

      for (const auto& d : sink.m_deviceInfoList)
      {
        if (passthrough && (d.m_deviceType == AE_DEVTYPE_PCM || d.m_onlyPCM))
          continue;

        if (!passthrough && d.m_onlyPassthrough)
          continue;

        if (d.m_deviceName == dev.name)
          return d.ToDeviceString(sink.m_sinkName);
      }
    }
  }

  // find same friendly name on other device in same driver
  if (!dev.driver.empty() && !dev.friendlyName.empty())
  {
    for (const auto& sink : *sinks)
    {
      if (sink.m_sinkName != dev.driver)
        continue;

      for (const auto& d : sink.m_deviceInfoList)
      {
        if (passthrough && (d.m_deviceType == AE_DEVTYPE_PCM || d.m_onlyPCM))
          continue;

        if (!passthrough && d.m_onlyPassthrough)
          continue;

        if (d.GetFriendlyName() == dev.friendlyName)
          return d.ToDeviceString(sink.m_sinkName);
      }
    }
  }

  std::string firstDevice;

  // find default device of same driver or first device of same driver
  if (!dev.driver.empty())
  {
    for (const auto& sink : *sinks)
    {
      if (sink.m_sinkName != dev.driver)
        continue;

      for (const auto& d : sink.m_deviceInfoList)
      {
        if (passthrough && (d.m_deviceType == AE_DEVTYPE_PCM || d.m_onlyPCM))
          continue;

        if (!passthrough && d.m_onlyPassthrough)
          continue;

        if (firstDevice.empty())
        {
          const CAEDeviceInfo* other = DisplayOutputInstead(sink, d, passthrough);
          firstDevice = (other ? *other : d).ToDeviceString(sink.m_sinkName);
        }

        if (d.m_deviceName.find("default") != std::string::npos)
          return d.ToDeviceString(sink.m_sinkName);
      }

      if (!firstDevice.empty())
        break;
    }
  }

  // return first device of same driver
  if (!firstDevice.empty())
    return firstDevice;

  firstDevice.clear();

  // find the default of any driver or first of any driver
  for (const auto& sink : *sinks)
  {
    for (const auto& d : sink.m_deviceInfoList)
    {
      if (passthrough && (d.m_deviceType == AE_DEVTYPE_PCM || d.m_onlyPCM))
        continue;

      if (!passthrough && d.m_onlyPassthrough)
        continue;

      if (firstDevice.empty())
      {
        const CAEDeviceInfo* other = DisplayOutputInstead(sink, d, passthrough);
        firstDevice = (other ? *other : d).ToDeviceString(sink.m_sinkName);
      }

      if (d.m_deviceName.find("default") != std::string::npos)
        return d.ToDeviceString(sink.m_sinkName);
    }
  }

  // return first device of any driver or empty
  return firstDevice;
}

void CActiveAESink::EnumerateOutputDevices(AEDeviceList &devices, bool passthrough)
{
  EnumerateSinkList(false, "");
  const auto sinks = SinkInfo();

  for (auto itt = sinks->begin(); itt != sinks->end(); ++itt)
  {
    AESinkInfo sinkInfo = *itt;
    for (AEDeviceInfoList::iterator itt2 = sinkInfo.m_deviceInfoList.begin(); itt2 != sinkInfo.m_deviceInfoList.end(); ++itt2)
    {
      const CAEDeviceInfo& devInfo = *itt2;
      if (passthrough && devInfo.m_deviceType == AE_DEVTYPE_PCM)
        continue;

      // filters devices that should not be shown in the list
      // of AUDIO DEVICES or AUDIO PASSTHROUGH DEVICES
      // according to the capabilities informed by each sink
      if (devInfo.m_onlyPassthrough && !passthrough)
        continue;

      if (devInfo.m_onlyPCM && passthrough)
        continue;

      const std::string device = devInfo.ToDeviceString(sinkInfo.m_sinkName);

      std::stringstream ss;

      /* add the sink name if we have more then one sink type */
      if (sinks->size() > 1)
        ss << sinkInfo.m_sinkName << ": ";

      ss << devInfo.m_displayName;
      if (!devInfo.m_displayNameExtra.empty())
        ss << ", " << devInfo.m_displayNameExtra;

      devices.emplace_back(ss.str(), device);
    }
  }
}

void CActiveAESink::GetDeviceFriendlyName(const std::string& device)
{
  const auto sinks = SinkInfo();
  m_deviceFriendlyName = "Device not found";
  /* Match the device and find its friendly name */
  for (auto itt = sinks->begin(); itt != sinks->end(); ++itt)
  {
    AESinkInfo sinkInfo = *itt;
    for (AEDeviceInfoList::iterator itt2 = sinkInfo.m_deviceInfoList.begin(); itt2 != sinkInfo.m_deviceInfoList.end(); ++itt2)
    {
      CAEDeviceInfo& devInfo = *itt2;
      if (devInfo.m_deviceName == device)
      {
        m_deviceFriendlyName = devInfo.m_displayName;
        break;
      }
    }
  }
}

void CActiveAESink::PrimePendingSample()
{
  OutputSamples(&m_sampleOfSilence);
  if (m_extError)
  {
    RetryPendingSample();
    return;
  }
  m_state = S_TOP_CONFIGURED_PLAY;
  m_extTimeout = 0ms;
  m_bStateMachineSelfTrigger = true;
}

// Only our own silence has been attempted. Keep the same SAMPLE ahead of the rest of the queue,
// reopen once and account for the time spent doing so. Never retry the application's write:
// the device may already have taken part of it.
void CActiveAESink::RetryPendingSample()
{
  const AEAudioFormat format = m_sinkFormat;
  const bool iec = m_needIecPack;
  m_state = S_TOP_CONFIGURED_SUSPEND;
  m_primingState = -1; // even when the failed write was the first after a suspension
  CountPriming();
  m_extError = false;
  OpenSink(false);
  if (!m_extError && (!(m_sinkFormat == format) || m_needIecPack != iec ||
                      m_sinkFormat.m_streamInfo.m_dtsPeriod != format.m_streamInfo.m_dtsPeriod))
  {
    // Only the engine can rebuild the queue for a different format.
    CLog::LogF(LOGWARNING, "the output format changed on retry");
    m_extError = true;
  }
  if (!m_extError)
    OutputSamples(&m_sampleOfSilence);
  if (!m_extError && m_resumeGap)
  {
    if (m_requestedFormat.m_dataFormat == AE_FMT_RAW)
      OutputResumeGap();
    else if (!m_holdWanted)
      OutputResumeGapPcm();
  }
  if (m_extError)
  {
    CloseSink(false);
    NoOutputForSample();
    return;
  }
  if (!m_holdWanted || m_requestedFormat.m_dataFormat == AE_FMT_RAW)
    m_resumeGap.reset();
  m_state = S_TOP_CONFIGURED_PLAY;
  m_extTimeout = 0ms;
  m_bStateMachineSelfTrigger = true;
}

void CActiveAESink::NoOutputForSample()
{
  // Return the packet through the unconfigured state and tell the engine to reconfigure.
  m_resumeGap.reset();
  m_state = S_TOP_UNCONFIGURED;
  m_bStateMachineSelfTrigger = true;
  m_dataPort.SendInMessage(CSinkDataProtocol::OPENFAILED);
}

void CActiveAESink::OpenSink(bool drain)
{
  bool passthrough = (m_requestedFormat.m_dataFormat == AE_FMT_RAW);
  const auto sinks = SinkInfo();

  AESinkDevice dev = CAESinkFactory::ParseDevice(m_device);

  if (dev.driver.empty() && m_sink)
    dev.driver = m_sink->GetName();

  // iec packing or raw
  if (passthrough)
  {
    m_needIecPack = NeedIECPacking();
    if (m_needIecPack)
    {
      m_packer = std::make_unique<CAEBitstreamPacker>();
      m_requestedFormat.m_sampleRate = CAEBitstreamPacker::GetOutputRate(m_requestedFormat.m_streamInfo);
      m_requestedFormat.m_channelLayout = CAEBitstreamPacker::GetOutputChannelMap(m_requestedFormat.m_streamInfo);
    }
  }

  CLog::LogF(LOGINFO, "initialize sink");

  m_reopening = true;
  CloseSink(drain);
  m_reopening = false;

  // get the display name of the device
  GetDeviceFriendlyName(dev.name);

  // if we already have a driver, prepend it to the device string
  std::string device = dev.driver.empty() ? dev.name : dev.driver + ":" + dev.name;

  // WARNING: this changes format and does not use passthrough
  m_sinkFormat = m_requestedFormat;

  // Hades: the device that the sink is asked to open, as the list of outputs names it (see below)
  std::string asked = device;

  if (m_extReserved)
  {
    CLog::LogF(LOGDEBUG, "device {} is reserved, discarding output", device);
    auto nullSink = std::make_unique<CAESinkNULL>(m_reservedCacheTotal, m_reservedLatency);
    if (nullSink->Initialize(m_sinkFormat, device))
      m_sink = std::move(nullSink);
  }
  else
  {
    CLog::LogF(LOGDEBUG, "trying to open device {}", device);
    m_sink = CAESinkFactory::Create(device, m_sinkFormat);

    // try first device in out list (or the output with the display in its place, as
    // FollowDisplay() does; FallbackOutput() is this choice)
    if (!m_sink && !sinks->empty() && !sinks->front().m_deviceInfoList.empty())
    {
      const AE::AESinkInfo& firstSink = sinks->front();
      const CAEDeviceInfo& first = firstSink.m_deviceInfoList.front();
      const CAEDeviceInfo* other = DisplayOutputInstead(firstSink, first, passthrough);
      dev.driver = firstSink.m_sinkName;
      dev.name = (other ? *other : first).m_deviceName;
      GetDeviceFriendlyName(dev.name);
      device = dev.driver.empty() ? dev.name : dev.driver + ":" + dev.name;
      asked = device;
      m_sinkFormat = m_requestedFormat;
      CLog::LogF(LOGDEBUG, "trying to open device {}", device);
      m_sink = CAESinkFactory::Create(device, m_sinkFormat);
    }
  }

  if (!m_sink)
  {
    CLog::LogF(LOGERROR, "no sink was returned");
    m_extError = true;
    ReleaseGpuHold();
    return;
  }

  if (!CActiveAEBufferPool::HasSinkPeriod(m_sinkFormat))
  {
    CLog::LogF(LOGERROR, "the output returned an invalid audio period");
    CloseSink(false);
    m_extError = true;
    return;
  }

  // Hades: the device that opened, as the list of outputs names it: the one that the sink gives back
  // where the list has it, otherwise the one it was asked to open. The sink gives back the device as
  // it opened it (ALSA: "hdmi:CARD=NVidia,DEV=0,AES0=0x06,AES1=0x82,AES2=0x00,AES3=0x09";
  // "surround51:CARD=..." for "@"), which is no name of that list. Kept as it was given, it was what
  // the sink opened again after it had closed the output (S_TOP_CONFIGURED_SUSPEND: a pause longer
  // than the time the output is kept alive), with no CONFIGURE to name the device: ALSA added its
  // parameters to it again (",AES0=...,AES3=..." twice, three times after the next long pause) and
  // the friendly name looked up by it was "Device not found". The engine, told this device
  // (SinkReply), asked whether the device open is still listed by it: with ALSA it never was, and
  // every change of the number of devices closed and opened the output (HandleDeviceCountChange()).
  // The friendly name stays that of the output that was opened, found above by its name in the list.
  {
    const AESinkDevice opened = CAESinkFactory::ParseDevice(device);
    m_device = DeviceExist(opened.driver, opened.name) ? device : asked;
    m_played = m_sink->GetPlayedOutput();
  }

  m_sink->SetVolume(m_volume);

#ifdef WORDS_BIGENDIAN
  if (m_sinkFormat.m_dataFormat == AE_FMT_S16BE)
    m_sinkFormat.m_dataFormat = AE_FMT_S16NE;
  else if (m_sinkFormat.m_dataFormat == AE_FMT_S32BE)
    m_sinkFormat.m_dataFormat = AE_FMT_S32NE;
#else
  if (m_sinkFormat.m_dataFormat == AE_FMT_S16LE)
    m_sinkFormat.m_dataFormat = AE_FMT_S16NE;
  else if (m_sinkFormat.m_dataFormat == AE_FMT_S32LE)
    m_sinkFormat.m_dataFormat = AE_FMT_S32NE;
#endif

  if (!m_extReserved)
  {
    m_reservedCacheTotal = std::chrono::duration<double>(m_sink->GetCacheTotal());
    m_reservedLatency = std::chrono::duration<double>(m_sink->GetLatency());
  }

  CLog::LogF(LOGDEBUG, "{} Initialized:", m_sink->GetName());
  CLog::Log(LOGDEBUG, "  Output Device : {}", m_deviceFriendlyName);
  CLog::Log(LOGDEBUG, "  Sample Rate   : {}", m_sinkFormat.m_sampleRate);
  CLog::Log(LOGDEBUG, "  Sample Format : {}", CAEUtil::DataFormatToStr(m_sinkFormat.m_dataFormat));
  CLog::Log(LOGDEBUG, "  Channel Count : {}", m_sinkFormat.m_channelLayout.Count());
  CLog::Log(LOGDEBUG, "  Channel Layout: {}", ((std::string)m_sinkFormat.m_channelLayout));
  CLog::Log(LOGDEBUG, "  Frames        : {}", m_sinkFormat.m_frames);
  CLog::Log(LOGDEBUG, "  Frame Size    : {}", m_sinkFormat.m_frameSize);
  // Hades: what goes out, also without debugging: how many channels of PCM a display was sent is
  // what tells why it is silent with a track that Kodi decodes. Passthrough is told by the format
  // that was asked for: the sink packs it as PCM (ALSA: S16, the IEC 61937 frames in 2 or 8
  // channels), so the format it opened is no longer AE_FMT_RAW.
  if (passthrough)
    CLog::LogF(LOGINFO, "{} is open for passthrough: {}, in {} channels at {} Hz ('{}')",
               m_sink->GetName(), CAEUtil::StreamTypeToStr(m_requestedFormat.m_streamInfo.m_type),
               m_sinkFormat.m_channelLayout.Count(), m_sinkFormat.m_sampleRate,
               m_deviceFriendlyName);
  else
    CLog::LogF(LOGINFO, "{} is open for PCM: {} channels ({}) at {} Hz, {} ('{}')", m_sink->GetName(),
               m_sinkFormat.m_channelLayout.Count(), (std::string)m_sinkFormat.m_channelLayout,
               m_sinkFormat.m_sampleRate, CAEUtil::DataFormatToStr(m_sinkFormat.m_dataFormat),
               m_deviceFriendlyName);

  // Hades: the clocks of an NVIDIA card, for the HD audio that goes out through it
  UpdateGpuHold(passthrough);

  // init sample of silence
  SampleConfig config;
  config.fmt = CAEUtil::GetAVSampleFormat(m_sinkFormat.m_dataFormat);
  config.bits_per_sample = CAEUtil::DataFormatToUsedBits(m_sinkFormat.m_dataFormat);
  config.dither_bits = CAEUtil::DataFormatToDitherBits(m_sinkFormat.m_dataFormat);
  config.channel_layout = CAEUtil::GetAVChannelLayout(m_sinkFormat.m_channelLayout);
  config.channels = m_sinkFormat.m_channelLayout.Count();
  config.sample_rate = m_sinkFormat.m_sampleRate;

  // init sample of silence/noise
  m_sampleOfSilence.pkt = std::make_unique<CSoundPacket>(config, m_sinkFormat.m_frames);
  m_sampleOfSilence.pkt->nb_samples = m_sampleOfSilence.pkt->max_nb_samples;
  if (!passthrough)
    GenerateNoise();
  else
  {
    m_sampleOfSilence.pkt->nb_samples = 0;
    m_sampleOfSilence.pkt->pause_burst_ms = m_sinkFormat.m_streamInfo.GetDuration();
  }

  m_swapState = CHECK_SWAP;

  // Hades: what the device can give back of what was written to it (PcmPause.h): the newest frames
  // written are kept, as many as it holds and a period more
  m_canTakeBack = !passthrough && m_sinkFormat.m_sampleRate > 0 && m_sinkFormat.m_frameSize > 0 &&
                  m_sink->CanTakeBack();
  if (m_canTakeBack)
    m_written.Reset(
        m_sinkFormat.m_frameSize,
        static_cast<unsigned int>(std::ceil(m_sink->GetCacheTotal() * m_sinkFormat.m_sampleRate)) +
            m_sinkFormat.m_frames);
  else
    m_written.Reset(0, 0);
}

void CActiveAESink::CloseSink(const bool drain)
{
  if (!m_sink)
    return;

  // Hades: played out only where it may hold a sound; the silence that the sink writes itself is
  // let go of at once (CSinkSound)
  if (drain && m_sound.Holds(std::chrono::steady_clock::now()))
    m_sink->Drain();
  else if (drain)
    CLog::LogF(
        LOGINFO,
        "the output held only the silence that it is fed while nothing plays: closed without "
        "playing that out (it holds up to {:.0f} ms)",
        m_sink->GetCacheTotal() * 1000.0);
  m_sound.Closed();

  m_sink->Deinitialize();
  m_sink.reset();
  if (!m_reopening)
    ReleaseGpuHold();
}

void CActiveAESink::ReleaseGpuHold()
{
  if (m_gpuHold)
    m_gpuHold->Set(std::string(), false);
}

void CActiveAESink::UpdateGpuHold(bool passthrough)
{
  const auto settings = CServiceBroker::GetSettingsComponent()->GetSettings();
  const bool setting = settings && settings->GetBool(CSettings::SETTING_AUDIOOUTPUT_HADESGPUHOLD);
  if (!setting && !m_gpuHold)
    return; // off, and never on: nothing of this runs

  AE::GPUHOLD::Request request;
  request.setting = setting;
  request.passthrough = passthrough && !m_extReserved;
  const auto type = m_requestedFormat.m_streamInfo.m_type;
  request.hdFormat =
      type == CAEStreamInfo::STREAM_TYPE_TRUEHD || type == CAEStreamInfo::STREAM_TYPE_DTSHD ||
      type == CAEStreamInfo::STREAM_TYPE_DTSHD_MA || type == CAEStreamInfo::STREAM_TYPE_EAC3;
  std::optional<std::string> gpu;
  if (request.setting && request.passthrough && request.hdFormat)
  {
    gpu = AE::GPUHOLD::NvidiaGpuOfAudio(std::string(), m_device);
    if (!gpu)
      CLog::Log(
          LOGINFO,
          "GPU clock hold: the sound of {} is not on an NVIDIA graphics card that runs with the "
          "NVIDIA driver: no clocks are kept",
          m_device);
  }
  request.nvidiaGpu = gpu.has_value();

  const bool wanted = AE::GPUHOLD::Wants(request);
  if (wanted)
    GpuHold();
  if (m_gpuHold)
    m_gpuHold->Set(gpu.value_or(std::string()), wanted);
}

std::chrono::milliseconds CActiveAESink::PacketDuration(const CSoundPacket& packet) const
{
  // Hades: the samples of a passthrough packet are its bytes. As samples, a TrueHD packet of 20 ms
  // kept this thread asleep for 1.28 s, and with it each flush and each try to open the output.
  double ms;
  if (m_requestedFormat.m_dataFormat != AE_FMT_RAW)
    ms = 1000.0 * packet.nb_samples / packet.config.sample_rate;
  else if (packet.nb_samples > 0 &&
           m_requestedFormat.m_streamInfo.m_type != CAEStreamInfo::STREAM_TYPE_NULL)
    ms = m_requestedFormat.m_streamInfo.GetDuration();
  else
    ms = packet.pause_burst_ms;
  return std::min(std::chrono::milliseconds(static_cast<int>(ms)), MAX_PACKET_DURATION);
}

void CActiveAESink::ReturnBuffers(bool unwritten)
{
  Message *msg = nullptr;
  CSampleBuffer *samples;
  while (m_dataPort.ReceiveOutMessage(&msg))
  {
    if (msg->signal == CSinkDataProtocol::SAMPLE)
    {
      samples = *((CSampleBuffer**)msg->data);
      msg->Reply(unwritten ? CSinkDataProtocol::RETURNUNWRITTEN : CSinkDataProtocol::RETURNSAMPLE,
                 &samples, sizeof(CSampleBuffer*));
    }
    msg->Release();
  }
}

void CActiveAESink::SetStreaming(bool streaming, bool paused)
{
  m_extStreaming = streaming;
  m_extPaused = paused;
  // (Hades: a stream that waited for its new place after a seek waits no more, PLACEWAIT)
  m_extPlaceWait = false;
  // (Hades: a pause that kept its sound ends when the stream streams again)
  if (streaming)
    m_extHeldPause = false;
}

// Hades: a stream is paused with its sound kept (HOLD, HOLDPCM). STREAMPAUSED comes right after, but
// the sink may run in between: taken for a stream that streams, a device that is not kept alive was
// filled with silence there, up to all it holds, and the sink then waited for that to play out
// (Drain()) while the resume had come: the sound came back that much after the picture.
void CActiveAESink::SetHeldPause()
{
  SetStreaming(false, true);
  SetSilenceTimer();
  m_extHeldPause = true;
  // (no more of its silence either, where it was about to write some)
  if (m_state == S_TOP_CONFIGURED_SILENCE && m_extSilenceTimer.IsTimePast())
    m_state = S_TOP_CONFIGURED_PLAY;
}

bool CActiveAESink::RanDry(const AEDelayStatus& device) const
{
  return m_streamWrote && (m_silenceAfter || device.GetDelay() <= 0);
}

std::optional<double> CActiveAESink::PlaceMs() const
{
  if (!m_resumeGap)
    return m_heldPlaceMs;
  const std::chrono::duration<double, std::milli> since =
      std::chrono::steady_clock::now() - m_resumeGap->at;
  return m_resumeGap->aheadMs - since.count();
}

std::optional<std::chrono::milliseconds> CActiveAESink::HeldSilenceWait()
{
  // Hades: silence kept low (m_lowSilence)
  if (m_lowSilence && m_sink && (m_needIecPack || m_requestedFormat.m_dataFormat != AE_FMT_RAW))
  {
    AEDelayStatus status;
    m_sink->GetDelay(status);
    double pieceMs{0.0};
    if (m_requestedFormat.m_dataFormat == AE_FMT_RAW)
      pieceMs = m_sampleOfSilence.pkt ? m_sampleOfSilence.pkt->pause_burst_ms : 0;
    else if (m_sampleOfSilence.pkt && m_sinkFormat.m_sampleRate > 0)
      pieceMs = 1000.0 * m_sampleOfSilence.pkt->nb_samples / m_sinkFormat.m_sampleRate;
    const auto wait = AE::PTPAUSE::LowSilenceWaitMs(
        status.GetDelay() * 1000, m_sink->GetCacheTotal() * 1000, PlaceMs(), pieceMs);
    if (!wait)
      return std::nullopt;
    return std::chrono::milliseconds(static_cast<int>(std::ceil(*wait)));
  }
  // Hades: PCM on an output that could not give back what it held (PcmPause.h)
  if (m_extHeldPause && m_sink && m_requestedFormat.m_dataFormat != AE_FMT_RAW && m_heldPcmMs &&
      m_sinkFormat.m_sampleRate > 0 && m_sampleOfSilence.pkt)
  {
    AEDelayStatus status;
    m_sink->GetDelay(status);
    const auto wait = AE::PCMPAUSE::HeldSilenceWaitMs(status.GetDelay() * 1000, *m_heldPcmMs,
                                                      1000.0 * m_sampleOfSilence.pkt->nb_samples /
                                                          m_sinkFormat.m_sampleRate);
    if (!wait)
      return std::nullopt;
    return std::chrono::milliseconds(static_cast<int>(std::ceil(*wait)));
  }
  if (!m_extHeldPause || !m_sink || m_requestedFormat.m_dataFormat != AE_FMT_RAW || !m_needIecPack)
    return std::nullopt;
  AEDelayStatus status;
  m_sink->GetDelay(status);
  const auto wait =
      AE::PTPAUSE::HeldSilenceWaitMs(status.GetDelay() * 1000, m_sink->GetCacheTotal() * 1000,
                                     m_sinkFormat.m_streamInfo.GetDuration());
  if (!wait)
    return std::nullopt;
  return std::chrono::milliseconds(static_cast<int>(std::ceil(*wait)));
}

// Hades: a placed start measured the packet that is about to go out against what the sink has
// (CEngineStats::GetDelayHoldingSilence()): a period of the sink's own silence that started now
// would go before that packet, in no measure. The sink waits for the packet while the device holds
// more than two periods, or LEAST_SILENCE_MS where that is less; then the period goes out, counted,
// so that the device does not run dry (the engine stalled for that long), and the packet makes up for
// it as it comes (MakeUpForSilence()). The choice and the count are one step under the lock of the
// measure.
std::optional<std::chrono::milliseconds> CActiveAESink::PlacedStartWait()
{
  if (!m_stats || !m_sink || !m_sampleOfSilence.pkt || m_sinkFormat.m_sampleRate == 0)
    return std::nullopt;
  // (what OutputSamples() counts first, SinkWrites(); passthrough without the IEC packer adds its
  // pauses to the device, AddPause(), and they are not counted)
  double seconds{0.0};
  if (m_requestedFormat.m_dataFormat != AE_FMT_RAW)
    seconds = static_cast<double>(m_sampleOfSilence.pkt->nb_samples) / m_sinkFormat.m_sampleRate;
  else if (m_needIecPack)
    seconds = m_sampleOfSilence.pkt->pause_burst_ms / 1000;
  else
    return std::nullopt;
  if (m_stats->SinkSilenceMayStart(seconds + m_ownAfter))
    return std::nullopt;
  AEDelayStatus status;
  m_sink->GetDelay(status);
  const double waitMs{status.GetDelay() * 1000 -
                      std::min(2 * seconds * 1000, AE::PTPAUSE::LEAST_SILENCE_MS)};
  if (waitMs >= 1)
    return std::chrono::milliseconds(static_cast<int>(waitMs));
  CLog::Log(LOGINFO,
            "CActiveAESink - the packet of a placed start did not come before the device ran low "
            "({:.1f} ms left): {:.1f} ms of silence go before it, and it makes up for them",
            status.GetDelay() * 1000, seconds * 1000);
  m_stats->SinkSilenceSlips(seconds + m_ownAfter);
  return std::nullopt;
}

// Hades: the packet that a placed start measured is here, and silence of the sink's own went before
// it after the measure (PlacedStartWait()): it would play that much later than where it was put, and
// nothing after it would say so but the average of the sync, which lets it be. PCM takes back from
// the device what it has not played of that silence, and leaves out of the sound what it has, or
// all of it where the output gives nothing back: the frames that would be late, as at any placed
// start. Passthrough shortens the pause that goes before the packet, or leaves packets out until the
// stream is late no more, with a pause for what that was too much (as RawLeaveOut()).
double CActiveAESink::MakeUpForSilence(const CSampleBuffer& samples)
{
  if (!m_stats || !m_sink || m_sinkFormat.m_sampleRate == 0)
    return 0.0;
  const bool raw = m_requestedFormat.m_dataFormat == AE_FMT_RAW;
  const bool sound = samples.pkt->nb_samples > 0;
  const double rate = m_sinkFormat.m_sampleRate;
  double lasts = samples.pkt->nb_samples / rate;
  if (raw)
    lasts = (sound ? m_sinkFormat.m_streamInfo.GetDuration() : samples.pkt->pause_burst_ms) / 1000;
  // (an empty one, left out for the sync, is not the packet)
  if (lasts <= 0.0)
    return 0.0;
  const double late = m_stats->SinkTakes(!raw || sound);
  if (late == 0.0)
    return 0.0;

  AEDelayStatus status;
  double leaveOut = 0.0;
  if (raw)
  {
    // (within a millisecond, as any correction of passthrough: ActiveAESyncLanding.h)
    constexpr double LANDED = 0.001;
    if (late > LANDED)
      leaveOut = sound ? lasts : std::min(late, lasts);
    else if (sound && late < -LANDED)
    {
      m_sink->GetDelay(status);
      m_stats->SinkMadeUp(late, status);
      const double silence = m_sampleOfSilence.pkt->pause_burst_ms;
      m_sampleOfSilence.pkt->pause_burst_ms = -late * 1000;
      OutputSamples(&m_sampleOfSilence);
      m_sampleOfSilence.pkt->pause_burst_ms = silence;
      return 0.0;
    }
    m_sink->GetDelay(status);
    m_stats->SinkMadeUp(sound && leaveOut == 0.0 ? late : leaveOut, status);
  }
  else
  {
    const auto frames = static_cast<unsigned int>(std::max(0L, std::lround(late * rate)));
    const unsigned int own = m_canTakeBack ? std::min(frames, m_written.OwnAtEnd()) : 0;
    const unsigned int tookBack = own > 0 ? m_sink->TakeBack(own) : 0;
    m_written.TakeBack(tookBack);
    const unsigned int left =
        std::min(frames - tookBack, static_cast<unsigned int>(samples.pkt->nb_samples));
    leaveOut = left / rate;
    m_sink->GetDelay(status);
    m_stats->SinkMadeUp(tookBack / rate + leaveOut, status);
  }
  CLog::Log(LOGINFO,
            "CActiveAESink - the packet of a placed start was {:.2f} ms late by the silence that "
            "went before it: {:.2f} ms of the packet are left out for it{}",
            late * 1000, leaveOut * 1000,
            raw ? "" : ", and the rest of the silence is taken back from the device");
  return leaveOut;
}

void CActiveAESink::OutputResumeGap()
{
  const SinkResumeGap& gap = *m_resumeGap;
  if (!m_sink || m_requestedFormat.m_dataFormat != AE_FMT_RAW || !m_needIecPack)
    return;

  // what the device holds now plays before the packet; the picture has moved since the engine
  // reckoned the gap
  AEDelayStatus status;
  m_sink->GetDelay(status);
  const double deviceMs = status.GetDelay() * 1000;
  const double sinceMs =
      std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - gap.at).count();
  const double lateMs = std::max(0.0, deviceMs - (gap.aheadMs - sinceMs));
  double leftMs = AE::PTPAUSE::GapMs(gap.aheadMs, sinceMs, deviceMs);
  CLog::LogF(LOGINFO,
             "the passthrough stream resumes after a pause of {:.0f} ms (the sound played with the "
             "picture stopped less what the picture moved, {:.0f} ms; {:.0f} ms since; the device "
             "holds {:.0f} ms)",
             leftMs, gap.aheadMs, sinceMs, deviceMs);

  // in pauses of a frame of the stream at most, as a correction of the sync has them
  const double silence = m_sampleOfSilence.pkt->pause_burst_ms;
  const double frameMs = m_sinkFormat.m_streamInfo.GetDuration();
  const double outputFrameMs =
      m_sinkFormat.m_sampleRate > 0 ? 1000.0 / m_sinkFormat.m_sampleRate : frameMs;
  std::vector<double> pieces;
  double gapMs = 0;
  for (double piece = AE::PTPAUSE::GapPiece(leftMs, frameMs, outputFrameMs); piece > 0;
       piece = AE::PTPAUSE::GapPiece(leftMs, frameMs, outputFrameMs))
  {
    pieces.push_back(piece);
    gapMs += piece;
    leftMs -= piece;
  }
  // The engine counted the gap as it reckoned it (CActiveAE::ResumeRawStream()) until now: from
  // here, the device as it is and the whole gap that is still to be written. Each piece is taken
  // off as the device holds it (OutputSamples()), and the gap is all counted while it is written.
  m_ownAfter = gapMs / 1000.0;
  m_stats->SinkGap(status, m_ownAfter, lateMs / 1000);
  for (size_t i = 0; i < pieces.size() && !m_extError; ++i)
  {
    m_ownAfter -= pieces[i] / 1000.0;
    m_sampleOfSilence.pkt->pause_burst_ms = pieces[i];
    OutputSamples(&m_sampleOfSilence);
  }
  m_ownAfter = 0.0;
  m_sampleOfSilence.pkt->pause_burst_ms = silence;
}

void CActiveAESink::WantHold()
{
  m_holdWanted = true;
  m_orderWake.Set();
}

void CActiveAESink::WakeForOrder()
{
  m_orderWake.Set();
}

void CActiveAESink::LetHeldPcmGo()
{
  m_lowSilence = false;
  m_heldPlaceMs.reset();
  m_streamWrote = false;
  m_unwrittenHead.clear();
  m_heldPcmMs.reset();
}

// Hades: a PCM stream is paused with its sound kept (PcmPause.h). The device gives back what it has
// not played (the newest frames written, m_written), and what was not written goes back as it is,
// in order: the frames given back that are not the sink's own silence, and what was left of a packet
// whose write the pause stopped, come in the answer; the packets of the queue come back unwritten.
// An output that cannot give back plays out what it holds, which the answer says, and its silence
// is held under that until the stream streams again (HeldSilenceWait()).
void CActiveAESink::HoldPcm(Message* msg)
{
  SinkHeldPcm held;
  held.gapPending = m_resumeGap.has_value();
  m_heldPlaceMs = PlaceMs();
  m_resumeGap.reset();
  m_holdWanted = false;
  m_orderWake.Reset();
  ReturnBuffers(true);
  if (!m_sink || m_requestedFormat.m_dataFormat == AE_FMT_RAW || m_sinkFormat.m_frameSize == 0 ||
      m_sinkFormat.m_sampleRate == 0 || !m_sampleOfSilence.pkt)
  {
    m_unwrittenHead.clear();
    msg->Reply(CSinkControlProtocol::ERR);
    return;
  }

  held.frameSize = m_sinkFormat.m_frameSize;
  held.canTakeBack = m_canTakeBack;
  AEDelayStatus status;
  m_sink->GetDelay(status);
  held.ranDry = !held.gapPending && RanDry(status);
  std::vector<uint8_t> frames;
  if (m_canTakeBack)
  {
    // (all but what it keeps for the sink to write after it, PCMPAUSE::HOLD_KEEP_MS)
    const long inDevice = std::lround((status.GetDelay() - AE::PCMPAUSE::HOLD_KEEP_MS / 1000) *
                                      m_sinkFormat.m_sampleRate);
    const unsigned int wanted =
        inDevice > 0 ? std::min(static_cast<unsigned int>(inDevice), m_written.Frames()) : 0;
    held.tookBack = wanted > 0 ? m_sink->TakeBack(wanted) : 0;
    frames = m_written.TakeBack(held.tookBack);
    m_sink->GetDelay(status);
  }
  held.at = std::chrono::steady_clock::now();
  held.device = status;
  frames.insert(frames.end(), m_unwrittenHead.begin(), m_unwrittenHead.end());
  m_unwrittenHead.clear();
  held.frames = static_cast<unsigned int>(frames.size() / held.frameSize);
  // (what the device gave back of the sound goes on from there)
  held.ranDry &= frames.empty();
  m_lowSilence = held.gapPending || held.ranDry;

  std::vector<uint8_t> reply(sizeof(held) + frames.size());
  memcpy(reply.data(), &held, sizeof(held));
  if (!frames.empty())
    memcpy(reply.data() + sizeof(held), frames.data(), frames.size());

  SetHeldPause();
  // What the device kept (it could not give back, or not all: ALSA through a plugin that cannot
  // rewind) plays out with the picture stopped, and the silence of the pause is held under it, so
  // that at the resume the gap before the sound is never less than nothing. What the device keeps
  // when it gave back all it could, less than a period, is not held under: its silence would stop,
  // and the device run dry (HeldSilenceWait()).
  const double keptMs = status.GetDelay() * 1000;
  const double periodMs = 1000.0 * m_sampleOfSilence.pkt->nb_samples / m_sinkFormat.m_sampleRate;
  if (m_canTakeBack && keptMs <= periodMs)
    m_heldPcmMs.reset();
  else
    m_heldPcmMs = keptMs;
  // (the device holds little now: its silence goes out at once, where it is kept alive)
  m_extTimeout = 0ms;
  msg->Reply(CSinkControlProtocol::ACC, reply.data(), reply.size());
}

// Hades: the first frame kept at a pause of PCM plays when the picture reaches it: the silence that
// goes before it is what played after the picture stopped, less what the picture moved since the
// pause, less what the device holds, to the frame; more silence than that in the device (it was
// kept alive, or opened again with a period of it) is taken back (PcmPause.h, ResumeGapFrames())
void CActiveAESink::OutputResumeGapPcm()
{
  const SinkResumeGap& gap = *m_resumeGap;
  if (!m_sink || m_sinkFormat.m_sampleRate == 0 || !m_sampleOfSilence.pkt)
    return;

  const unsigned int rate = m_sinkFormat.m_sampleRate;
  AEDelayStatus status;
  m_sink->GetDelay(status);
  const double deviceMs = status.GetDelay() * 1000;
  const double sinceMs =
      std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - gap.at).count();
  const long frames = AE::PCMPAUSE::ResumeGapFrames(gap.aheadMs, sinceMs, deviceMs, rate);
  unsigned int tookBack = 0;
  if (frames < 0 && m_canTakeBack)
  {
    const unsigned int wanted = std::min(static_cast<unsigned int>(-frames), m_written.OwnAtEnd());
    tookBack = wanted > 0 ? m_sink->TakeBack(wanted) : 0;
    m_written.TakeBack(tookBack);
  }
  const double lateMs = frames < 0 ? 1000.0 * (-frames - static_cast<long>(tookBack)) / rate : 0.0;
  CLog::LogF(LOGINFO,
             "the PCM stream resumes after {:.2f} ms of silence (what played with the picture "
             "stopped less what the picture moved, {:.2f} ms; {:.2f} ms since; the device held "
             "{:.2f} ms, {:.2f} ms of its silence taken back){}",
             frames > 0 ? 1000.0 * frames / rate : 0.0, gap.aheadMs, sinceMs, deviceMs,
             1000.0 * tookBack / rate,
             lateMs >= 0.5 ? StringUtils::Format(": {:.1f} ms late, the device did not give back "
                                                 "more of its silence",
                                                 lateMs)
                           : std::string());
  if (frames > 0)
  {
    // (counted while it is written, as the gap of passthrough: OutputResumeGap())
    const int whole = m_sampleOfSilence.pkt->max_nb_samples;
    m_ownAfter = static_cast<double>(frames) / rate;
    m_stats->SinkGap(status, m_ownAfter);
    for (long left = frames; left > 0 && !m_extError && !m_holdWanted;)
    {
      const int piece = static_cast<int>(std::min<long>(left, whole));
      m_ownAfter -= static_cast<double>(piece) / rate;
      m_sampleOfSilence.pkt->nb_samples = piece;
      OutputSamples(&m_sampleOfSilence);
      left -= piece;
    }
    m_ownAfter = 0.0;
    m_sampleOfSilence.pkt->nb_samples = whole;
  }
  else
  {
    m_sink->GetDelay(status);
    m_stats->SinkGap(status, 0.0, lateMs / 1000);
  }
}

// Hades: the sink waits for room itself rather than in the write of the device (a period, 50 ms, in
// which the sound went on after a pause came, and the silence of a pause went on after the resume
// came): an order stops the wait (PcmPause.h). At most for as long as the device takes to play all
// that it holds; then the write waits, as before.
bool CActiveAESink::WaitForRoom(unsigned int frames, bool own)
{
  const double cacheMs = m_sink->GetCacheTotal() * 1000;
  const double framesMs = 1000.0 * frames / m_sinkFormat.m_sampleRate;
  const auto until = std::chrono::steady_clock::now() +
                     std::chrono::duration_cast<std::chrono::steady_clock::duration>(
                         std::chrono::duration<double, std::milli>(cacheMs + framesMs));
  for (;;)
  {
    AEDelayStatus status;
    m_sink->GetDelay(status);
    const double waitMs = AE::PCMPAUSE::RoomWaitMs(status.GetDelay() * 1000, framesMs, cacheMs);
    const auto now = std::chrono::steady_clock::now();
    if (waitMs <= 0 || now >= until)
      return true;
    const auto wait =
        std::min(std::chrono::duration_cast<std::chrono::milliseconds>(until - now) + 1ms,
                 std::chrono::milliseconds(static_cast<int>(std::ceil(waitMs))));
    if (m_orderWake.Wait(wait) && (own || m_holdWanted))
      return false;
  }
}

unsigned int CActiveAESink::OutputSamples(CSampleBuffer* samples, double leaveOut)
{
  uint8_t **buffer = samples->pkt->data;
  uint8_t *packBuffer;
  unsigned int frames = samples->pkt->nb_samples;
  double pauseMs = samples->pkt->pause_burst_ms;
  unsigned int totalFrames = frames;
  unsigned int maxFrames;
  int retry = 0;
  unsigned int written = 0;
  AEDelayStatus status;

  if (m_requestedFormat.m_dataFormat == AE_FMT_RAW)
  {
    bool skipSwap = false;
    if (leaveOut > 0) // (Hades)
    {
      frames = 0;
      pauseMs = samples->pkt->nb_samples > 0 ? 0.0 : std::max(0.0, pauseMs - leaveOut * 1000);
    }
    if (m_needIecPack)
    {
      if (frames > 0)
      {
        m_packer->Reset();
        m_packer->Pack(m_sinkFormat.m_streamInfo, buffer[0], frames);
      }
      else if (pauseMs > 0)
      {
        // construct a pause burst if we have already output valid audio
        // (Hades: also while a pause keeps the sound of the stream, or while the stream waits
        // for its new place after a seek, and, with the receiver woken, before the first frame
        // on an output just opened, PassthroughPause.h)
        bool burst = AE::PTPAUSE::AsBursts(m_extStreaming, m_extHeldPause || m_extPlaceWait,
                                           m_packer->HasPackedAudio(), m_wakeReceiver);
        if (!m_packer->PackPause(m_sinkFormat.m_streamInfo, pauseMs, burst))
          skipSwap = true;
      }
      else
        m_packer->Reset();

      unsigned int size = m_packer->GetSize();
      packBuffer = m_packer->GetBuffer();
      buffer = &packBuffer;
      totalFrames = size / m_sinkFormat.m_frameSize;
      frames = totalFrames;

      switch(m_swapState)
      {
        case SKIP_SWAP:
          break;
        case NEED_BYTESWAP:
          if (!skipSwap)
            Endian_Swap16_buf((uint16_t *)buffer[0], (uint16_t *)buffer[0], size / 2);
          break;
        case CHECK_SWAP:
          SwapInit(samples);
          if (m_swapState == NEED_BYTESWAP)
            Endian_Swap16_buf((uint16_t *)buffer[0], (uint16_t *)buffer[0], size / 2);
          break;
        default:
          break;
      }
    }
    else // Android IEC packer (RAW)
    {
      if (samples->pkt->pause_burst_ms > 0)
      {
        m_sink->AddPause(static_cast<unsigned int>(std::lround(samples->pkt->pause_burst_ms)));
        m_sink->GetDelay(status);
        m_stats->UpdateSinkDelay(status, samples->pool ? 1 : 0);
        // Hades: (as below: what the engine sent is played out when the output is closed)
        if (samples != &m_sampleOfSilence && m_sinkFormat.m_sampleRate > 0)
          m_sound.Wrote(std::chrono::steady_clock::now(), status.delay,
                        static_cast<double>(m_sinkFormat.m_frames) / m_sinkFormat.m_sampleRate);
        return status.delay * 1000;
      }
    }
  }

  // Hades: the sink's own sound is in no count of the engine while it is written, and the write
  // waits for room in the device (CEngineStats::SinkWrites()): it is counted until the device
  // holds it, with what is left of a gap after it
  const bool own{samples == &m_sampleOfSilence};
  const auto ownLeft = [&](unsigned int framesLeft)
  {
    return (own && m_sinkFormat.m_sampleRate > 0
                ? static_cast<double>(framesLeft) / m_sinkFormat.m_sampleRate
                : 0.0) +
           m_ownAfter;
  };
  if (own)
    m_stats->SinkWrites(ownLeft(totalFrames));
  else
    m_streamWrote |= totalFrames > 0;
  if (totalFrames > 0)
    m_silenceAfter = own;
  // Hades: frames of PCM left out (MakeUpForSilence()): done with, and not written
  if (leaveOut > 0 && m_requestedFormat.m_dataFormat != AE_FMT_RAW)
  {
    const unsigned int skipped = std::min(
        frames, static_cast<unsigned int>(std::lround(leaveOut * m_sinkFormat.m_sampleRate)));
    frames -= skipped;
    m_sink->GetDelay(status);
    m_stats->UpdateSinkDelay(status, samples->pool ? skipped : 0, m_ownAfter);
  }

  int framesOrPackets;

  // Hades: PCM on an output that can give back what it holds (PcmPause.h): the sink waits for room
  // itself, and a pause or a resume stops the wait; what it writes is kept for the device to give
  // back. What is left of a packet of the engine whose write a pause stopped goes back with it.
  const bool keeps{m_requestedFormat.m_dataFormat != AE_FMT_RAW && m_canTakeBack};
  bool stopped{false};

  while (frames > 0)
  {
    maxFrames = std::min(frames, m_sinkFormat.m_frames);
    if (keeps && !WaitForRoom(maxFrames, own))
    {
      if (!own)
        m_unwrittenHead.insert(
            m_unwrittenHead.end(),
            buffer[0] + static_cast<size_t>(totalFrames - frames) * m_sinkFormat.m_frameSize,
            buffer[0] + static_cast<size_t>(totalFrames) * m_sinkFormat.m_frameSize);
      stopped = true;
      break;
    }
    written = m_sink->AddPackets(buffer, maxFrames, totalFrames - frames);
    if (written == 0)
    {
      CThread::Sleep(
          std::chrono::milliseconds(500 * m_sinkFormat.m_frames / m_sinkFormat.m_sampleRate));
      retry++;
      if (retry > 4)
      {
        m_extError = true;
        CLog::Log(LOGERROR, "CActiveAESink::OutputSamples - failed");
        framesOrPackets = frames;
        if (m_requestedFormat.m_dataFormat == AE_FMT_RAW)
          framesOrPackets = 1;
        m_stats->SinkFailed(samples->pool ? framesOrPackets : 0);
        return 0;
      }
      else
        continue;
    }
    else if (written > maxFrames)
    {
      m_extError = true;
      CLog::Log(LOGERROR, "CActiveAESink::OutputSamples - sink returned error");
      framesOrPackets = frames;
      if (m_requestedFormat.m_dataFormat == AE_FMT_RAW)
        framesOrPackets = 1;
      m_stats->SinkFailed(samples->pool ? framesOrPackets : 0);
      return 0;
    }
    if (keeps)
      m_written.Add(buffer[0] +
                        static_cast<size_t>(totalFrames - frames) * m_sinkFormat.m_frameSize,
                    written, own);
    frames -= written;

    m_sink->GetDelay(status);

    if (m_requestedFormat.m_dataFormat != AE_FMT_RAW)
      m_stats->UpdateSinkDelay(status, samples->pool ? written : 0, ownLeft(frames));
  }

  if (stopped)
  {
    if (own) // (Hades)
      m_stats->SinkSilenceStopped(static_cast<double>(frames) / m_sinkFormat.m_sampleRate);
    m_sink->GetDelay(status);
    m_stats->UpdateSinkDelay(status, 0, ownLeft(0));
  }

  if (m_requestedFormat.m_dataFormat == AE_FMT_RAW)
  {
    // A packet dropped for a/v sync has no frames and never enters the loop above. Query the
    // sink anyway, otherwise the engine is told the sink holds no audio at all and the next
    // sync error measurements are off by the whole sink delay.
    if (totalFrames == 0)
      m_sink->GetDelay(status);
    // (Hades: a packet left out for the sync was not counted by the engine, CActiveAE::RunStages())
    const bool counted{samples->pool &&
                       (samples->pkt->nb_samples > 0 || samples->pkt->pause_burst_ms > 0)};
    m_stats->UpdateSinkDelay(status, counted ? 1 : 0, ownLeft(0));
  }

  // Hades: the sound flows again (m_lowSilence)
  if (!own && status.GetDelay() * 1000 > AE::PTPAUSE::LOW_SILENCE_MS)
    m_lowSilence = false;

  // Hades: a sound (anything but the sink's own silence) went to the device: the output is played
  // out when it is closed, until that has been heard (CSinkSound)
  if (samples != &m_sampleOfSilence && m_sinkFormat.m_sampleRate > 0)
    m_sound.Wrote(std::chrono::steady_clock::now(), status.delay,
                  static_cast<double>(m_sinkFormat.m_frames) / m_sinkFormat.m_sampleRate);

  return status.delay * 1000;
}

void CActiveAESink::SwapInit(CSampleBuffer* samples)
{
  if ((m_requestedFormat.m_dataFormat == AE_FMT_RAW) && CAEUtil::S16NeedsByteSwap(AE_FMT_S16NE, m_sinkFormat.m_dataFormat))
  {
    m_swapState = NEED_BYTESWAP;
  }
  else
    m_swapState = SKIP_SWAP;
}

#define PI 3.1415926536f

void CActiveAESink::GenerateNoise()
{
  int nb_floats = m_sampleOfSilence.pkt->max_nb_samples;
  nb_floats *= m_sampleOfSilence.pkt->config.channels;
  size_t size = nb_floats*sizeof(float);

  float *noise = static_cast<float*>(KODI::MEMORY::AlignedMalloc(size, 32));
  if (!noise)
    throw std::bad_alloc();

  if (!m_streamNoise)
    memset(noise, 0, size);
  else
  {
    float R1, R2;
    for(int i = 0; i < nb_floats; i++)
    {
      do
      {
        R1 = (float) rand() / (float) RAND_MAX;
        R2 = (float) rand() / (float) RAND_MAX;
      }
      while(R1 == 0.0f);

      noise[i] = sqrt( -2.0f * log( R1 )) * cos( 2.0f * PI * R2 ) * 0.00001f;
    }
  }

  SampleConfig config = m_sampleOfSilence.pkt->config;
  std::unique_ptr<IAEResample> resampler =
      CAEResampleFactory::Create(AERESAMPLEFACTORY_QUICK_RESAMPLE);

  SampleConfig dstConfig, srcConfig;
  dstConfig.channel_layout = config.channel_layout;
  dstConfig.channels = config.channels;
  dstConfig.sample_rate = config.sample_rate;
  dstConfig.fmt = config.fmt;
  dstConfig.bits_per_sample = config.bits_per_sample;
  dstConfig.dither_bits = config.dither_bits;

  srcConfig.channel_layout = config.channel_layout;
  srcConfig.channels = config.channels;
  srcConfig.sample_rate = config.sample_rate;
  srcConfig.fmt = AV_SAMPLE_FMT_FLT;
  srcConfig.bits_per_sample = CAEUtil::DataFormatToUsedBits(m_sinkFormat.m_dataFormat);
  srcConfig.dither_bits = CAEUtil::DataFormatToDitherBits(m_sinkFormat.m_dataFormat);

  // Hades: where the resampler does not open, the packet is silence, as without noise: what
  // av_samples_alloc() left in it was sent otherwise
  if (resampler->Init(dstConfig, srcConfig, false, false, M_SQRT1_2, M_SQRT1_2, nullptr,
                      AE_QUALITY_UNKNOWN, false, 0.0))
    resampler->Resample(m_sampleOfSilence.pkt->data, m_sampleOfSilence.pkt->max_nb_samples,
                        (uint8_t**)&noise, m_sampleOfSilence.pkt->max_nb_samples, 1.0);
  else
  {
    CLog::Log(LOGERROR, "CActiveAESink::{} - the resampler did not open: silence without noise",
              __FUNCTION__);
    av_samples_set_silence(m_sampleOfSilence.pkt->data, 0, m_sampleOfSilence.pkt->max_nb_samples,
                           config.channels, config.fmt);
  }

  KODI::MEMORY::AlignedFree(noise);
}

void CActiveAESink::SetSilenceTimer()
{
  if (m_extStreaming)
    m_extSilenceTimeout = XbmcThreads::EndTime<decltype(m_extSilenceTimeout)>::Max();
  else if (m_extAppFocused) // handles no playback/GUI and playback in pause and seek
  {
    // only true with AudioTrack RAW + passthrough + DTSHD formats
    const bool noSilenceOnPause =
        !m_needIecPack && m_requestedFormat.m_dataFormat == AE_FMT_RAW &&
        (m_sinkFormat.m_streamInfo.m_type == CAEStreamInfo::STREAM_TYPE_DTSHD_MA ||
         m_sinkFormat.m_streamInfo.m_type == CAEStreamInfo::STREAM_TYPE_DTSHD);

    if (noSilenceOnPause)
      m_extSilenceTimeout = 0ms;
    // Hades: a pause keeps the output open for as long as it lasts, unless it is kept alive for no
    // time at all ("Off"): a receiver would otherwise have to find the stream again on the resume,
    // and the sound would come back seconds after the picture
    else if (m_extPaused && m_silenceTimeOut > std::chrono::minutes::zero())
      m_extSilenceTimeout = XbmcThreads::EndTime<decltype(m_extSilenceTimeout)>::Max();
    else
      m_extSilenceTimeout = m_silenceTimeOut;
  }
  else
  {
    m_extSilenceTimeout = 0ms;
  }

  m_extSilenceTimer.Set(m_extSilenceTimeout);
}
