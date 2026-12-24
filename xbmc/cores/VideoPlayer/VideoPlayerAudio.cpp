/*
 *  Copyright (C) 2005-2018 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "VideoPlayerAudio.h"

#include "DVDCodecs/Audio/DVDAudioCodec.h"
#include "DVDCodecs/DVDFactoryCodec.h"
#include "DiscPipSound.h"
#include "LivePassthrough.h"
#include "ServiceBroker.h"
#include "cores/AudioEngine/Interfaces/AE.h"
#include "cores/AudioEngine/Utils/AEUtil.h"
#include "cores/AudioEngine/Utils/AudioSettingsWatch.h"
#include "cores/AudioEngine/Utils/DTSFirstFrame.h"
#include "cores/AudioEngine/Utils/DownmixLevels.h"
#include "cores/DataCacheCore.h"
#include "cores/VideoPlayer/Interface/DemuxPacket.h"
#include "settings/AdvancedSettings.h"
#include "settings/Settings.h"
#include "settings/SettingsComponent.h"
#include "settings/lib/SettingsManager.h"
#include "utils/HadesPlayerInfo.h"
#include "utils/MathUtils.h"
#include "utils/StringUtils.h"
#include "utils/log.h"

#include <atomic>
#include <mutex>

#ifdef TARGET_RASPBERRY_PI
#include "platform/linux/RBP.h"
#endif

#include <sstream>
#include <iomanip>
#include <math.h>

using namespace std::chrono_literals;

namespace
{
// An audio engine that lost its sink at a change of the display mode, or that is starting, has it
// back within this time: longer than its own first retries (after 0.5, 1 and 2 seconds).
constexpr auto OUTPUT_GRACE = 5s;
constexpr auto OUTPUT_RETRY = 500ms;
// Hades: ... while the audio engine is suspended, setting its outputs up again: a stream is refused
// at once (CActiveAE::MakeStream()), and the stream is made as soon as the engine is back
constexpr auto OUTPUT_RETRY_SUSPENDED = 25ms;
// An engine that is without its sink for less than this (it opens it again after a change of
// the display mode) serves the stream when it has it back: nothing is dropped for it.
constexpr auto NO_SINK_SETTLE = 1500ms;
// A frame without an output is dropped when the clock is this near to it, about the time that
// the output would have needed it; and when the clock is this far behind it, which no queue
// explains (the clock jumped back): it would wait while the queue fills up.
constexpr double DROP_AHEAD = DVD_MSEC_TO_TIME(100);
constexpr double DROP_FAR = DVD_MSEC_TO_TIME(10000);
} // unnamed namespace

namespace
{
// Hades: the codecs whose packets say something of their presentation (AudioPresentation.h)
KODI::AE::PRESENTATION::Codec PresentationCodec(AVCodecID codec)
{
  using KODI::AE::PRESENTATION::Codec;
  switch (codec)
  {
    case AV_CODEC_ID_AC3:
      return Codec::AC3;
    case AV_CODEC_ID_EAC3:
      return Codec::EAC3;
    case AV_CODEC_ID_TRUEHD:
      return Codec::TRUEHD;
    case AV_CODEC_ID_DTS:
      return Codec::DTS;
    default:
      return Codec::NONE;
  }
}

// ... and what is known of it, for the player information (Player.Process(audio.object.count) and
// the others)
void PublishPresentation(const KODI::AE::PRESENTATION::Facts& facts)
{
  CDataCacheCore::SAudioPresentation presentation;
  if (facts.objects)
  {
    presentation.objects = true;
    presentation.bedChannels = facts.objects->bed.Channels();
    presentation.bedName = facts.objects->bed.Name();
    presentation.dynamicObjects = facts.objects->dynamic;
  }
  if (facts.dialnorm && facts.dialnorm->kind == KODI::AE::PRESENTATION::Dialnorm::Kind::LEVEL)
    presentation.dialogueLevel = facts.dialnorm->value;
  else if (facts.dialnorm)
    presentation.dialnormGain = facts.dialnorm->value;
  CServiceBroker::GetDataCacheCore().SetAudioPresentation(std::move(presentation));
}
} // namespace

class CDVDMsgAudioCodecChange : public CDVDMsg
{
public:
  CDVDMsgAudioCodecChange(const CDVDStreamInfo& hints,
                          std::unique_ptr<CDVDAudioCodec> codec,
                          bool livePassthrough,
                          const LIVEAUDIO::SETTINGS::SGenerations& settings,
                          uint64_t ticket,
                          bool decodeForDiscPip)
    : CDVDMsg(GENERAL_STREAMCHANGE),
      m_codec(std::move(codec)),
      m_hints(hints),
      m_livePassthrough(livePassthrough),
      m_settings(settings),
      m_ticket(ticket),
      m_decodeForDiscPip(decodeForDiscPip)
  {}
  ~CDVDMsgAudioCodecChange() override = default;

  std::unique_ptr<CDVDAudioCodec> m_codec;
  CDVDStreamInfo  m_hints;
  bool m_livePassthrough; //!< Hades: see CVideoPlayerAudio::m_livePassthrough
  LIVEAUDIO::SETTINGS::SGenerations m_settings; //!< Hades: see CVideoPlayerAudio::m_settingsSeen
  const uint64_t m_ticket;
  const bool m_decodeForDiscPip; //!< Hades: see CDiscPipFilm
};

CVideoPlayerAudio::CVideoPlayerAudio(CDVDClock* pClock,
                                     CDVDMessageQueue& parent,
                                     CProcessInfo& processInfo,
                                     double messageQueueTimeSize)
  : CThread("VideoPlayerAudio"),
    IDVDStreamPlayerAudio(processInfo),
    m_messageQueue("audio"),
    m_messageParent(parent),
    m_audioSink(pClock)
{
  m_pClock = pClock;
  m_audioClock = 0;
  m_speed.store(DVD_PLAYSPEED_NORMAL, std::memory_order_relaxed);
  m_stalled.store(true, std::memory_order_relaxed);
  m_paused = false;
  m_syncState = IDVDStreamPlayer::SYNC_STARTING;
  m_synctype = SYNC_DISCON;
  m_prevsynctype = -1;
  m_prevskipped = false;
  m_maxspeedadjust = 0.0;

  // allows max bitrate of 18 Mbit/s (TrueHD max peak) during m_messageQueueTimeSize seconds
  m_messageQueue.SetMaxDataSize(18 * messageQueueTimeSize / 8 * 1024 * 1024);
  m_messageQueue.SetMaxTimeSize(messageQueueTimeSize);

  m_disconAdjustTimeMs = processInfo.GetMaxPassthroughOffSyncDuration();

  // Hades: the settings that decide whether and how the stream passes through, and how it is
  // decoded, are counted by one listener for the whole process (AudioSettingsWatch.h). This player
  // is not a callback of the settings manager: one that is destroyed while a setting changes on
  // another thread would be called all the same.
  CServiceBroker::GetSettingsComponent()->GetSettings()->GetSettingsManager()->RegisterCallback(
      &LIVEAUDIO::SETTINGS::CWatch::Get(), LIVEAUDIO::SETTINGS::CWatch::Settings());
}

CVideoPlayerAudio::~CVideoPlayerAudio()
{
  StopThread();

  // close the stream, and don't wait for the audio to be finished
  // CloseStream(true);
}

namespace
{
// Hades: why a stream that could pass through (AC-3, E-AC-3, DTS, TrueHD) does not, in words, from
// the settings that ActiveAE asks (CActiveAE::SupportsRaw()); what is left is the output: the
// passthrough device, or what the display or receiver says it takes (its ELD). (A line of the
// decision is CroqueMr's idea, R1.0.0 RC3.)
const char* PassthroughCodecName(AVCodecID codec, int profile)
{
  switch (codec)
  {
    case AV_CODEC_ID_AC3:
      return "AC-3";
    case AV_CODEC_ID_EAC3:
      return "E-AC-3";
    case AV_CODEC_ID_TRUEHD:
      return "TrueHD";
    case AV_CODEC_ID_DTS:
      return profile == AV_PROFILE_DTS_HD_MA || profile == AV_PROFILE_DTS_HD_MA_X ||
                     profile == AV_PROFILE_DTS_HD_MA_X_IMAX
                 ? "DTS-HD MA"
                 : profile == AV_PROFILE_DTS_HD_HRA ? "DTS-HD HRA" : "DTS";
    default:
      return nullptr;
  }
}

std::string PassthroughRefusal(AVCodecID codec, int profile)
{
  const auto settings = CServiceBroker::GetSettingsComponent()->GetSettings();
  if (!settings->GetBool(CSettings::SETTING_AUDIOOUTPUT_PASSTHROUGH))
    return "\"Allow passthrough\" is off (Settings > System > Audio)";
  const char* setting = nullptr;
  const char* name = nullptr;
  switch (codec)
  {
    case AV_CODEC_ID_AC3:
      setting = CSettings::SETTING_AUDIOOUTPUT_AC3PASSTHROUGH;
      name = "Dolby Digital (AC3) capable receiver";
      break;
    case AV_CODEC_ID_EAC3:
      setting = CSettings::SETTING_AUDIOOUTPUT_EAC3PASSTHROUGH;
      name = "Dolby Digital Plus (E-AC3) capable receiver";
      break;
    case AV_CODEC_ID_TRUEHD:
      setting = CSettings::SETTING_AUDIOOUTPUT_TRUEHDPASSTHROUGH;
      name = "Dolby TrueHD capable receiver";
      break;
    case AV_CODEC_ID_DTS:
      if (!settings->GetBool(CSettings::SETTING_AUDIOOUTPUT_DTSPASSTHROUGH))
        return "\"DTS capable receiver\" is off (Settings > System > Audio)";
      if (profile == AV_PROFILE_DTS_HD_MA || profile == AV_PROFILE_DTS_HD_MA_X ||
          profile == AV_PROFILE_DTS_HD_MA_X_IMAX || profile == AV_PROFILE_DTS_HD_HRA)
      {
        setting = CSettings::SETTING_AUDIOOUTPUT_DTSHDPASSTHROUGH;
        name = "DTS-HD capable receiver";
      }
      break;
    default:
      break;
  }
  if (setting && !settings->GetBool(setting))
    return StringUtils::Format("\"{}\" is off (Settings > System > Audio)", name);
  return "the output does not take it (the passthrough device, or what the display or receiver "
         "on it says it takes)";
}
} // namespace

bool CVideoPlayerAudio::OpenStream(CDVDStreamInfo hints)
{
  CLog::Log(LOGINFO, "Finding audio codec for: {}", hints.codec);
  // Hades: the counts of the audio settings that the stream follows, before any of them is read
  // for the codec: a setting changed before this (between two files of a list) is in the codec,
  // and is not applied to it again at its first frame
  const LIVEAUDIO::SETTINGS::SGenerations settings = LIVEAUDIO::SETTINGS::CWatch::Get().Now();
  // Hades: whether the audio of a realtime (live) stream may pass through, read once for the
  // stream (see LivePassthrough.h)
  const bool livePassthrough = CServiceBroker::GetSettingsComponent()->GetSettings()->GetBool(
      CSettings::SETTING_AUDIOOUTPUT_HADESLIVEPASSTHROUGH);
  CLog::Log(LOGINFO, "CVideoPlayerAudio: the audio of a live stream {}",
            livePassthrough ? "may pass through" : "is decoded (no passthrough on live streams)");
  const bool syncToDisplay = CServiceBroker::GetSettingsComponent()->GetSettings()->GetBool(
      CSettings::SETTING_VIDEOPLAYER_USEDISPLAYASCLOCK);
  bool allowpassthrough = LIVEAUDIO::MayPassThrough(syncToDisplay, livePassthrough,
                                                    m_processInfo.IsRealtimeStream(), false);
  // (Hades: not while the commentary of a disc is to be added to it)
  const bool decodeForDiscPip = m_discPip.Decodes();
  if (decodeForDiscPip)
    allowpassthrough = false;

  CAEStreamInfo::DataType streamType =
      m_audioSink.GetPassthroughStreamType(hints.codec, hints.samplerate, hints.profile);
  // Hades: say so when "Sync playback to display" is what keeps this audio from passing through
  // (as Kodi does it; the player information says it too)
  const bool syncKeeps = LIVEAUDIO::SyncToDisplayKeepsPassthrough(
      syncToDisplay, streamType != CAEStreamInfo::STREAM_TYPE_NULL);
  if (syncKeeps)
    CLog::Log(LOGINFO,
              "CVideoPlayerAudio: this audio is decoded to PCM, not passed through: \"Sync playback "
              "to display\" is on (Settings > Player > Videos), and with it Kodi adjusts the speed "
              "of the sound to the display's clock, which it cannot do with sound that is passed "
              "through. Turn it off to pass this audio through");
  std::unique_ptr<CDVDAudioCodec> codec = CDVDFactoryCodec::CreateAudioCodec(
      hints, m_processInfo, allowpassthrough, m_processInfo.AllowDTSHDDecode(), streamType);
  if(!codec)
  {
    CLog::Log(LOGERROR, "Unsupported audio codec");
    return false;
  }
  // Hades: whether this audio passes through, and why not (once for each stream that is opened)
  if (const char* name = PassthroughCodecName(hints.codec, hints.profile))
  {
    if (codec->NeedPassthrough())
      CLog::Log(LOGINFO, "CVideoPlayerAudio: {} at {} Hz passes through", name, hints.samplerate);
    else
      CLog::Log(LOGINFO, "CVideoPlayerAudio: {} at {} Hz is decoded to PCM: {}", name,
                hints.samplerate,
                streamType == CAEStreamInfo::STREAM_TYPE_NULL
                    ? PassthroughRefusal(hints.codec, hints.profile)
                : !allowpassthrough ? std::string("the player does not allow it for this stream "
                                                  "(the lines above say why)")
                                    : std::string("the passthrough decoder could not open it"));
  }

  // Retire the previous stream now. Frames still in its queue cannot claim the new output.
  const uint64_t ticket = CServiceBroker::GetDataCacheCore().BeginPlayerAudio(syncKeeps);
  if(m_messageQueue.IsInited())
  {
    {
      std::unique_lock lock(m_reportLock);
      m_streamChange = true;
    }
    m_messageQueue.Put(std::make_shared<CDVDMsgAudioCodecChange>(hints, std::move(codec),
                                                                 livePassthrough, settings, ticket,
                                                                 decodeForDiscPip),
                       0);
  }
  else
  {
    m_outputTicket = ticket;
    OpenStream(hints, std::move(codec), livePassthrough, settings, decodeForDiscPip);
    m_messageQueue.Init();
    CLog::Log(LOGINFO, "Creating audio thread");
    Create();
  }
  return true;
}

void CVideoPlayerAudio::OpenStream(CDVDStreamInfo& hints,
                                   std::unique_ptr<CDVDAudioCodec> codec,
                                   bool livePassthrough,
                                   const LIVEAUDIO::SETTINGS::SGenerations& settings,
                                   bool decodeForDiscPip)
{
  m_discPip.Begin(decodeForDiscPip);
  m_pAudioCodec = std::move(codec);
  m_livePassthrough = livePassthrough;
  m_settingsSeen = settings;
  m_centreLevelSaid = -1.0;
  m_surroundLevelSaid = -1.0;

  m_processInfo.ResetAudioCodecInfo();
  m_outputReported = false;
  m_streamInfoSaid = false;
  m_streamInfoSaidAgain = false;

  /* store our stream hints */
  m_streaminfo = hints;
  m_hintChannels = hints.channels; // (Hades: SwitchCodecIfNeeded())
  // Hades: see m_dtsFirstFrame
  m_dtsHeld.clear();
  m_dtsFirstFrame.reset();
  if (hints.codec == AV_CODEC_ID_DTS && !KODI::AE::CDTSFirstFrame::Known(hints.profile))
    m_dtsFirstFrame = std::make_unique<KODI::AE::CDTSFirstFrame>();
  m_presentation.Reset(PresentationCodec(hints.codec));
  PublishPresentation(m_presentation.Get());

  /* update codec information from what codec gave out, if any */
  int channelsFromCodec   = m_pAudioCodec->GetFormat().m_channelLayout.Count();
  int samplerateFromCodec = m_pAudioCodec->GetFormat().m_sampleRate;

  if (channelsFromCodec > 0)
    m_streaminfo.channels = channelsFromCodec;
  if (samplerateFromCodec > 0)
    m_streaminfo.samplerate = samplerateFromCodec;

  /* check if we only just got sample rate, in which case the previous call
   * to CreateAudioCodec() couldn't have started passthrough */
  if (hints.samplerate != m_streaminfo.samplerate)
    SwitchCodecIfNeeded();

  m_audioClock = 0;
  m_hasAudioTimestamp = false;
  m_stalled.store(m_messageQueue.GetPacketCount(CDVDMsg::DEMUXER_PACKET) == 0,
                  std::memory_order_relaxed);
  // a new stream: its output is judged from scratch
  m_outputFailed = false;
  m_outputAccepted = false;
  m_outputFailingSince.reset();
  m_noSinkSeen.reset();
  m_noSinkSince.reset();
  m_streamChange = false;

  m_prevsynctype = -1;
  m_synctype = SYNC_DISCON;
  const bool syncToDisplay = CServiceBroker::GetSettingsComponent()->GetSettings()->GetBool(
      CSettings::SETTING_VIDEOPLAYER_USEDISPLAYASCLOCK);
  if (LIVEAUDIO::ResampleAtOpen(syncToDisplay, m_livePassthrough, m_processInfo.IsRealtimeStream(),
                                m_pAudioCodec->NeedPassthrough()))
    m_synctype = SYNC_RESAMPLE;

  if (m_synctype == SYNC_DISCON)
    CLog::LogF(LOGINFO, "Allowing max Out-Of-Sync Value of {} ms", m_disconAdjustTimeMs);

  m_prevskipped = false;

  m_maxspeedadjust = 5.0;

  m_messageParent.Put(std::make_shared<CDVDMsg>(CDVDMsg::PLAYER_AVCHANGE));
  m_syncState = IDVDStreamPlayer::SYNC_STARTING;
}

void CVideoPlayerAudio::CloseStream(bool bWaitForBuffers)
{
  Close(bWaitForBuffers, true);
}

void CVideoPlayerAudio::CloseStreamForNext(bool bWaitForBuffers)
{
  Close(bWaitForBuffers, false);
}

void CVideoPlayerAudio::Close(bool bWaitForBuffers, bool end)
{
  bool bWait = bWaitForBuffers && m_speed > 0 && !CServiceBroker::GetActiveAE()->IsSuspended();

  // wait until buffers are empty
  if (bWait)
  {
    // Finish the last complete unit on the audio thread, before the drain barrier.
    m_messageQueue.Put(std::make_shared<CDVDMsg>(CDVDMsg::GENERAL_EOF));
    m_messageQueue.WaitUntilEmpty();
    bWait = !m_messageQueue.ReceivedAbortRequest();
  }

  // send abort message to the audio queue
  m_messageQueue.Abort();
  // Hades: and stop what the thread is giving the audio engine, when the end is not to be played
  // out: it waited for room for as long as the delay, its packet and 2 s more, and with the engine
  // suspended (the display reset as a video closes, the output of Dolby Vision given back) no room
  // came, while the interface waited for this thread to end (about 4 s with FreeStream())
  if (!bWait)
    m_audioSink.AbortForClose();

  CLog::Log(LOGINFO, "Waiting for audio thread to exit");

  // shut down the adio_decode thread and wait for it
  StopThread(); // will set this->m_bStop to true
  m_dtsHeld.clear(); // (Hades: see m_dtsFirstFrame)
  m_dtsFirstFrame.reset();

  // destroy audio device
  CLog::Log(LOGINFO, "Closing audio device");
  if (bWait)
  {
    m_bStop = false;
    m_audioSink.Drain();
    m_bStop = true;
  }
  else
  {
    m_audioSink.Flush();
  }

  // Hades: the engine waits for what the device still has before it gives the output back to the
  // sounds of the interface (PCM 2.0); a stream that is not the end waits 1 s more, for the one
  // that follows: of the same format, it plays on the output as it is (a receiver locks on to
  // nothing new); of another, the output is opened once, for it
  ReportOutput(false);
  m_audioSink.Destroy(end);
  m_outputWorks = false;
  m_outputFailed = false;
  m_outputAccepted = false;
  m_outputFailingSince.reset();
  m_noSinkSeen.reset();
  m_noSinkSince.reset();

  // uninit queue
  m_messageQueue.End();

  CLog::Log(LOGINFO, "Deleting audio codec");
  if (m_pAudioCodec)
  {
    m_pAudioCodec->Dispose();
    m_pAudioCodec.reset();
  }
  m_presentation.Reset(KODI::AE::PRESENTATION::Codec::NONE);
  PublishPresentation(m_presentation.Get());
}

void CVideoPlayerAudio::OnStartup()
{
}

void CVideoPlayerAudio::UpdatePlayerInfo()
{
  std::ostringstream s;
  s << "aq:" << std::setw(2) << std::min(99, m_messageQueue.GetLevel());
  s << "% " << std::fixed << std::setprecision(3) << m_messageQueue.GetTimeSize();
  s << "s, Kb/s:" << std::fixed << std::setprecision(2) << m_audioStats.GetBitrate() / 1024.0;

  // print a/v discontinuity adjustments counter when audio is not resampled (passthrough mode)
  if (m_synctype == SYNC_DISCON)
    s << ", a/v corrections (" << m_disconAdjustTimeMs << "ms): " << m_disconAdjustCounter;

  //print the inverse of the resample ratio, since that makes more sense
  //if the resample ratio is 0.5, then we're playing twice as fast
  else if (m_synctype == SYNC_RESAMPLE)
    s << ", rr:" << std::fixed << std::setprecision(5) << 1.0 / m_audioSink.GetResampleRatio();

  SInfo info;
  info.info        = s.str();
  info.pts         = m_audioSink.GetPlayingPts();
  info.passthrough = m_pAudioCodec && m_pAudioCodec->NeedPassthrough();

  {
    std::unique_lock lock(m_info_section);
    m_info = info;
  }

  m_processInfo.SetAudioLiveBitRate(m_audioStats.GetBitrate());
  m_processInfo.SetAudioQueueLevel(std::min(99, m_messageQueue.GetLevel()));
  m_processInfo.SetAudioQueueDataLevel(std::min(99, m_messageQueue.GetLevel(true)));
  // (Hades: what the stream is, told again where the audio engine cleared it)
  KeepStreamInfo();
}

void CVideoPlayerAudio::Process()
{
  CLog::Log(LOGINFO, "running thread: CVideoPlayerAudio::Process()");

  DVDAudioFrame audioframe;
  audioframe.nb_frames = 0;
  audioframe.framesOut = 0;
  m_audioStats.Start();
  m_disconAdjustCounter = 0;

  bool onlyPrioMsgs = false;

  while (!m_bStop)
  {
    std::shared_ptr<CDVDMsg> pMsg;
    auto timeout = std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::duration<double, std::ratio<1>>(m_audioSink.GetCacheTime()));

    // without an output there is no cache to wait for: do not spin while waiting for messages
    if (m_outputFailingSince && timeout < 10ms)
      timeout = 10ms;

    // read next packet and return -1 on error
    int priority = 1;
    const int currentSpeed = m_speed;
    const bool playable =
        m_processInfo.IsTempoAllowed(static_cast<float>(currentSpeed) / DVD_PLAYSPEED_NORMAL);
    if (m_syncState == IDVDStreamPlayer::SYNC_STARTING || playable ||
        currentSpeed < DVD_PLAYSPEED_PAUSE ||
        (currentSpeed > DVD_PLAYSPEED_NORMAL && m_audioClock < m_pClock->GetClock()))
      priority = 0;

    const bool waiting = m_paused || m_syncState == IDVDStreamPlayer::SYNC_WAITSYNC;
    if (waiting)
      priority = 1;

    if (onlyPrioMsgs)
    {
      priority = 1;
      timeout = 0ms;
    }

    std::shared_ptr<CDVDMsgDemuxerPacket> following;
    const bool eac3 = m_pAudioCodec && m_streaminfo.codec == AV_CODEC_ID_EAC3 &&
                      m_pAudioCodec->NeedPassthrough();
    // A closing player cannot wait for the next resume or resync. Let the
    // queue handle any such control already present before canceling the drain.
    MsgQueueReturnCode ret = m_messageQueue.Get(
        pMsg, timeout, priority, eac3 && !priority ? &following : nullptr, waiting || !playable);

    // A priority control can arrive between EOF and the last output.
    // Keep the drain request until the decoder gets its turn before the
    // normal queue reaches the closing barrier.
    onlyPrioMsgs = onlyPrioMsgs && ret == MSGQ_OK && priority > 0;

    if (MSGQ_IS_ERROR(ret))
    {
      if (!m_messageQueue.ReceivedAbortRequest())
        CLog::Log(LOGERROR, "MSGQ_IS_ERROR returned true ({})", ret);

      break;
    }
    else if (ret == MSGQ_TIMEOUT)
    {
      // Hades: while the stream is paused for a speed without sound (a pause, fast forward or
      // rewind; SETSPEED pauses it), the frames of the decoder are not output: the paused stream
      // takes nothing, and AddPackets() waited for it up to its delay and 2 s more, this thread
      // hearing no order meanwhile (the resume among them: the sound came back that late). They
      // go out once it plays again; the packets are left out in that state below, as before.
      if (!m_processInfo.IsTempoAllowed(static_cast<float>(m_speed) / DVD_PLAYSPEED_NORMAL) &&
          m_syncState == IDVDStreamPlayer::SYNC_INSYNC)
        continue;

      if (ProcessDecoderOutput(audioframe))
      {
        onlyPrioMsgs = true;
        continue;
      }

      // if we only wanted priority messages, this isn't a stall
      if (priority)
        continue;

      // (an empty queue while there is no output is not a stall of the sound: the player must
      // not stop to fill its buffers for it)
      if (m_processInfo.IsTempoAllowed(static_cast<float>(m_speed)/DVD_PLAYSPEED_NORMAL) &&
          !m_stalled.load(std::memory_order_relaxed) &&
          m_syncState == IDVDStreamPlayer::SYNC_INSYNC && !m_outputFailingSince)
      {
        // while AE sync is active, we still have time to fill buffers
        if (m_syncTimer.IsTimePast())
        {
          CLog::Log(LOGINFO, "CVideoPlayerAudio::Process - stream stalled");
          m_stalled.store(true, std::memory_order_relaxed);
        }
      }
      if (timeout == 0ms)
        CThread::Sleep(10ms);

      continue;
    }

    // handle messages
    if (pMsg->IsType(CDVDMsg::GENERAL_SYNCHRONIZE))
    {
      if (std::static_pointer_cast<CDVDMsgGeneralSynchronize>(pMsg)->Wait(100ms, SYNCSOURCE_AUDIO))
        CLog::Log(LOGDEBUG, "CVideoPlayerAudio - CDVDMsg::GENERAL_SYNCHRONIZE");
      else
        m_messageQueue.Put(pMsg, 1); // push back as prio message, to process other prio messages
    }
    else if (pMsg->IsType(CDVDMsg::GENERAL_RESYNC))
    { //player asked us to set internal clock
      double pts = std::static_pointer_cast<CDVDMsgDouble>(pMsg)->m_value;
      CLog::Log(LOGDEBUG,
                "CVideoPlayerAudio - CDVDMsg::GENERAL_RESYNC({:f}), level: {}, cache: {:f}", pts,
                m_messageQueue.GetLevel(), m_audioSink.GetDelay());

      double delay = m_audioSink.GetDelay();
      if (pts > m_audioClock - delay + 0.5 * DVD_TIME_BASE)
      {
        m_audioSink.Flush();
      }
      m_audioClock = pts + delay;
      if (m_speed != DVD_PLAYSPEED_PAUSE)
        m_audioSink.Resume();
      m_syncState = IDVDStreamPlayer::SYNC_INSYNC;
      m_syncTimer.Set(3000ms);
    }
    else if (pMsg->IsType(CDVDMsg::GENERAL_RESET))
    {
      // (Hades: see m_dtsFirstFrame)
      m_dtsHeld.clear();
      if (m_dtsFirstFrame)
        m_dtsFirstFrame->Reset();
      if (m_pAudioCodec)
        m_pAudioCodec->Reset();
      m_audioSink.Flush();
      m_stalled.store(true, std::memory_order_relaxed);
      m_audioClock = 0;
      m_hasAudioTimestamp = false;
      audioframe.nb_frames = 0;
      m_syncState = IDVDStreamPlayer::SYNC_STARTING;
    }
    else if (pMsg->IsType(CDVDMsg::GENERAL_FLUSH))
    {
      bool sync = std::static_pointer_cast<CDVDMsgBool>(pMsg)->m_value;
      // (Hades: see m_dtsFirstFrame)
      m_dtsHeld.clear();
      if (m_dtsFirstFrame)
        m_dtsFirstFrame->Reset();
      m_audioSink.Flush();
      m_stalled.store(true, std::memory_order_relaxed);
      m_audioClock = 0;
      m_hasAudioTimestamp = false;
      audioframe.nb_frames = 0;

      if (sync)
      {
        m_syncState = IDVDStreamPlayer::SYNC_STARTING;
        m_audioSink.Pause();
      }

      if (m_pAudioCodec)
        m_pAudioCodec->Reset();
    }
    else if (pMsg->IsType(CDVDMsg::GENERAL_EOF))
    {
      CLog::Log(LOGDEBUG, "CVideoPlayerAudio - CDVDMsg::GENERAL_EOF");
      if (eac3 || (m_pAudioCodec &&
                   (m_streaminfo.codec == AV_CODEC_ID_DTS ||
                    m_streaminfo.codec == AV_CODEC_ID_TRUEHD) &&
                   m_pAudioCodec->NeedPassthrough()))
      {
        m_pAudioCodec->EndOfStream();
        onlyPrioMsgs = true;
      }
    }
    else if (pMsg->IsType(CDVDMsg::PLAYER_SETSPEED))
    {
      double speed = std::static_pointer_cast<CDVDMsgInt>(pMsg)->m_value;

      if (m_processInfo.IsTempoAllowed(static_cast<float>(speed)/DVD_PLAYSPEED_NORMAL))
      {
        if (speed != m_speed)
        {
          if (m_syncState == IDVDStreamPlayer::SYNC_INSYNC)
          {
            m_audioSink.Resume();
            m_stalled.store(false, std::memory_order_relaxed);
          }
        }
      }
      else
      {
        m_audioSink.Pause();
      }
      m_speed.store(static_cast<int>(speed), std::memory_order_relaxed);
    }
    else if (pMsg->IsType(CDVDMsg::GENERAL_STREAMCHANGE))
    {
      auto msg = std::static_pointer_cast<CDVDMsgAudioCodecChange>(pMsg);
      m_outputTicket = msg->m_ticket;
      OpenStream(msg->m_hints, std::move(msg->m_codec), msg->m_livePassthrough, msg->m_settings,
                 msg->m_decodeForDiscPip);
      msg->m_codec = NULL;
    }
    else if (pMsg->IsType(CDVDMsg::GENERAL_PAUSE))
    {
      m_paused = std::static_pointer_cast<CDVDMsgBool>(pMsg)->m_value;
      CLog::Log(LOGDEBUG, "CVideoPlayerAudio - CDVDMsg::GENERAL_PAUSE: {}", m_paused);
    }
    else if (pMsg->IsType(CDVDMsg::PLAYER_REQUEST_STATE))
    {
      SStateMsg msg;
      msg.player = VideoPlayer_AUDIO;
      msg.syncState = m_syncState;
      m_messageParent.Put(
          std::make_shared<CDVDMsgType<SStateMsg>>(CDVDMsg::PLAYER_REPORT_STATE, msg));
    }
    else if (pMsg->IsType(CDVDMsg::DEMUXER_PACKET))
    {
      // Hades: see m_dtsFirstFrame
      if (m_dtsFirstFrame)
      {
        HoldForDtsProfile(pMsg);
        continue;
      }

      DemuxPacket* pPacket = std::static_pointer_cast<CDVDMsgDemuxerPacket>(pMsg)->GetPacket();
      bool bPacketDrop = std::static_pointer_cast<CDVDMsgDemuxerPacket>(pMsg)->GetPacketDrop();

      const bool skipAudio =
          !m_processInfo.IsTempoAllowed(static_cast<float>(m_speed) / DVD_PLAYSPEED_NORMAL) &&
          m_syncState == IDVDStreamPlayer::SYNC_INSYNC;
      // A discarded input packet breaks an E-AC-3 access unit. A pause
      // without a discarded packet leaves the unit intact.
      if (eac3 && (bPacketDrop || skipAudio))
        m_pAudioCodec->Reset();

      if (bPacketDrop)
      {
        if (m_syncState != IDVDStreamPlayer::SYNC_STARTING)
        {
          m_audioSink.Drain();
          m_audioSink.Flush();
          audioframe.nb_frames = 0;
        }
        m_hasAudioTimestamp = false;
        m_syncState = IDVDStreamPlayer::SYNC_STARTING;
        continue;
      }

      if (skipAudio)
        continue;

      // Hades: a frame that is not all out yet goes out before its codec takes another packet: the
      // frame is the codec's until then (the passthrough codec parses a packet into the buffer that
      // the frame points to, and makes that buffer again for a larger frame). It is still in hand
      // here when a message of priority came between its parts (as after its output stalled).
      if (audioframe.nb_frames > audioframe.framesOut)
      {
        m_messageQueue.PutBack(pMsg);
        onlyPrioMsgs = true;
        continue;
      }

      if (eac3)
        m_pAudioCodec->SetNextPacket(following ? following->GetPacket() : nullptr);

      if (!m_pAudioCodec->AddData(*pPacket))
      {
        m_messageQueue.PutBack(pMsg);
        onlyPrioMsgs = true;
        continue;
      }

      // Hades: after a pause, a seek or a wait for data, the bitrate "now" starts its window again
      // (LiveBitrateGap.h)
      if (m_liveBitrateGap.Restart(std::chrono::steady_clock::now()))
        m_audioStats.Start();
      m_audioStats.AddSampleBytes(pPacket->iSize);
      if (m_presentation.Feed(pPacket->pData, pPacket->iSize > 0 ? pPacket->iSize : 0))
        PublishPresentation(m_presentation.Get());
      UpdatePlayerInfo();

      if (ProcessDecoderOutput(audioframe))
      {
        onlyPrioMsgs = true;
      }
    }
    else if (pMsg->IsType(CDVDMsg::PLAYER_DISPLAY_RESET))
    {
      m_displayReset = true;
      // an engine without a sink may get it back with the display: it has its time again
      m_noSinkSeen.reset();
      m_noSinkSince.reset();
    }
  }
}

bool CVideoPlayerAudio::ProcessDecoderOutput(DVDAudioFrame &audioframe)
{
  if (audioframe.nb_frames <= audioframe.framesOut)
  {
    audioframe.hasDownmix = false;

    m_pAudioCodec->GetData(audioframe);

    if (audioframe.nb_frames == 0)
    {
      return false;
    }

    audioframe.hasTimestamp = true;
    if (audioframe.pts == DVD_NOPTS_VALUE)
    {
      audioframe.pts = m_audioClock;
      // A running estimate is valid only after a time in this stream.
      audioframe.hasTimestamp = m_hasAudioTimestamp;
    }
    else
    {
      m_audioClock = audioframe.pts;
      m_hasAudioTimestamp = true;
    }

    // Hades: the commentary of a disc is added to the samples of its time (CDiscPipSound)
    if (m_discPip.Any() && MixDiscPip(audioframe))
    {
      audioframe.nb_frames = 0;
      return false;
    }

    if (audioframe.format.m_sampleRate && m_streaminfo.samplerate != (int) audioframe.format.m_sampleRate)
    {
      // The sample rate has changed or we just got it for the first time
      // for this stream. See if we should enable/disable passthrough due
      // to it.
      m_streaminfo.samplerate = audioframe.format.m_sampleRate;
      if (SwitchCodecIfNeeded())
      {
        audioframe.nb_frames = 0;
        return false;
      }
    }

    // if stream switches to realtime, disable pass through
    // or switch to resample
    // (Hades: VideoPlayer says so once its streams are open. Where passthrough is allowed on
    // live streams, decoded audio is resampled and passthrough stays: see LivePassthrough.h)
    if (m_processInfo.IsRealtimeStream() && m_synctype != SYNC_RESAMPLE &&
        LIVEAUDIO::ResampleWhenRealtime(m_livePassthrough, m_pAudioCodec->NeedPassthrough()))
    {
      m_synctype = SYNC_RESAMPLE;
      if (LIVEAUDIO::RemakeCodecWhenRealtime(m_livePassthrough) && SwitchCodecIfNeeded())
      {
        audioframe.nb_frames = 0;
        return false;
      }
    }

    // Display reset event has occurred
    // See if we should enable passthrough
    if (m_displayReset)
    {
      if (SwitchCodecIfNeeded())
      {
        audioframe.nb_frames = 0;
        return false;
      }
    }

    // Hades: a setting of passthrough, or of the decoder, changed during playback: it applies now
    // (the frame in hand is the last one of the codec that goes, as when the display is reset)
    bool passthroughSetting = false;
    bool decoderSetting = false;
    LIVEAUDIO::SETTINGS::Since(m_settingsSeen, LIVEAUDIO::SETTINGS::CWatch::Get().Now(),
                               passthroughSetting, decoderSetting);
    // (a compression set in advancedsettings.xml takes priority: the setting then changes nothing)
    decoderSetting =
        decoderSetting &&
        CServiceBroker::GetSettingsComponent()->GetAdvancedSettings()->m_audioApplyDrc < 0.0f;
    using LIVEAUDIO::SETTINGS::CodecCheck;
    CodecCheck check;
    if (LIVEAUDIO::SETTINGS::CheckFor(
            passthroughSetting, decoderSetting, m_pAudioCodec->NeedPassthrough(),
            m_streaminfo.codec == AV_CODEC_ID_AC3 || m_streaminfo.codec == AV_CODEC_ID_EAC3,
            &check))
    {
      // (the compression changes in the decoder that plays, with no sound lost; only a decoder
      // that cannot take it while it decodes is opened again: UpdateDecoderSettings())
      const std::string before = m_pAudioCodec->GetName();
      const bool inPlace = check == CodecCheck::DECODER && m_pAudioCodec->UpdateDecoderSettings();
      const bool switched = !inPlace && SwitchCodecIfNeeded(check);
      CLog::Log(LOGINFO, "CVideoPlayerAudio: an audio setting changed during playback ({}): {}",
                check == CodecCheck::DECODER ? "of the decoder" : "of passthrough",
                inPlace     ? "it applies now, in the decoder that plays (" + before + ")"
                : !switched ? std::string("the stream plays as it did")
                            : "it applies now: " + before + " -> " + m_pAudioCodec->GetName());
      if (switched)
      {
        audioframe.nb_frames = 0;
        return false;
      }
    }

    // demuxer reads metatags that influence channel layout
    // (Hades: where it names as many as the frame has, see NameChannels())
    if (m_streaminfo.codec == AV_CODEC_ID_FLAC && m_streaminfo.channellayout)
      audioframe.format.m_channelLayout =
          CAEUtil::NameChannels(audioframe.format.m_channelLayout, m_streaminfo.channellayout);

    // we have successfully decoded an audio frame, setup renderer to match
    if (!m_audioSink.IsValidFormat(audioframe))
    {
      if (OutputRetryDue())
        SetupOutput(audioframe);
      else
      {
        // not now (see m_outputWorks), but an output of another format is never fed
        ReportOutput(false);
        m_audioSink.Destroy(false);
        m_outputWorks = false;
      }
    }

    m_audioSink.SetDynamicRangeCompression(
        static_cast<long>(m_processInfo.GetVideoSettings().m_VolumeAmplification * 100));

    SetSyncType(audioframe.passthrough);

    // downmix (Hades: the track's centre level where the setting takes it, and the level of
    // Settings > System > Audio added to the video's: DownmixLevels.h)
    {
      const auto settings = CServiceBroker::GetSettingsComponent()->GetSettings();
      const bool useTrackLevel =
          settings->GetBool(CSettings::SETTING_AUDIOOUTPUT_HADESDOWNMIXLEVELS);
      const double settingDb = settings->GetNumber(CSettings::SETTING_AUDIOOUTPUT_HADESCENTRELEVEL);
      const std::optional<double> trackLevel =
          audioframe.hasDownmix ? std::optional<double>(audioframe.centerMixLevel) : std::nullopt;
      const int videoDb = m_processInfo.GetVideoSettings().m_CenterMixLevel;
      audioframe.centerMixLevel =
          KODI::AE::DOWNMIX::CentreMixLevel(trackLevel, useTrackLevel, videoDb, settingDb);
      // (Hades: the surround channels at the track's level)
      audioframe.surroundMixLevel = KODI::AE::DOWNMIX::SurroundMixLevel(
          audioframe.hasDownmix ? std::optional<double>(audioframe.surroundMixLevel)
                                : std::nullopt);
      audioframe.hasDownmix = true;
      if (!KODI::AE::DOWNMIX::IsEngineSurround(audioframe.surroundMixLevel) &&
          audioframe.surroundMixLevel != m_surroundLevelSaid)
      {
        m_surroundLevelSaid = audioframe.surroundMixLevel;
        CLog::Log(LOGINFO, "CVideoPlayerAudio: {}",
                  KODI::AE::DOWNMIX::DescribeSurround(audioframe.surroundMixLevel));
      }
      if (KODI::AE::DOWNMIX::HadesLevel(trackLevel, useTrackLevel, settingDb) &&
          audioframe.centerMixLevel != m_centreLevelSaid)
      {
        m_centreLevelSaid = audioframe.centerMixLevel;
        CLog::Log(LOGINFO, "CVideoPlayerAudio: {}",
                  KODI::AE::DOWNMIX::Describe(trackLevel, useTrackLevel, videoDb, settingDb,
                                              audioframe.centerMixLevel));
      }
    }
  }
  else if (m_outputFailingSince && !m_audioSink.IsValidFormat(audioframe) && OutputRetryDue())
  {
    // the frame in hand waits for an output (see m_outputWorks): try again
    SetupOutput(audioframe);

    m_audioSink.SetDynamicRangeCompression(
        static_cast<long>(m_processInfo.GetVideoSettings().m_VolumeAmplification * 100));

    SetSyncType(audioframe.passthrough);
  }

  if (m_synctype == SYNC_DISCON)
  {
    double syncerror = m_audioSink.GetSyncError();

    if (std::abs(syncerror) > DVD_MSEC_TO_TIME(m_disconAdjustTimeMs))
    {
      double correction = m_pClock->ErrorAdjust(syncerror, "CVideoPlayerAudio::OutputPacket");
      if (correction != 0)
      {
        m_audioSink.SetSyncErrorCorrection(-correction);
        m_disconAdjustCounter++;
      }
    }
  }

  // see m_outputWorks
  bool drop = false;
  if (!m_outputWorks)
  {
    const auto now = std::chrono::steady_clock::now();
    if (!CServiceBroker::GetActiveAE()->HasNoSink())
      m_noSinkSeen.reset();
    else if (!m_noSinkSeen)
      m_noSinkSeen = now;

    const bool noSink = m_noSinkSeen && now - *m_noSinkSeen >= NO_SINK_SETTLE;
    if (noSink && m_audioSink.IsValidFormat(audioframe))
    {
      // The engine accepted the stream and then could not open its sink for it (it answers
      // before it tries). Free the stream, so that the engine can recover without it.
      if (!m_outputFailingSince)
        CLog::Log(LOGERROR, "{} - the audio engine has no sink for the stream", __FUNCTION__);
      m_outputAccepted = true;
      ReportOutput(false);
      m_audioSink.Destroy(false);
      OutputNotWorking();
    }
    drop = (noSink || m_outputFailed) && !m_audioSink.IsValidFormat(audioframe);

    // The first moments without a sink: the frame waits here. AddPackets() would wait for its
    // whole time with a stream that the engine cannot serve, and nothing is reported as started
    // yet, so that the sound of a file that starts now is whole if the sink is back at once.
    if (!drop && m_noSinkSeen)
    {
      CThread::Sleep(10ms);
      return true;
    }
  }

  int framesOutput = 0;
  if (drop)
  {
    // The frame is dropped when its time comes, not before: the queue of this player keeps its
    // level, and if an output appears the sound is where it has to be. It is dropped at once
    // when its time cannot come: while no sound is played anyway (fast forward, rewind), and
    // when the clock is far behind it.
    const double clock = m_pClock->GetClock();
    const bool due =
        m_syncState == IDVDStreamPlayer::SYNC_STARTING ||
        (m_syncState == IDVDStreamPlayer::SYNC_INSYNC &&
         (audioframe.pts <= clock + DROP_AHEAD || audioframe.pts > clock + DROP_FAR ||
          (m_speed != DVD_PLAYSPEED_PAUSE &&
           !m_processInfo.IsTempoAllowed(static_cast<float>(m_speed) / DVD_PLAYSPEED_NORMAL))));
    if (!due)
    {
      CThread::Sleep(10ms);
      return true;
    }
    framesOutput = audioframe.nb_frames - audioframe.framesOut;
  }
  else
  {
    framesOutput = m_audioSink.AddPackets(audioframe);

    if (framesOutput > 0)
    {
      ReportOutput(true);
      m_outputWorks = true;
      m_outputAccepted = false;
      m_outputFailingSince.reset();
      m_noSinkSeen.reset();
      m_noSinkSince.reset();
    }
    else if (m_outputFailingSince && !m_audioSink.IsValidFormat(audioframe))
    {
      // no output yet from an engine that has a sink: the frame waits for it
      CThread::Sleep(10ms);
    }
  }

  // guess next pts
  m_audioClock += audioframe.duration * ((double)framesOutput / audioframe.nb_frames);

  audioframe.framesOut += framesOutput;

  // signal to our parent that we have initialized
  if (m_syncState == IDVDStreamPlayer::SYNC_STARTING)
  {
    double cachetotal = m_audioSink.GetCacheTotal();
    double cachetime = m_audioSink.GetCacheTime();
    if (cachetime >= cachetotal * 0.75)
    {
      m_syncState = IDVDStreamPlayer::SYNC_WAITSYNC;
      m_stalled.store(false, std::memory_order_relaxed);
      SStartMsg msg;
      msg.player = VideoPlayer_AUDIO;
      msg.cachetotal = m_audioSink.GetMaxDelay() * DVD_TIME_BASE;
      msg.cachetime = m_audioSink.GetDelayToStart(); // (Hades: GetStartDelay())
      msg.timestamp =
          (audioframe.hasTimestamp || m_hasAudioTimestamp) ? audioframe.pts : DVD_NOPTS_VALUE;
      m_messageParent.Put(std::make_shared<CDVDMsgType<SStartMsg>>(CDVDMsg::PLAYER_STARTED, msg));

      PublishStreamInfo(audioframe);
    }
  }
  // Hades: a stream that the player synchronised while it was still starting (GENERAL_RESYNC in
  // SYNC_STARTING, as when its output was not there yet) never takes the step above: what it is
  // is told with its first frame that the output takes
  else if (!m_streamInfoSaid && !drop && framesOutput > 0)
  {
    CLog::Log(LOGINFO, "CVideoPlayerAudio: the stream was synchronised before its output had "
                       "started: what it is is told to the player information with its first "
                       "frame played");
    PublishStreamInfo(audioframe);
  }

  return true;
}

void CVideoPlayerAudio::PublishStreamInfo(const DVDAudioFrame& audioframe)
{
  m_streaminfo.channels = audioframe.format.m_channelLayout.Count();
  // Hades: passed through, the sink's layout is that of the IEC 61937 carrier ("RAW"): the
  // player information's "Layout" gives the stream's own, as its demuxer says it
  if (audioframe.format.m_dataFormat == AE_FMT_RAW && m_streaminfo.channellayout)
    m_processInfo.SetAudioChannels(CAEUtil::GetAEChannelLayout(m_streaminfo.channellayout));
  else
    m_processInfo.SetAudioChannels(audioframe.format.m_channelLayout);
  m_processInfo.SetAudioSampleRate(audioframe.format.m_sampleRate);
  m_processInfo.SetAudioBitsPerSample(audioframe.bits_per_sample);
  m_processInfo.SetAudioDecoderName(m_pAudioCodec->GetName());
  m_streamInfoSaid = true;
  m_messageParent.Put(std::make_shared<CDVDMsg>(CDVDMsg::PLAYER_AVCHANGE));
}

void CVideoPlayerAudio::KeepStreamInfo()
{
  if (!KODI::UTILS::PLAYERINFO::StreamInfoCleared(
          m_streamInfoSaid, CServiceBroker::GetDataCacheCore().GetAudioChannels()))
    return;
  // The engine changed its own format and cleared what this player had told of the stream: its
  // layout, rate, bits and decoder, and its presentation (the bed of Dolby Atmos). Without them
  // the player information said that the speakers were not known, for the rest of the video.
  // This player's own copies (CProcessInfo, m_presentation) are told again.
  const std::string channels = m_processInfo.GetAudioChannels();
  m_processInfo.SetAudioChannels(channels);
  m_processInfo.SetAudioSampleRate(m_processInfo.GetAudioSampleRate());
  m_processInfo.SetAudioBitsPerSample(m_processInfo.GetAudioBitsPerSample());
  m_processInfo.SetAudioDecoderName(m_processInfo.GetAudioDecoderName());
  PublishPresentation(m_presentation.Get());
  if (!m_streamInfoSaidAgain)
  {
    m_streamInfoSaidAgain = true;
    CLog::Log(LOGINFO,
              "CVideoPlayerAudio: the audio engine changed its format and cleared what the player "
              "information said of the stream ({}): told again",
              channels);
  }
}

void CVideoPlayerAudio::HoldForDtsProfile(const std::shared_ptr<CDVDMsg>& msg)
{
  // Hades: the packets of the stream wait until its first whole frame (see m_dtsFirstFrame), so
  // that the codec that its profile asks for has all of them. A stream that gives no whole frame
  // in CDTSFirstFrame::MAX_BYTES goes on as before: taken for DTS.
  const auto packetMsg = std::static_pointer_cast<CDVDMsgDemuxerPacket>(msg);
  const DemuxPacket* packet = packetMsg->GetPacket();
  m_dtsHeld.push_back(msg);
  std::optional<int> profile;
  if (!packetMsg->GetPacketDrop() && packet && packet->pData && packet->iSize > 0)
    profile = m_dtsFirstFrame->Feed(packet->pData, static_cast<size_t>(packet->iSize));
  if (!profile && !m_dtsFirstFrame->GaveUp())
    return;

  const size_t read = m_dtsFirstFrame->Bytes();
  m_dtsFirstFrame.reset();
  const std::string before = m_pAudioCodec->GetName();
  if (profile)
  {
    m_streaminfo.profile = *profile;
    const bool switched = SwitchCodecIfNeeded(LIVEAUDIO::SETTINGS::CodecCheck::PROFILE);
    CLog::Log(LOGINFO,
              "CVideoPlayerAudio: the demuxer did not find the profile of this DTS stream: its "
              "first frame says {} ({} bytes read before any went to the codec): {}",
              KODI::AE::CDTSFirstFrame::Name(*profile), read,
              switched ? "it goes to " + m_pAudioCodec->GetName() + " in place of " + before
                       : "it stays with " + before);
  }
  else
    CLog::Log(LOGINFO,
              "CVideoPlayerAudio: the demuxer did not find the profile of this DTS stream, and "
              "its first {} bytes hold no whole frame: it is taken for DTS, as before ({})",
              read, before);

  // the packets go back to the queue as they were, the oldest one to be taken first
  // (PutBack() puts a packet where the next one is taken)
  for (auto it = m_dtsHeld.rbegin(); it != m_dtsHeld.rend(); ++it)
    m_messageQueue.PutBack(*it);
  m_dtsHeld.clear();
}

void CVideoPlayerAudio::ReportOutput(bool started)
{
  if (m_outputReported != started)
  {
    m_outputReported = started;
    CServiceBroker::GetDataCacheCore().SetPlayerAudioStarted(m_outputTicket, started);
  }
}

void CVideoPlayerAudio::SetupOutput(const DVDAudioFrame& audioframe)
{
  if (m_speed)
    m_audioSink.Drain();

  ReportOutput(false);
  m_audioSink.Destroy(false);
  m_outputWorks = false;

  if (!m_audioSink.Create(audioframe, m_streaminfo.codec, m_synctype == SYNC_RESAMPLE))
  {
    // Hades: an engine that is suspended sets its outputs up again (after a reset of the display,
    // as every change of mode makes, it lists them again and opens its sink: half a second): no
    // stream can be made meanwhile, and it is made as soon as the engine is back, tried again every
    // OUTPUT_RETRY_SUSPENDED. Not a fault: said once as what it is. Any other failure as before.
    const bool suspended = CServiceBroker::GetActiveAE()->IsSuspended();
    if (!m_outputFailingSince)
    {
      if (suspended)
        CLog::Log(LOGINFO, "CVideoPlayerAudio: the audio engine is setting its outputs up again "
                           "(after a reset of the display): the audio stream is made as soon as it "
                           "is back");
      else
        CLog::Log(LOGERROR, "ProcessDecoderOutput - failed to create audio renderer");
    }
    m_outputSuspendedWait = suspended;
    OutputNotWorking();
  }
  else if (m_outputFailingSince)
  {
    CLog::Log(LOGINFO, "CVideoPlayerAudio: the audio stream was made {} ms after the first try{}",
              std::chrono::duration_cast<std::chrono::milliseconds>(
                  std::chrono::steady_clock::now() - *m_outputFailingSince)
                  .count(),
              m_outputSuspendedWait ? " (the audio engine was setting its outputs up again)" : "");
    m_outputSuspendedWait = false;
  }

  m_prevsynctype = -1;

  if (m_syncState == IDVDStreamPlayer::SYNC_INSYNC)
    m_audioSink.Resume();
}

bool CVideoPlayerAudio::OutputRetryDue() const
{
  if (m_outputFailed)
    return false;

  return !m_outputFailingSince || std::chrono::steady_clock::now() >= m_outputRetry;
}

void CVideoPlayerAudio::OutputNotWorking()
{
  const auto now = std::chrono::steady_clock::now();
  if (!m_outputFailingSince)
    m_outputFailingSince = now;
  m_outputRetry = now + (m_outputSuspendedWait ? OUTPUT_RETRY_SUSPENDED : OUTPUT_RETRY);

  // An engine that is suspended, or busy, gets its output in the end. Only one without a sink
  // leaves nothing to wait for.
  if (!CServiceBroker::GetActiveAE()->HasNoSink())
  {
    m_noSinkSince.reset();
    return;
  }

  if (!m_noSinkSince)
    m_noSinkSince = now;

  if (now - *m_noSinkSince < OUTPUT_GRACE)
    return;

  {
    std::unique_lock lock(m_reportLock);
    if (m_streamChange)
      return;

    m_outputFailed = true;
    m_messageParent.Put(
        std::make_shared<CDVDMsgBool>(CDVDMsg::PLAYER_AUDIO_OUTPUT_FAILED, m_outputAccepted));
  }
  CLog::Log(LOGERROR, "CVideoPlayerAudio - the audio engine has had no sink for {} s: the player "
                      "is told",
            std::chrono::duration_cast<std::chrono::seconds>(now - *m_noSinkSince).count());
}

void CVideoPlayerAudio::SetSyncType(bool passthrough)
{
  if (passthrough && m_synctype == SYNC_RESAMPLE)
    m_synctype = SYNC_DISCON;

  //if SetMaxSpeedAdjust returns false, it means no video is played and we need to use clock feedback
  double maxspeedadjust = 0.0;
  if (m_synctype == SYNC_RESAMPLE)
    maxspeedadjust = m_maxspeedadjust;

  m_pClock->SetMaxSpeedAdjust(maxspeedadjust);

  if (m_synctype != m_prevsynctype)
  {
    const char *synctypes[] = {"clock feedback", "resample", "invalid"};
    int synctype = (m_synctype >= 0 && m_synctype <= 1) ? m_synctype : 2;
    CLog::Log(LOGDEBUG, "CVideoPlayerAudio:: synctype set to {}: {}", m_synctype,
              synctypes[synctype]);
    m_prevsynctype = m_synctype;
    if (m_synctype == SYNC_RESAMPLE)
      m_audioSink.SetResampleMode(1);
    else
      m_audioSink.SetResampleMode(0);
  }
}

void CVideoPlayerAudio::OnExit()
{
#ifdef TARGET_WINDOWS
  CoUninitialize();
#endif

  CLog::Log(LOGINFO, "thread end: CVideoPlayerAudio::OnExit()");
}

void CVideoPlayerAudio::SetSpeed(int speed)
{
  if(m_messageQueue.IsInited())
    m_messageQueue.Put(std::make_shared<CDVDMsgInt>(CDVDMsg::PLAYER_SETSPEED, speed), 1);
  else
    m_speed.store(speed, std::memory_order_relaxed);
}

void CVideoPlayerAudio::Flush(bool sync)
{
  m_messageQueue.Flush();
  m_messageQueue.Put(std::make_shared<CDVDMsgBool>(CDVDMsg::GENERAL_FLUSH, sync), 1);

  m_audioSink.AbortAddPackets();
}

bool CVideoPlayerAudio::AcceptsData() const
{
  bool full = m_messageQueue.IsFull();
  return !full;
}

void CVideoPlayerAudio::SetDiscPip(const std::shared_ptr<CDiscPipSound>& sound)
{
  m_discPip.Set(sound);
}

bool CVideoPlayerAudio::MixDiscPip(DVDAudioFrame& audioframe)
{
  // (once when the commentary is turned on, and once when it is over)
  if (!m_discPip.Mix(audioframe) || !SwitchCodecIfNeeded())
    return false;
  m_processInfo.SetAudioDecoderName(m_pAudioCodec->GetName());
  CLog::Log(LOGINFO, "CVideoPlayerAudio: the film's sound {}: {}",
            m_discPip.Decoded() ? "is decoded, for the commentary of the disc to be heard with it"
                                : "is as it was before the commentary of the disc",
            m_pAudioCodec->GetName());
  return true;
}

bool CVideoPlayerAudio::SwitchCodecIfNeeded(LIVEAUDIO::SETTINGS::CodecCheck check)
{
  if (m_displayReset)
    CLog::Log(LOGINFO, "CVideoPlayerAudio: display reset occurred, checking for passthrough");
  else
    CLog::Log(LOGDEBUG, "CVideoPlayerAudio: stream props changed, checking for passthrough");

  m_displayReset = false;

  // (Hades: see LivePassthrough.h)
  const bool syncToDisplay = CServiceBroker::GetSettingsComponent()->GetSettings()->GetBool(
      CSettings::SETTING_VIDEOPLAYER_USEDISPLAYASCLOCK);
  bool allowpassthrough =
      LIVEAUDIO::MayPassThrough(syncToDisplay, m_livePassthrough, m_processInfo.IsRealtimeStream(),
                                m_synctype == SYNC_RESAMPLE) &&
      !m_discPip.Decoded(); // (Hades: MixDiscPip())

  CAEStreamInfo::DataType streamType = m_audioSink.GetPassthroughStreamType(
      m_streaminfo.codec, m_streaminfo.samplerate, m_streaminfo.profile);
  // Hades: the codec is made with the channels that the demuxer gave, and the rate that the stream
  // gave. m_streaminfo.channels is what the codec gave out last: in passthrough, the count of the
  // stream parser (DTS-HD MA: its core and 2; DTS passed through as its core: the core; E-AC-3:
  // the independent frame), which is not always that of the stream's layout, and FFmpeg does not
  // open a decoder whose count and layout differ: passthrough turned off during the video went on
  // (DTS-HD MA 5.1 and 2.0, DTS-HD MA 7.1 passed through as its core, E-AC-3 7.1)
  CDVDStreamInfo info(m_streaminfo);
  info.channels = m_hintChannels;
  std::unique_ptr<CDVDAudioCodec> codec = CDVDFactoryCodec::CreateAudioCodec(
      info, m_processInfo, allowpassthrough, m_processInfo.AllowDTSHDDecode(), streamType);

  // passthrough state has not changed (Hades: for a setting, nor which passthrough: the whole of
  // DTS-HD or its core; for a setting of the decoder, a decoder is wanted again in any case)
  if (!codec || !LIVEAUDIO::SETTINGS::Replace(check, codec->NeedPassthrough(),
                                              m_pAudioCodec->NeedPassthrough(), codec->GetName(),
                                              m_pAudioCodec->GetName()))
    return false;

  m_pAudioCodec = std::move(codec);
  m_hasAudioTimestamp = false;

  return true;
}

std::string CVideoPlayerAudio::GetPlayerInfo()
{
  std::unique_lock lock(m_info_section);
  return m_info.info;
}

int CVideoPlayerAudio::GetAudioChannels()
{
  return m_streaminfo.channels;
}

bool CVideoPlayerAudio::IsPassthrough() const
{
  std::unique_lock lock(m_info_section);
  return m_info.passthrough;
}
