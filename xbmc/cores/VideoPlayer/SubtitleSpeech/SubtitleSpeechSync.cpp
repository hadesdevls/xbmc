/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "SubtitleSpeechSync.h"

#include "ServiceBroker.h"
#include "cores/VideoPlayer/DVDSubtitles/DVDSubtitlesLibass.h"
#include "cores/VideoPlayer/Interface/DemuxPacket.h"
#include "cores/VideoPlayer/Interface/TimingConstants.h"
#include "dialogs/GUIDialogKaiToast.h"
#include "guilib/GUIUtils.h"
#include "settings/Settings.h"
#include "settings/SettingsComponent.h"
#include "utils/StringUtils.h"
#include "utils/log.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <mutex>
#include <time.h>

#ifdef HAVE_LIBFVAD
#include "SpeechDetector.h"
#endif

extern "C"
{
#include <libavcodec/avcodec.h>
#include <libavutil/channel_layout.h>
#include <libavutil/opt.h>
#include <libswresample/swresample.h>
}

using namespace std::chrono_literals;

namespace KODI::SUBTITLES::SPEECH
{
namespace
{
// packets kept for the thread at most (bytes): about 20 s of TrueHD; more is dropped (a gap)
constexpr size_t MAX_QUEUE_BYTES = 32 * 1024 * 1024;
// a match is tried every 10 s of sound heard until one is used, then every 60 s
constexpr int64_t STEP_LISTENING = 1000;
constexpr int64_t STEP_MATCHED = 6000;
// a match in use that moves a line by more than this is told on screen again (ms)
constexpr double TELL_MOVE_MS = 1000.0;

// the core string and its translation in Estuary (the core id less 8000)
std::string Text(uint32_t id)
{
  return CGUIUtils::GetHadesString(id, id - 8000);
}

uint64_t ThreadCpuNs()
{
  timespec ts{};
  if (clock_gettime(CLOCK_THREAD_CPUTIME_ID, &ts) != 0)
    return 0;
  return static_cast<uint64_t>(ts.tv_sec) * 1000000000ULL + static_cast<uint64_t>(ts.tv_nsec);
}

std::string Shift(double ms)
{
  // 63603 "{0:.1f} s earlier", 63604 "{0:.1f} s later"
  return StringUtils::Format(Text(ms < 0.0 ? 63603 : 63604), std::fabs(ms) / 1000.0);
}
} // namespace

#ifdef HAVE_LIBFVAD
// the sound decoded a second time, to 16 kHz: the centre channel, or left and right
struct CSubtitleSpeechSync::Decoder
{
  ~Decoder()
  {
    swr_free(&swr);
    av_frame_free(&frame);
    av_packet_free(&packet);
    avcodec_free_context(&ctx);
  }

  AVCodecContext* ctx{nullptr};
  AVPacket* packet{nullptr};
  AVFrame* frame{nullptr};
  SwrContext* swr{nullptr};
  int swrRate{0};
  int swrChannels{0};
  std::vector<float> planes[2];
  std::vector<float> out;
  CSpeechDetector detector;
  double nextMs{-1.0};
  std::string what; //!< which channels are listened to, for kodi.log
};

namespace
{
float SampleAt(const AVFrame* f, int channel, int i)
{
  const auto fmt = static_cast<AVSampleFormat>(f->format);
  const bool planar = av_sample_fmt_is_planar(fmt) != 0;
  const int n = f->ch_layout.nb_channels;
  const uint8_t* base = planar ? f->extended_data[channel] : f->extended_data[0];
  const int at = planar ? i : i * n + channel;
  switch (av_get_packed_sample_fmt(fmt))
  {
    case AV_SAMPLE_FMT_U8:
      return (base[at] - 128) / 128.0f;
    case AV_SAMPLE_FMT_S16:
      return reinterpret_cast<const int16_t*>(base)[at] / 32768.0f;
    case AV_SAMPLE_FMT_S32:
      return static_cast<float>(reinterpret_cast<const int32_t*>(base)[at] / 2147483648.0);
    case AV_SAMPLE_FMT_FLT:
      return reinterpret_cast<const float*>(base)[at];
    case AV_SAMPLE_FMT_DBL:
      return static_cast<float>(reinterpret_cast<const double*>(base)[at]);
    case AV_SAMPLE_FMT_S64:
      return static_cast<float>(reinterpret_cast<const int64_t*>(base)[at] / 9223372036854775808.0);
    default:
      return 0.0f;
  }
}
} // namespace
#else
struct CSubtitleSpeechSync::Decoder
{
};
#endif

CSubtitleSpeechSync::CSubtitleSpeechSync() : CThread("SubtitleSpeechSync")
{
}

CSubtitleSpeechSync::~CSubtitleSpeechSync()
{
  Stop();
}

void CSubtitleSpeechSync::Stop()
{
  // (the subtitle settings of the player do not start the thread again meanwhile)
  std::unique_lock threadLock(m_threadLock);
  m_listening = false;
  StopThread(false);
  m_wake.Set();
  StopThread(true);
  {
    std::unique_lock lock(m_lock);
    m_queue.clear();
    m_queueBytes = 0;
    m_libass.reset();
    m_listening = false; // also if turned on for this video while the thread stopped
  }
  if (m_applied && m_track)
    Restore();
  m_track.reset();
  m_decoder.reset();
  // the next video starts from nothing, and as the setting says
  m_timeline.clear();
  m_cues.clear();
  m_policy.Reset();
  m_applied = false;
  m_told = false;
  m_heard = 0;
  m_heardAtLastMatch = 0;
  std::unique_lock lock(m_lock);
  m_videoChoice.reset();
  m_status = SyncStatus();
  m_shown = Alignment();
  m_newAudio = false;
  m_newSubtitles = false;
  m_flush = false;
}

void CSubtitleSpeechSync::SetAudio(const CDVDStreamInfo& hints)
{
  std::unique_lock lock(m_lock);
  m_audio = hints;
  m_newAudio = true;
  m_queue.clear();
  m_queueBytes = 0;
  m_wake.Set();
}

void CSubtitleSpeechSync::AddAudio(const DemuxPacket& packet, double titleShift)
{
  if (!m_listening || !packet.pData || packet.iSize <= 0)
    return;
  double pts = packet.pts != DVD_NOPTS_VALUE ? packet.pts : packet.dts;
  if (pts != DVD_NOPTS_VALUE)
    pts += titleShift;
  std::unique_lock lock(m_lock);
  if (m_queueBytes + static_cast<size_t>(packet.iSize) > MAX_QUEUE_BYTES)
  {
    // the thread is behind: what does not fit is not heard (a gap in the timeline)
    m_flush = true;
    return;
  }
  Packet p;
  p.data.resize(static_cast<size_t>(packet.iSize) + AV_INPUT_BUFFER_PADDING_SIZE, 0);
  std::memcpy(p.data.data(), packet.pData, static_cast<size_t>(packet.iSize));
  p.data.resize(static_cast<size_t>(packet.iSize));
  p.ptsMs = pts != DVD_NOPTS_VALUE ? pts / 1000.0 : -1.0;
  m_queueBytes += p.data.size();
  m_queue.push_back(std::move(p));
  if (m_queue.size() >= 8)
    m_wake.Set();
}

void CSubtitleSpeechSync::Flush()
{
  std::unique_lock lock(m_lock);
  m_queue.clear();
  m_queueBytes = 0;
  m_flush = true;
  m_wake.Set();
}

void CSubtitleSpeechSync::SetSubtitles(const std::shared_ptr<CDVDSubtitlesLibass>& libass,
                                       const std::string& name)
{
  const bool settingOn = CServiceBroker::GetSettingsComponent()->GetSettings()->GetBool(
      CSettings::SETTING_SUBTITLES_HADESSPEECHSYNC);
  bool on = false;
  bool chosen = false;
  {
    std::unique_lock lock(m_lock);
    m_libass = libass;
    m_name = name;
    m_newSubtitles = true;
    m_settingOn = settingOn;
    chosen = m_videoChoice.has_value();
    on = m_videoChoice.value_or(settingOn);
    m_status = SyncStatus();
    m_status.state = !on      ? SyncState::OFF
                     : libass ? SyncState::LISTENING
                              : SyncState::NOT_FROM_FILE;
    m_listening = libass && on;
  }
  if (libass && !on && chosen)
    CLog::Log(LOGINFO, "CSubtitleSpeechSync: off for this video");
  else if (libass && !on)
    CLog::Log(LOGINFO,
              "CSubtitleSpeechSync: off (setting \"{}\"; it can be turned on for this video in "
              "the subtitle settings of the player)",
              CSettings::SETTING_SUBTITLES_HADESSPEECHSYNC);
  else if (!libass && !name.empty())
    CLog::Log(LOGINFO, "CSubtitleSpeechSync: \"{}\" is not a text file: not matched", name);
  m_wake.Set();
  if (m_listening)
    StartIfNeeded();
}

void CSubtitleSpeechSync::SetOnForVideo(bool on)
{
  bool listening = false;
  bool settingOn = false;
  {
    std::unique_lock lock(m_lock);
    m_videoChoice = on;
    settingOn = m_settingOn;
    listening = on && m_libass;
    m_listening = listening;
    m_newSubtitles = true; // the thread puts the lines back, or matches them (again)
    if (!on)
      m_status.state = SyncState::OFF;
    else if (m_status.state == SyncState::OFF)
      m_status.state = m_libass ? SyncState::LISTENING : SyncState::NOT_FROM_FILE;
  }
  CLog::Log(LOGINFO, "CSubtitleSpeechSync: {} for this video (the setting is {}){}",
            on ? "on" : "off", settingOn ? "on" : "off",
            listening ? ": the speech is listened to from now" : "");
  m_wake.Set();
  if (listening)
    StartIfNeeded();
}

bool CSubtitleSpeechSync::IsOnForVideo() const
{
  std::unique_lock lock(m_lock);
  return m_videoChoice.value_or(m_settingOn);
}

void CSubtitleSpeechSync::StartIfNeeded()
{
  // started once, and never after Stop() (which turns m_listening off)
  std::unique_lock threadLock(m_threadLock);
  if (m_listening && !IsRunning())
  {
    Create();
    SetPriority(ThreadPriority::LOWEST);
  }
}

SyncStatus CSubtitleSpeechSync::GetStatus(double videoMs) const
{
  std::unique_lock lock(m_lock);
  SyncStatus s = m_status;
  if (s.state == SyncState::MATCHED && !m_shown.parts.empty())
  {
    // the part that is playing: the last one whose first line is shown before videoMs
    s.offsetMs = m_shown.parts.front().offsetMs;
    for (const Part& p : m_shown.parts)
    {
      if (m_shown.scale * p.fileStartMs + p.offsetMs <= videoMs)
        s.offsetMs = p.offsetMs;
    }
  }
  return s;
}

std::string CSubtitleSpeechSync::Describe(const SyncStatus& status)
{
  switch (status.state)
  {
    case SyncState::OFF:
      return Text(63610); // "Off"
    case SyncState::NOT_FROM_FILE:
      return Text(63611); // "For subtitles from a file"
    case SyncState::NO_SOUND:
      return Text(63609); // "Not available for this sound track"
    case SyncState::LISTENING:
      // "Listening to the speech ({} s heard)"
      return StringUtils::Format(Text(63608), status.heardSeconds);
    case SyncState::MATCHED:
      break;
  }
  const std::string rate = DescribeScale(status.scale);
  if (status.parts <= 1 && rate.empty() && std::fabs(status.offsetMs) < 50.0)
    return Text(63612); // "In step with the speech"
  std::string text = Shift(status.offsetMs);
  if (!rate.empty())
    text += ", " + StringUtils::Format(Text(63605), rate); // "timing from {}"
  if (status.parts > 1)
    text += ", " + StringUtils::Format(Text(63606), status.parts); // "{} parts"
  return text;
}

#ifdef HAVE_LIBFVAD
bool CSubtitleSpeechSync::OpenDecoder()
{
  CDVDStreamInfo hints;
  {
    std::unique_lock lock(m_lock);
    hints = m_audio;
  }
  m_decoder.reset();
  if (hints.codec == AV_CODEC_ID_NONE || hints.cryptoSession)
    return false;
  const AVCodec* codec = avcodec_find_decoder(hints.codec);
  if (!codec)
    return false;
  auto d = std::make_unique<Decoder>();
  if (!d->detector.IsReady())
    return false;
  d->ctx = avcodec_alloc_context3(codec);
  d->packet = av_packet_alloc();
  d->frame = av_frame_alloc();
  if (!d->ctx || !d->packet || !d->frame)
    return false;
  av_channel_layout_uninit(&d->ctx->ch_layout);
  if (hints.channels > 0 && hints.channellayout > 0)
  {
    d->ctx->ch_layout.order = AV_CHANNEL_ORDER_NATIVE;
    d->ctx->ch_layout.nb_channels = hints.channels;
    d->ctx->ch_layout.u.mask = hints.channellayout;
  }
  else if (hints.channels > 0)
    av_channel_layout_default(&d->ctx->ch_layout, hints.channels);
  d->ctx->sample_rate = hints.samplerate;
  d->ctx->block_align = hints.blockalign;
  d->ctx->bit_rate = hints.bitrate;
  d->ctx->bits_per_coded_sample = hints.bitspersample > 0 ? hints.bitspersample : 16;
  d->ctx->pkt_timebase = AVRational{1, 1000000};
  d->ctx->thread_count = 1;
  if (hints.extradata)
  {
    d->ctx->extradata =
        static_cast<uint8_t*>(av_mallocz(hints.extradata.GetSize() + AV_INPUT_BUFFER_PADDING_SIZE));
    if (d->ctx->extradata)
    {
      d->ctx->extradata_size = static_cast<int>(hints.extradata.GetSize());
      std::memcpy(d->ctx->extradata, hints.extradata.GetData(), hints.extradata.GetSize());
    }
  }
  AVDictionary* options = nullptr;
  // the least that keeps the centre channel: TrueHD's 5.1 presentation (not 7.1 and its objects),
  // the core of DTS-HD
  if (hints.codec == AV_CODEC_ID_TRUEHD || hints.codec == AV_CODEC_ID_MLP)
    av_dict_set(&options, "downmix", "5.1", 0);
  if (hints.codec == AV_CODEC_ID_DTS)
    av_dict_set(&options, "core_only", "1", 0);
  const int opened = avcodec_open2(d->ctx, codec, &options);
  av_dict_free(&options);
  if (opened < 0)
    return false;
  d->what = codec->name;
  m_decoder = std::move(d);
  return true;
}

void CSubtitleSpeechSync::Decode(const std::vector<uint8_t>& data, double ptsMs)
{
  Decoder& d = *m_decoder;
  std::vector<uint8_t> padded(data.size() + AV_INPUT_BUFFER_PADDING_SIZE, 0);
  std::memcpy(padded.data(), data.data(), data.size());
  d.packet->data = padded.data();
  d.packet->size = static_cast<int>(data.size());
  d.packet->pts = ptsMs >= 0.0 ? std::llround(ptsMs * 1000.0) : AV_NOPTS_VALUE;
  d.packet->dts = AV_NOPTS_VALUE;
  if (avcodec_send_packet(d.ctx, d.packet) < 0)
  {
    d.packet->data = nullptr;
    d.packet->size = 0;
    return;
  }
  d.packet->data = nullptr;
  d.packet->size = 0;
  while (avcodec_receive_frame(d.ctx, d.frame) == 0)
  {
    const AVFrame* f = d.frame;
    const int count = f->nb_samples;
    if (count <= 0 || f->sample_rate <= 0)
      continue;
    double frameMs = d.nextMs;
    if (f->best_effort_timestamp != AV_NOPTS_VALUE)
      frameMs = static_cast<double>(f->best_effort_timestamp) / 1000.0;
    d.nextMs = frameMs + count * 1000.0 / f->sample_rate;
    if (frameMs < 0.0)
      continue;

    // the centre channel; without one, left and right; else the one channel there is. A layout
    // without the names of its channels is taken as the usual one of that many channels.
    AVChannelLayout named{};
    if (f->ch_layout.order == AV_CHANNEL_ORDER_UNSPEC)
      av_channel_layout_default(&named, f->ch_layout.nb_channels);
    else
      av_channel_layout_copy(&named, &f->ch_layout);
    int picks[2] = {0, -1};
    const int centre = av_channel_layout_index_from_channel(&named, AV_CHAN_FRONT_CENTER);
    std::string what;
    if (centre >= 0)
    {
      picks[0] = centre;
      what = "the centre channel";
    }
    else if (f->ch_layout.nb_channels >= 2)
    {
      const int l = av_channel_layout_index_from_channel(&named, AV_CHAN_FRONT_LEFT);
      const int r = av_channel_layout_index_from_channel(&named, AV_CHAN_FRONT_RIGHT);
      picks[0] = l >= 0 ? l : 0;
      picks[1] = r >= 0 ? r : 1;
      what = "the centre of left and right";
    }
    else
      what = "its one channel";
    av_channel_layout_uninit(&named);
    const int channels = picks[1] >= 0 ? 2 : 1;
    if (d.what.find(" (") == std::string::npos)
    {
      d.what += " (" + what + ")";
      CLog::Log(LOGINFO, "CSubtitleSpeechSync: listening to {}", d.what);
    }

    if (!d.swr || d.swrRate != f->sample_rate || d.swrChannels != channels)
    {
      swr_free(&d.swr);
      AVChannelLayout layout;
      av_channel_layout_default(&layout, channels);
      if (swr_alloc_set_opts2(&d.swr, &layout, AV_SAMPLE_FMT_FLT, CSpeechDetector::RATE, &layout,
                              AV_SAMPLE_FMT_FLTP, f->sample_rate, 0, nullptr) < 0 ||
          swr_init(d.swr) < 0)
      {
        swr_free(&d.swr);
        av_channel_layout_uninit(&layout);
        continue;
      }
      av_channel_layout_uninit(&layout);
      d.swrRate = f->sample_rate;
      d.swrChannels = channels;
    }
    const uint8_t* in[2] = {nullptr, nullptr};
    for (int c = 0; c < channels; ++c)
    {
      d.planes[c].resize(static_cast<size_t>(count));
      for (int i = 0; i < count; ++i)
        d.planes[c][static_cast<size_t>(i)] = SampleAt(f, picks[c], i);
      in[c] = reinterpret_cast<const uint8_t*>(d.planes[c].data());
    }
    const double delayMs = static_cast<double>(swr_get_delay(d.swr, 1000));
    const int room = swr_get_out_samples(d.swr, count);
    if (room <= 0)
      continue;
    d.out.resize(static_cast<size_t>(room) * static_cast<size_t>(channels));
    uint8_t* out[1] = {reinterpret_cast<uint8_t*>(d.out.data())};
    const int got = swr_convert(d.swr, out, room, in, count);
    if (got > 0)
      d.detector.Add(d.out.data(), static_cast<size_t>(got), channels, frameMs - delayMs,
                     m_timeline);
  }
}
#else
bool CSubtitleSpeechSync::OpenDecoder()
{
  return false;
}

void CSubtitleSpeechSync::Decode(const std::vector<uint8_t>&, double)
{
}
#endif

void CSubtitleSpeechSync::CloseDecoder()
{
  m_decoder.reset();
}

void CSubtitleSpeechSync::Restore()
{
  std::vector<std::pair<long long, long long>> times;
  times.reserve(m_cues.size());
  for (const Cue& c : m_cues)
    times.emplace_back(std::llround(c.startMs), std::llround(c.endMs - c.startMs));
  m_track->SetEventTimes(times);
  m_applied = false;
  {
    // (a match taken while it was turned off does not stay on the status line)
    std::unique_lock lock(m_lock);
    m_status.state = SyncState::OFF;
  }
  CLog::Log(LOGINFO, "CSubtitleSpeechSync: the lines are back at the times of the file");
}

void CSubtitleSpeechSync::Apply(const Alignment& a, bool tell)
{
  std::vector<std::pair<long long, long long>> times;
  times.reserve(a.startMs.size());
  for (size_t i = 0; i < a.startMs.size(); ++i)
    times.emplace_back(std::llround(a.startMs[i]), std::llround(a.endMs[i] - a.startMs[i]));
  if (!m_track->SetEventTimes(times))
  {
    CLog::Log(LOGWARNING, "CSubtitleSpeechSync: the lines of the subtitles changed: not moved");
    return;
  }
  m_applied = true;

  SyncStatus status;
  status.state = SyncState::MATCHED;
  status.scale = a.scale;
  status.parts = static_cast<int>(a.parts.size());
  status.heardSeconds = static_cast<int>(a.heardFrames * FRAME_MS / 1000);
  // the part of what was heard last, for the message
  int64_t last = static_cast<int64_t>(m_timeline.size()) - 1;
  while (last > 0 && m_timeline[static_cast<size_t>(last)] == NOT_HEARD)
    --last;
  status.offsetMs = a.parts.empty() ? 0.0 : a.parts.front().offsetMs;
  for (const Part& p : a.parts)
  {
    if (a.scale * p.fileStartMs + p.offsetMs <= static_cast<double>(last * FRAME_MS))
      status.offsetMs = p.offsetMs;
  }
  {
    std::unique_lock lock(m_lock);
    if (m_status.state != SyncState::OFF)
      m_status = status;
    m_shown = a;
  }
  std::string parts;
  for (const Part& p : a.parts)
    parts += StringUtils::Format(
        " [from {:.1f} s of the file: {:+.3f} s, {}/{} lines heard, z {:.1f}]",
        p.fileStartMs / 1000.0, p.offsetMs / 1000.0, p.cuesHeard, p.cues, p.confidence);
  CLog::Log(LOGINFO,
            "CSubtitleSpeechSync: lines moved to the speech: {} ({} s heard, {} s of it speech, "
            "confidence {:.1f}, margin {:.1f}):{}",
            a.reason, a.heardFrames * FRAME_MS / 1000, a.speechFrames * FRAME_MS / 1000,
            a.confidence, a.margin, parts);
  if (tell)
    CGUIDialogKaiToast::QueueNotification(CGUIDialogKaiToast::Info, Text(63602), Describe(status),
                                          TOAST_DISPLAY_TIME, false);
}

void CSubtitleSpeechSync::MatchIfDue()
{
  if (!m_track || m_cues.empty())
    return;
  const int64_t step = m_policy.HasApplied() ? STEP_MATCHED : STEP_LISTENING;
  if (m_heard - m_heardAtLastMatch < step)
    return;
  m_heardAtLastMatch = m_heard;
  const Alignment a = Align(m_timeline, m_cues);
  CLog::Log(LOGDEBUG, "CSubtitleSpeechSync: {}", a.sure ? "a match: " + a.reason : a.reason);
  const Alignment before = m_policy.HasApplied() ? m_policy.Applied() : Alignment();
  const bool had = m_policy.HasApplied();
  if (!m_policy.Offer(a))
  {
    if (!had)
    {
      std::unique_lock lock(m_lock);
      if (m_status.state != SyncState::OFF)
        m_status.state = SyncState::LISTENING;
      m_status.heardSeconds = static_cast<int>(m_heard * FRAME_MS / 1000);
    }
    return;
  }
  // told on screen the first time, and when a line moves by more than a second (a cut found)
  bool tell = !m_told;
  if (had)
  {
    for (size_t i = 0; i < a.startMs.size() && i < before.startMs.size(); ++i)
    {
      if (std::fabs(m_policy.Applied().startMs[i] - before.startMs[i]) > TELL_MOVE_MS)
      {
        tell = true;
        break;
      }
    }
  }
  Apply(m_policy.Applied(), tell);
  m_told = true;
}

void CSubtitleSpeechSync::Process()
{
  m_cpuStartNs = ThreadCpuNs();
  uint64_t heardTotal = 0;
  while (!m_bStop)
  {
    m_wake.Wait(250ms);
    if (m_bStop)
      break;

    std::vector<Packet> packets;
    bool flush = false;
    bool newAudio = false;
    bool newSubtitles = false;
    std::shared_ptr<CDVDSubtitlesLibass> libass;
    std::string name;
    {
      std::unique_lock lock(m_lock);
      packets.swap(m_queue);
      m_queueBytes = 0;
      flush = m_flush;
      m_flush = false;
      newAudio = m_newAudio;
      m_newAudio = false;
      newSubtitles = m_newSubtitles;
      m_newSubtitles = false;
      libass = m_libass;
      name = m_name;
    }

    if (newSubtitles)
    {
      const bool on = IsOnForVideo();
      if (libass != m_track)
      {
        // other subtitles: those before are no longer shown
        m_track = libass;
        m_cues.clear();
        m_policy.Reset();
        m_applied = false;
        m_told = false;
        m_heardAtLastMatch = 0;
        if (m_track)
        {
          for (const auto& [start, duration] : m_track->GetEventTimes())
            m_cues.push_back({static_cast<double>(start), static_cast<double>(start + duration)});
          CLog::Log(LOGINFO, "CSubtitleSpeechSync: {} lines of \"{}\" to match to the speech",
                    m_cues.size(), name);
        }
      }
      else if (m_track && !on && m_applied)
        Restore();
      else if (m_track && on && !m_applied && m_policy.HasApplied())
        Apply(m_policy.Applied(), false);
    }

    if (newAudio)
    {
      // another sound track: what was heard of the other one says nothing of this one
      m_timeline.clear();
      m_heard = 0;
      m_heardAtLastMatch = 0;
      CloseDecoder();
      const bool ok = OpenDecoder();
      if (!ok)
      {
        std::unique_lock lock(m_lock);
        if (m_status.state == SyncState::LISTENING)
          m_status.state = SyncState::NO_SOUND;
      }
      CLog::Log(LOGINFO, "CSubtitleSpeechSync: the sound track {}",
                ok ? "is decoded a second time for the speech" : "cannot be decoded here");
    }
    if (flush && m_decoder)
    {
#ifdef HAVE_LIBFVAD
      avcodec_flush_buffers(m_decoder->ctx);
      swr_free(&m_decoder->swr);
      m_decoder->detector.Reset();
      m_decoder->nextMs = -1.0;
#endif
    }

    {
      // a sound track that cannot be decoded here says so, also when the subtitles are chosen or
      // it is turned on for this video after that track was tried
      std::unique_lock lock(m_lock);
      if (m_status.state == SyncState::LISTENING && !m_decoder)
        m_status.state = SyncState::NO_SOUND;
      else if (m_status.state == SyncState::NO_SOUND && m_decoder)
        m_status.state = SyncState::LISTENING;
    }

    if (!m_listening || !m_decoder)
      continue;
    for (const Packet& p : packets)
    {
      if (m_bStop)
        break;
      Decode(p.data, p.ptsMs);
    }
#ifdef HAVE_LIBFVAD
    const uint64_t frames = m_decoder->detector.Frames();
    m_heard = static_cast<int64_t>(frames);
    heardTotal = frames;
#endif
    {
      std::unique_lock lock(m_lock);
      if (m_status.state == SyncState::LISTENING)
        m_status.heardSeconds = static_cast<int>(m_heard * FRAME_MS / 1000);
    }
    if (IsOnForVideo())
      MatchIfDue();
  }
  const double cpuS = static_cast<double>(ThreadCpuNs() - m_cpuStartNs) / 1e9;
  const double heardS = static_cast<double>(heardTotal) * FRAME_MS / 1000.0;
  if (heardS > 0.0)
    CLog::Log(LOGINFO,
              "CSubtitleSpeechSync: {:.0f} s of sound heard for the speech, {:.1f} s of processor "
              "time ({:.2f} % of one core)",
              heardS, cpuS, 100.0 * cpuS / heardS);
}

} // namespace KODI::SUBTITLES::SPEECH
