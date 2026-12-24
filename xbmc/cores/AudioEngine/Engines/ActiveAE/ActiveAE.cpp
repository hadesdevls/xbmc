/*
 *  Copyright (C) 2010-2018 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "ActiveAE.h"

#include "ActiveAEBeyondEld.h"
#include "ActiveAEDeviceChange.h"
#include "ActiveAEFollowDisplay.h"
#include "ActiveAEKeptOutputs.h"
#include "ActiveAESettings.h"
#include "ActiveAESound.h"
#include "ActiveAEStream.h"
#include "ActiveAESyncLanding.h"
#include "ServiceBroker.h"
#include "cores/AudioEngine/AEResampleFactory.h"
#include "cores/AudioEngine/Encoders/AEEncoderFFmpeg.h"
#include "cores/AudioEngine/Interfaces/IAudioCallback.h"
#include "cores/AudioEngine/Utils/AEChannelsBeyondEld.h"
#include "cores/AudioEngine/Utils/AEPcmChannels.h"
#include "cores/AudioEngine/Utils/AEPeqOutput.h"
#include "cores/AudioEngine/Utils/AEStreamData.h"
#include "cores/AudioEngine/Utils/AEStreamInfo.h"
#include "cores/AudioEngine/Utils/AEUtil.h"
#include "cores/AudioEngine/Utils/TrueHDSyncScale.h"
#include "cores/DataCacheCore.h"
#include "filesystem/SpecialProtocol.h"
#include "settings/AdvancedSettings.h"
#include "settings/Settings.h"
#include "settings/SettingsComponent.h"
#include "utils/DisplayIdentity.h"
#include "utils/SoundOutputs.h"
#include "utils/StringUtils.h"
#include "utils/TimeUtils.h"
#include "utils/log.h"
#include "windowing/WinSystem.h"

#include <algorithm>
#include <chrono>
#include <cstring>
#include <memory>
#include <mutex>
#include <numeric>

using namespace AE;
using namespace ActiveAE;

using namespace std::chrono_literals;

namespace
{
constexpr float MAX_CACHE_LEVEL = 0.4f; // total cache time of stream in seconds;
constexpr float MAX_WATER_LEVEL = 0.2f; // buffered time after stream stages in seconds;
// Hades: how long a stream that is about to start keeps the end of the last one waiting (ChainTails())
constexpr std::chrono::milliseconds CHAIN_WAIT{100};
// how long a stream that plays can go without giving any sound before it has run dry (ChainStarves()), and what the
// sink has by then, in seconds
constexpr std::chrono::milliseconds CHAIN_DRY{30};
constexpr float CHAIN_LOW{0.06f};
constexpr float MIN_WATER_LEVEL = 0.02f; // min buffer time to prevent underrun
constexpr float MIN_WATER_LEVEL_RESAMPLE = 0.1f; // min buffer time in resample mode
constexpr float BUFFER_LEVEL_INCREMENT = 0.0001f; // increment step for ramp-up
constexpr double MAX_BUFFER_TIME = 0.1; // max time of a buffer in seconds;
constexpr double MAX_LATE_START_MS = 500.0; // late start of audio left to the player's clock
// Hades: the sounds of the menu of a disc (IAE::MakeContentSound()): the time one waits for the
// stream it would be mixed with before it goes out by itself, the time after which it no longer
// goes with what was pressed and is left out, and the longest one taken
constexpr std::chrono::milliseconds CONTENT_SOUND_ALONE{80};
constexpr std::chrono::milliseconds CONTENT_SOUND_LATE{500};
constexpr unsigned int CONTENT_SOUND_MAX_S = 30;

// Hades: the longest a passthrough stream waits for the sink to give back a pause of the silence
// pool in the middle of a correction (SyncStream()): about the length of the pool
constexpr std::chrono::milliseconds RAW_SILENCE_WAIT_MAX{500};

// Hades: the longest a PCM stream placed at its start waits for the output to start, or for the sink
// to give back a pause (PlacePcmStart()), before its sync is averaged as Kodi has it
constexpr std::chrono::milliseconds PCM_PLACE_WAIT_MAX{2000};

// Hades: the longest the sink holds its silence for a packet that was measured, since the measure or
// the last packet that it took for it (CEngineStats::GetDelayHoldingSilence())
constexpr std::chrono::milliseconds SILENCE_HELD_MAX{1000};

// Hades: in the error state, the longest wait for a lost display to be back (DISPLAYRESET) before
// the sink is tried again all the same. The longest change of mode measured on Hades' hardware took
// 6.2 s (NVIDIA, leaving native Dolby Vision for a mode on FRL).
constexpr std::chrono::milliseconds DISPLAY_LOST_RETRY{10000};

// Hades: the mark of the device change event that a wake-up for the events kept sends
// (CActiveAE::DeviceChangeWakeUp()), and of an ELD event (CActiveAE::EldChange()) with whether every
// ELD is as the last listing read it; the others carry no data
constexpr uint8_t DEVICE_CHANGE_WAKE_UP = 1;
constexpr uint8_t DEVICE_CHANGE_ELD_AS_LISTED = 2;
constexpr uint8_t DEVICE_CHANGE_ELD_CHANGED = 3;
// (3.0.1: one whose ELD has no bytes now, and the end of the wait for it)
constexpr uint8_t DEVICE_CHANGE_ELD_AWAY = 4;
constexpr uint8_t DEVICE_CHANGE_ELD_WAIT_OVER = 5;

// The protocol copies pointer values into a byte buffer.
CActiveAESound* SoundFromMessage(const Actor::Message& message)
{
  CActiveAESound* sound;
  std::memcpy(&sound, message.data, sizeof(sound));
  return sound;
}

// A short lead packet only consumes a prefix of each longer input.
// Leave its suffix in the same buffer, with its position on the source clock.
void ConsumeFrames(CSampleBuffer& buffer, int frames)
{
  auto& packet = *buffer.pkt;
  const int stride = packet.bytes_per_sample * packet.config.channels / packet.planes;
  packet.nb_samples -= frames;
  if (frames > 0)
  {
    for (int p = 0; p < packet.planes; ++p)
      std::memmove(packet.data[p], packet.data[p] + frames * stride, packet.nb_samples * stride);
    if (buffer.timestamp && packet.nb_samples > 0)
      *buffer.timestamp += static_cast<double>(frames - buffer.pkt_start_offset) * 1000.0 /
                           packet.config.sample_rate * buffer.mediaSpeed;
    buffer.pkt_start_offset = 0;
  }
}

// Hades: the sound kept at a pause that the picture is past at the resume: it was moved on a frame at
// a time while it stood still (CVideoPlayer, PLAYER_FRAME_ADVANCE), or ran on for longer before the
// engine heard of the resume than the sound had after the pause. That much is left out here, where the
// sound starts again anyway: PCM to the frame, passthrough by packets of packetMs, until it is not
// behind (the gap before the sound has what that leaves ahead). Played whole it is late by it, until
// the player takes the picture back or the sync, a second later, cuts it out while it plays.
// Returns what is still behind once nothing is kept (ms, less than 0), or how far ahead it is.
double LeaveOutPassed(std::deque<CSampleBuffer*>& kept, double aheadMs, double packetMs, bool pcm)
{
  while (aheadMs < 0 && !kept.empty())
  {
    CSampleBuffer& first = *kept.front();
    CSoundPacket& pkt = *first.pkt;
    if (pcm)
    {
      const double rate = pkt.config.sample_rate;
      const int frames =
          std::min(pkt.nb_samples, static_cast<int>(std::lround(-aheadMs * rate / 1000)));
      if (frames == 0)
        break;
      ConsumeFrames(first, frames);
      aheadMs += frames * 1000 / rate;
      if (pkt.nb_samples > 0)
        break;
    }
    else
      aheadMs += pkt.nb_samples > 0 ? packetMs : pkt.pause_burst_ms;
    first.Return();
    kept.pop_front();
  }
  return aheadMs;
}

// How much less than a packet (s) one of passthrough lasts: a pause is as long as it says
// (CEngineStats::RawBuffered())
double ShortBy(const CSoundPacket& pkt, double packetMs)
{
  return pkt.nb_samples > 0 ? 0.0 : (packetMs - pkt.pause_burst_ms) / 1000;
}

void KeepMixTail(CSampleBuffer& buffer, int frames)
{
  ConsumeFrames(buffer, frames);
  buffer.mixTail = true;
}

// Refill only tails created by the mixer. Otherwise the unfilled part
// of the next output period would play without this stream. Do not wait
// for another packet or join two sides of a timestamp discontinuity.
void FillMixTail(std::deque<CSampleBuffer*>& queue)
{
  auto& head = *queue.front();
  auto& dst = *head.pkt;
  while (queue.size() > 1 && dst.nb_samples < dst.max_nb_samples)
  {
    auto& next = *queue[1];
    auto& src = *next.pkt;
    if (src.nb_samples <= 0 || src.planes != dst.planes ||
        src.bytes_per_sample != dst.bytes_per_sample || src.config.fmt != dst.config.fmt ||
        src.config.channels != dst.config.channels ||
        src.config.channel_layout != dst.config.channel_layout ||
        src.config.sample_rate != dst.config.sample_rate ||
        head.timestamp.has_value() != next.timestamp.has_value() ||
        head.centerMixLevel != next.centerMixLevel || head.surroundMixLevel != next.surroundMixLevel)
      break;
    if (head.timestamp)
    {
      const double gap = (*next.timestamp - *head.timestamp) * dst.config.sample_rate / 1000.0 -
                         next.pkt_start_offset * next.mediaSpeed +
                         (head.pkt_start_offset - dst.nb_samples) * head.mediaSpeed;
      if (!std::isfinite(gap) || std::abs(gap) > 0.5)
        break;
    }

    const int count = std::min(src.nb_samples, dst.max_nb_samples - dst.nb_samples);
    const int stride = dst.bytes_per_sample * dst.config.channels / dst.planes;
    for (int p = 0; p < dst.planes; ++p)
      std::memcpy(dst.data[p] + dst.nb_samples * stride, src.data[p], count * stride);
    if (next.mediaSpeed != head.mediaSpeed)
      head.mediaSpeed = (dst.nb_samples * head.mediaSpeed + count * next.mediaSpeed) /
                        (dst.nb_samples + count);
    dst.nb_samples += count;
    if (count < src.nb_samples)
    {
      KeepMixTail(next, count);
      break;
    }
    queue.erase(queue.begin() + 1);
    next.Return();
  }
  head.mixTail = false;
}

// Hades: whether the samples of a GUI sound, as it was converted, are those of a packet: the same
// sample format, number of channels and of planes (CActiveAE::MixSounds())
bool SoundFitsPacket(const CSoundPacket* sound, const CSoundPacket& packet)
{
  return sound && sound->data && sound->planes == packet.planes &&
         sound->config.channels == packet.config.channels && sound->config.fmt == packet.config.fmt;
}

// ... and whether mixing them into it stays within them all the same: MixSounds() takes as many
// planes as the packet has, and reads from each as many values a frame as a plane of the packet has
bool SoundSafeInPacket(const CSoundPacket* sound, const CSoundPacket& packet)
{
  return sound && sound->data && packet.planes >= 1 && packet.planes <= sound->planes &&
         packet.config.channels * sound->planes <= sound->config.channels * packet.planes &&
         av_get_bytes_per_sample(sound->config.fmt) == av_get_bytes_per_sample(packet.config.fmt);
}

std::string SoundPacketText(const CSoundPacket* packet)
{
  if (!packet)
    return "none";
  const char* format = av_get_sample_fmt_name(packet->config.fmt);
  return StringUtils::Format("{} channels in {} planes, {}, {} Hz", packet->config.channels,
                             packet->planes, format ? format : "no format",
                             packet->config.sample_rate);
}

// Keep the existing conversion, but never round a short period down to zero frames.
unsigned int FramesAtRate(const AEAudioFormat& period, unsigned int rate)
{
  const float frames = period.m_frames * (static_cast<float>(rate) / period.m_sampleRate);
  return std::max(1u, static_cast<unsigned int>(frames));
}

//! \brief Retry interval for a sink that will not open, doubling to a ceiling.
//! A device that returns announces itself, so only a fault that clears by itself needs the
//! interval to stay short.
std::chrono::milliseconds ErrorRetryDelay(unsigned int consecutiveFailures)
{
  constexpr std::chrono::milliseconds FIRST{500};
  constexpr std::chrono::milliseconds CEILING{30000};

  const unsigned int doublings = std::min(consecutiveFailures ? consecutiveFailures - 1 : 0u, 8u);
  const std::chrono::milliseconds delay{FIRST.count() * (1LL << doublings)};
  return std::min(delay, CEILING);
}

bool IsDefaultDevice(const AESinkDevice& device)
{
  return StringUtils::EqualsNoCase(device.name, "default");
}

bool IsSameDevice(const std::string& driver, const std::string& name, const AESinkDevice& device)
{
  return driver == device.driver && name == device.name;
}

bool IsPreferredDeviceAvailable(const AESinkDevice& configured, const AESinkDevice& validated)
{
  if (configured.driver != validated.driver)
    return false;

  if (configured.name == validated.name)
    return true;

  return !configured.friendlyName.empty() && !validated.friendlyName.empty() &&
         configured.friendlyName == validated.friendlyName;
}
} // unnamed namespace

void CEngineStats::Reset(unsigned int sampleRate, bool pcm, bool sinkAnswered)
{
  std::unique_lock lock(m_lock);
  // Hades: not the figures of the sink after a flush that it answered. Where it emptied the device,
  // it told so first (SinkFlushed()), and may have started to write its own silence since, which
  // this would leave out of the delay. Where it did not (the pause of a stream that keeps nothing),
  // the device plays what it holds, up to 200 ms, and the sink tells it anew only when its next
  // write ends: a stream that went on before that, as at a seek while paused, was measured against
  // an empty device, and that much silence was put before its sound.
  if (!sinkAnswered)
  {
    m_sinkDelay.SetDelay(0.0);
    m_sinkOwnPending = 0.0;
    m_silenceHeld = false;
    m_sinkSlipped = 0.0;
  }
  m_sinkSampleRate = sampleRate;
  m_bufferedSamples = 0;
  m_rawShort.clear();
  m_beforeMeasured = 0;
  // Hades: not m_suspended: a reset of the figures of the output is no end of a suspension. A flush
  // of the only stream resets them (FlushEngine()), and the player flushes its audio as it closes a
  // video: while the display was lost for the end of native Dolby Vision, the engine stayed
  // suspended and read no message of its streams, but said that it was not, and FreeStream() waited
  // its second for an answer that came after the display was back ("FreeStream - failed"). The
  // engine says that it is no longer suspended where it opens its output again (Configure()) and
  // where it leaves AE_TOP_CONFIGURED_SUSPEND.
  m_pcmOutput = pcm;
}

void CEngineStats::UpdateSinkDelay(const AEDelayStatus& status, int samples, double ownPending)
{
  std::unique_lock lock(m_lock);
  m_sinkDelay = status;
  m_sinkOwnPending = ownPending;
  SinkStarts();
  if (samples > m_bufferedSamples)
  {
    CLog::Log(LOGERROR, "CEngineStats::UpdateSinkDelay - inconsistency in buffer time");
  }
  else
    RetireSamples(samples);
}

void CEngineStats::SinkGap(const AEDelayStatus& status, double ownPending, double lateBy)
{
  std::unique_lock lock(m_lock);
  m_sinkDelay = status;
  m_sinkOwnPending = ownPending;
  m_sinkPrimes = 0.0;
  // (Hades: the gap was reckoned to a time, whatever the device held by then: a silence that slipped
  // in before a packet measured behind it is made up for, but for what the gap itself is late by)
  m_sinkSlipped = m_silenceHeld ? lateBy : 0.0;
}

void CEngineStats::SinkFailed(int samples)
{
  std::unique_lock lock(m_lock);
  m_sinkDelay.SetDelay(0);
  m_sinkOwnPending = 0.0;
  m_sinkPrimes = 0.0;
  m_sinkSlipped = 0.0;
  m_sinkStopped = true;
  if (samples > m_bufferedSamples)
    CLog::Log(LOGERROR, "CEngineStats::SinkFailed - inconsistency in buffer time");
  else
    RetireSamples(samples);
}

// Hades: the sink writes its own sound (its silence while a stream is paused or none sends, the
// gap before a resumed stream) as the engine's: the write waits for room in the device, for as
// long as the sound lasts. Meanwhile the delay that the sink said last has not got it, nor has
// what the engine counts, and every measure of the sync taken then missed it: at a start, the
// measures taken before the sink took the first packet put the sound ahead by that much (a frame
// of passthrough, AC-3 32 ms), and the correction left the stream behind the picture by as much
// as those measures weighed in the average (21 ms, under every threshold, for the whole film).
void CEngineStats::SinkWrites(double ownPending)
{
  std::unique_lock lock(m_lock);
  m_sinkOwnPending = ownPending;
  // (a stopped output starts when the device takes the write, SinkStarts(); the silence that it
  // was to put first is this write)
  m_sinkPrimes = 0.0;
}

// Hades: a stopped output takes one period of the sink's own silence before the next packet
// (CActiveAESink::CountPriming()), and starts when the device takes it, after the sink has opened
// the device if it was closed. The engine measures the sync of the packets that it sends meanwhile
// before that: the period is counted in the delay from the time the output stops, and those
// readings are moved by the time the output took to start (CSyncError::AddStopped(), Settle()).
// Before, the first readings of a stream that started on a stopped output were short by both, and
// the average of the start put PCM behind the picture by their share of it, for the whole film (on
// the simulated device, 5 to 11 ms with periods of 50 ms, the device opened at once).
void CEngineStats::SinkStops(double primes)
{
  std::unique_lock lock(m_lock);
  m_sinkPrimes = primes;
  m_sinkStopped = true;
}

void CEngineStats::SinkPrimes(double primes)
{
  std::unique_lock lock(m_lock);
  if (m_sinkStopped)
    m_sinkPrimes = primes;
}

// Hades: a device that the sink emptied at a flush plays nothing until it takes the next write: the
// output counts as stopped until then, as one that stopped (SinkStops(), with what it was to put
// first then, none otherwise: the sink counts its silence as it writes it, SinkWrites()). And an
// output starts when the device takes the sink's first write (UpdateSinkDelay()), not when the
// sink starts it (SinkWrites(), SinkSilenceMayStart()): the sink's thread can be switched out
// before the write, or the device be slow to take it, and the sound then starts that much later.
// The readings taken until then are moved to that time (CSyncError::AddStopped(), Settle()).
// Before, a flush was no stop, and the output counted as started as the write began: after a seek
// while paused, on the simulated device whose first write after the flush landed 250 ms late, every
// reading of the first average took the sound to start at once, the start was handed to the
// player's clock as in time, and the sound played 216 ms behind the picture for as long as it was
// watched (1.5 s; with ThreadSanitizer on a loaded host, 212 ms off).
void CEngineStats::SinkFlushed()
{
  std::unique_lock lock(m_lock);
  m_sinkDelay.SetDelay(0.0);
  m_sinkOwnPending = 0.0;
  m_silenceHeld = false; // (what was measured is gone)
  m_sinkSlipped = 0.0;
  if (m_sinkStopped)
    return;
  m_sinkStopped = true;
  m_sinkPrimes = 0.0;
}

void CEngineStats::SinkStarts()
{
  // (m_lock held)
  if (!m_sinkStopped)
    return;
  m_sinkStopped = false;
  m_sinkPrimes = 0.0;
  m_sinkStartedAt = std::chrono::steady_clock::now();
}

bool CEngineStats::SinkRunning(std::chrono::steady_clock::time_point& startedAt)
{
  std::unique_lock lock(m_lock);
  startedAt = m_sinkStartedAt;
  return !m_sinkStopped;
}

void CEngineStats::AddSamples(int samples,
                              const std::list<CActiveAEStream*>& streams,
                              double shortBy,
                              std::optional<double> chainDelay)
{
  std::unique_lock lock(m_lock);
  m_bufferedSamples += samples;
  if (chainDelay)
    m_chainDelay = *chainDelay;
  if (!m_pcmOutput)
    m_rawShort.insert(m_rawShort.end(), samples, shortBy);

  for (auto stream : streams)
  {
    UpdateStream(stream);
  }
}

void CEngineStats::RetireSamples(int samples)
{
  // (m_lock held)
  m_bufferedSamples -= samples;
  m_beforeMeasured = std::max(0, m_beforeMeasured - samples);
  if (!m_pcmOutput)
    m_rawShort.erase(m_rawShort.begin(),
                     m_rawShort.begin() + std::min<size_t>(samples, m_rawShort.size()));
}

// Hades: passthrough is counted in packets, and a pause that corrects the sync may be shorter than
// one: the last of each correction is what was left of the error. Counted as a packet until the
// sink wrote it, it put the sound of the next measures later than it was, by up to a packet: a start
// that was put right by more than 200 ms, which is measured again, was then moved off its place by
// that much (E-AC-3 372 ms ahead: 12 ms, with a packet left out for it).
double CEngineStats::RawBuffered() const
{
  // (m_lock held)
  return static_cast<double>(m_bufferedSamples) * m_sinkFormat.m_streamInfo.GetDuration() / 1000 -
         std::accumulate(m_rawShort.begin(), m_rawShort.end(), 0.0);
}

void CEngineStats::GetDelay(AEDelayStatus& status)
{
  std::unique_lock lock(m_lock);
  GetDelayLocked(status);
}

// Hades: a placed start (CActiveAE::PlacePcmStart(), and passthrough in SyncStream()) measures
// the packet that is about to go out against what the sink has, and puts it in place from that one
// measure. When no packet comes, the sink writes periods of its own silence, one after another,
// each counted from when it starts (SinkWrites()). One that starts between the measure and the
// packet goes before it and is in no measure: the sound started a period late (50 ms on the
// simulated device, in 1 start of 15 placed 800 ms late, where whole buffers are left out without
// going to the sink). The measure and the sink's choice to start a period are made under this lock:
// a period that started before the measure is in it, and none starts after it until the sink takes
// the next packet (SinkSilenceMayStart(), SinkTakes()) or the engine sends none (ReleaseSilence()).
//
// The sink cannot hold it for good: the device must not run dry. After a pause of the player for
// lack of data it holds little (PassthroughPause.h, LowSilenceWaitMs()), and an engine switched out
// for some ms between the measure and the packet was enough: the period went out, and nothing said
// so. The start was told as in place, and was a period late from there on, 50 ms, which is what the
// player lets pass: for the whole film (1 resume of 24 on the simulated device, on a loaded host;
// 100 ms in some). Such a period is kept count of (SinkSilenceSlips()), and the sink makes up for it
// as it takes the packet that was measured (SinkTakes()): it takes the silence back from the device,
// and leaves out of the sound what the device has played of it. A packet that was on its way before
// the measure is not that one, and ends nothing.
bool CEngineStats::GetDelayHoldingSilence(AEDelayStatus& status)
{
  std::unique_lock lock(m_lock);
  const bool anew = !m_silenceHeld || m_sinkSlipped != 0.0;
  HoldSilence();
  GetDelayLocked(status);
  return anew;
}

void CEngineStats::HoldSilence()
{
  // (m_lock held. What slipped in before counts as any other sound that the output has.)
  m_sinkSlipped = 0.0;
  m_silenceHeld = true;
  m_silenceHeldAt = std::chrono::steady_clock::now();
  m_beforeMeasured = m_bufferedSamples;
}

void CEngineStats::ReleaseSilence()
{
  std::unique_lock lock(m_lock);
  m_silenceHeld = false;
  m_sinkSlipped = 0.0;
}

bool CEngineStats::SinkSilenceMayStart(double ownPending)
{
  std::unique_lock lock(m_lock);
  // (a packet that has not come for as long as that is not the one that was measured any more)
  if (m_silenceHeld && std::chrono::steady_clock::now() - m_silenceHeldAt > SILENCE_HELD_MAX)
  {
    m_silenceHeld = false;
    m_sinkSlipped = 0.0;
  }
  // (what a stopped output puts first is in the measure: SinkStops())
  if (m_silenceHeld && m_sinkPrimes <= 0.0)
    return false;
  m_sinkOwnPending = ownPending;
  m_sinkPrimes = 0.0; // (as SinkWrites())
  return true;
}

void CEngineStats::SinkSilenceSlips(double ownPending)
{
  std::unique_lock lock(m_lock);
  m_sinkOwnPending = ownPending;
  if (m_silenceHeld)
    m_sinkSlipped += ownPending;
}

void CEngineStats::SinkSilenceStopped(double unwritten)
{
  std::unique_lock lock(m_lock);
  m_sinkSlipped = std::max(0.0, m_sinkSlipped - unwritten);
}

double CEngineStats::SinkTakes(bool sound)
{
  std::unique_lock lock(m_lock);
  if (m_silenceHeld)
  {
    m_silenceHeldAt = std::chrono::steady_clock::now();
    if (m_beforeMeasured > 0)
      return 0.0;
    // (not by a packet that makes up for silence: little or nothing of it goes out, the device is
    // about to run dry, and the silence that goes out before the next would be in no count)
    if (sound && m_sinkSlipped == 0.0)
      m_silenceHeld = false;
  }
  return m_sinkSlipped;
}

void CEngineStats::SinkMadeUp(double seconds, const AEDelayStatus& status)
{
  std::unique_lock lock(m_lock);
  m_sinkDelay = status;
  m_sinkSlipped -= seconds;
  // (what is left of the reckoning)
  if (fabs(m_sinkSlipped) < 1e-6)
    m_sinkSlipped = 0.0;
}

void CEngineStats::GetDelayLocked(AEDelayStatus& status)
{
  status = m_sinkDelay;
  status.delay += m_sinkOwnPending + m_sinkPrimes; // (Hades: SinkWrites(), SinkStops())
  status.delay -= m_sinkSlipped; // (Hades: SinkSilenceSlips())
  if (m_pcmOutput)
    status.delay += static_cast<double>(m_bufferedSamples) / m_sinkSampleRate +
                    m_chainDelay; // (Hades: SetChainDelay())
  else
    status.delay += RawBuffered();
}

void CEngineStats::SetChainDelay(double delay)
{
  std::unique_lock lock(m_lock);
  m_chainDelay = delay;
}

void CEngineStats::AddStream(unsigned int streamid)
{
  StreamStats stream;
  stream.m_streamId = streamid;
  stream.m_bufferedTime = 0;
  stream.m_resampleRatio = 1.0;
  stream.m_syncError = 0;
  stream.m_syncState = CAESyncInfo::AESyncState::SYNC_OFF;
  m_streamStats.push_back(stream);
}

void CEngineStats::RemoveStream(unsigned int streamid)
{
  ReleaseSilence(); // (Hades: a packet measured of a stream that ends does not come)
  for (auto it = m_streamStats.begin(); it != m_streamStats.end(); ++it)
  {
    if (it->m_streamId == streamid)
    {
      m_streamStats.erase(it);
      return;
    }
  }
}

void CEngineStats::UpdateStream(CActiveAEStream *stream)
{
  std::unique_lock lock(m_lock);
  for (auto &str : m_streamStats)
  {
    if (str.m_streamId == stream->m_id)
    {
      float delay = 0;
      str.m_syncState = stream->m_syncState;
      str.m_syncError = stream->m_syncError.GetLastError(str.m_errorTime);
      // Hades: the engine alone measures TrueHD scaled down, and what it tells is the error as it
      // is. Scaled, the player let its clock be 111 ms off where it allows 50, and moved it by less
      // than half of that.
      if (!m_pcmOutput && m_sinkFormat.m_streamInfo.m_type == CAEStreamInfo::STREAM_TYPE_TRUEHD)
        str.m_syncError /= TRUEHD_SYNC_ERROR_SCALE;
      if (stream->m_processingBuffers)
      {
        str.m_resampleRatio = stream->m_processingBuffers->GetRR();
        delay += stream->m_processingBuffers->GetDelay();
      }
      else
      {
        str.m_resampleRatio = 1.0;
      }

      std::unique_lock lock(stream->m_statsLock);
      std::deque<CSampleBuffer*>::iterator itBuf;
      for(itBuf=stream->m_processingSamples.begin(); itBuf!=stream->m_processingSamples.end(); ++itBuf)
      {
        if (m_pcmOutput)
          delay += (float)(*itBuf)->pkt->nb_samples / (*itBuf)->pkt->config.sample_rate;
        else
          delay += static_cast<float>(m_sinkFormat.m_streamInfo.GetDuration() / 1000.0);
      }
      str.m_bufferedTime = static_cast<double>(delay);
      stream->m_bufferedTime = 0;
      break;
    }
  }
}

// this is used to sync a/v so we need to add sink latency here
void CEngineStats::GetDelay(AEDelayStatus& status, CActiveAEStream *stream)
{
  std::unique_lock lock(m_lock);
  GetDelayLocked(status);
  status.delay += static_cast<double>(m_sinkLatency);

  for (auto &str : m_streamStats)
  {
    if (str.m_streamId == stream->m_id)
    {
      std::unique_lock lock(stream->m_statsLock);
      float buffertime = static_cast<float>(str.m_bufferedTime) + stream->m_bufferedTime;
      status.delay += static_cast<double>(buffertime) * str.m_resampleRatio;
      return;
    }
  }
}

void CEngineStats::SetFollowsClock(unsigned int streamid, bool follows)
{
  std::unique_lock lock(m_lock);
  for (auto& str : m_streamStats)
    if (str.m_streamId == streamid)
      str.m_followsClock = follows;
}

// The player starts its clock from what a stream that waits paused tells (GetDelay()), and resumes
// it. An output that is kept alive takes a period of the sink's silence after another meanwhile, and
// one that started between that reading and the time that the sink heard of the resume was in no
// count: the sound started a period late (50 ms of PCM, 3 starts of 18 on the simulated device, on a
// loaded host; left to the player, it stays so), or passthrough left its first packet out for it. The
// reading that a clock is started from (CActiveAEStream::GetStartDelay()) holds that silence, as the
// measure of a placed start does.
double CEngineStats::GetClockDelay(CActiveAEStream* stream, double speed, bool holdSilence)
{
  std::unique_lock lock(m_lock);
  if (holdSilence)
    HoldSilence();
  AEDelayStatus status;
  GetDelay(status, stream);
  const double delay = status.GetDelay();
  for (const auto& str : m_streamStats)
  {
    if (str.m_streamId == stream->m_id && str.m_followsClock)
    {
      // What the stream has queued is time of its clock as it is: delay has it at the ratio that it
      // is resampled at, which is not known before the stream has started. The rest is what the
      // output has before it, and the clock runs on at its speed until that has played.
      std::unique_lock streamLock(stream->m_statsLock);
      const float queued = static_cast<float>(str.m_bufferedTime) + stream->m_bufferedTime;
      return delay * speed + static_cast<double>(queued) * (1.0 - str.m_resampleRatio * speed);
    }
  }
  return delay;
}

// this is used to sync a/v so we need to add sink latency here
void CEngineStats::GetSyncInfo(CAESyncInfo& info, CActiveAEStream *stream)
{
  std::unique_lock lock(m_lock);
  AEDelayStatus status;
  GetDelayLocked(status);
  status.delay += static_cast<double>(m_sinkLatency);

  for (auto &str : m_streamStats)
  {
    if (str.m_streamId == stream->m_id)
    {
      std::unique_lock lock(stream->m_statsLock);
      float buffertime = static_cast<float>(str.m_bufferedTime) + stream->m_bufferedTime;
      status.delay += static_cast<double>(buffertime) * str.m_resampleRatio;
      info.delay = status.GetDelay();
      info.error = str.m_syncError;
      info.errortime = str.m_errorTime;
      info.state = str.m_syncState;
      info.rr = str.m_resampleRatio;
      return;
    }
  }
}

float CEngineStats::GetCacheTime(CActiveAEStream *stream)
{
  std::unique_lock lock(m_lock);
  float delay = 0;

  for (auto &str : m_streamStats)
  {
    if (str.m_streamId == stream->m_id)
    {
      std::unique_lock lock(stream->m_statsLock);
      float buffertime = static_cast<float>(str.m_bufferedTime) + stream->m_bufferedTime;
      delay += buffertime * static_cast<float>(str.m_resampleRatio);
      break;
    }
  }
  return delay;
}

float CEngineStats::GetCacheTotal()
{
  return MAX_CACHE_LEVEL;
}

float CEngineStats::GetMaxDelay() const
{
  std::unique_lock lock(m_lock);
  // (Hades: with what the chain holds: a live input starts its clock this far behind)
  return MAX_CACHE_LEVEL + MAX_WATER_LEVEL + m_sinkCacheTotal + static_cast<float>(m_chainDelay);
}

float CEngineStats::GetWaterLevel()
{
  std::unique_lock lock(m_lock);
  if (m_pcmOutput)
    return static_cast<float>(m_bufferedSamples) / m_sinkSampleRate;
  else
    return static_cast<float>(static_cast<double>(m_bufferedSamples) *
                              m_sinkFormat.m_streamInfo.GetDuration() / 1000.0);
}

void CEngineStats::SetSuspended(bool state)
{
  std::unique_lock lock(m_lock);
  m_suspended = state;
}

bool CEngineStats::IsSuspended()
{
  std::unique_lock lock(m_lock);
  return m_suspended;
}

void CEngineStats::SetCurrentSinkFormat(const AEAudioFormat& SinkFormat)
{
  std::unique_lock lock(m_lock);
  m_sinkFormat = SinkFormat;
}

AEAudioFormat CEngineStats::GetCurrentSinkFormat()
{
  std::unique_lock lock(m_lock);
  return m_sinkFormat;
}

CActiveAE::CActiveAE() :
  CThread("ActiveAE"),
  m_controlPort("OutputControlPort", &m_inMsgEvent, &m_outMsgEvent),
  m_dataPort("OutputDataPort", &m_inMsgEvent, &m_outMsgEvent),
  m_sink(&m_outMsgEvent)
{
  m_volume = 1.0;
  m_volumeScaled = 1.0;
  m_aeVolume = 1.0;
  m_muted = false;
  m_aeMuted = false;
  m_mode = MODE_PCM;
  m_encoder = NULL;
  m_vizInitialized = false;
  m_sinkHasVolume = false;
  m_aeGUISoundForce = false;
  m_stats.Reset(48000, true);
  m_streamIdGen = 0;

  m_settingsHandler = std::make_unique<CActiveAESettings>(*this);
}

CActiveAE::~CActiveAE()
{
  m_settingsHandler.reset();

  Dispose();
  // Hades: a pool gives back the sound that it holds of the others when it goes: the output's (a
  // member before them) and those put aside do it while the others are there
  m_sinkBuffers.reset();
  m_vizBuffers.reset();
  ClearDiscardedBuffers();
  delete m_encoder;
}

void CActiveAE::Dispose()
{
  if (m_isWinSysReg)
  {
    CWinSystemBase *winsystem = CServiceBroker::GetWinSystem();
    if (winsystem)
      winsystem->Unregister(this);
    m_isWinSysReg = false;
  }

  // (Hades: no wake-up of the device change events kept comes after this)
  m_extDeviceChangeTimer.Stop(true);
  m_extEldAwayTimer.Stop(true);
  m_bStop = true;
  m_outMsgEvent.Set();
  StopThread();
  m_controlPort.Purge();
  // The worker may have stopped with GUI sounds still on the queue, in particular
  // while suspended. Only FREESOUND transfers ownership back from the caller.
  Message* msg;
  while (m_dataPort.ReceiveInMessage(&msg))
    msg->Release();
  while (m_dataPort.ReceiveOutMessage(&msg))
  {
    if (msg->signal == CActiveAEDataProtocol::FREESOUND)
      DiscardSound(SoundFromMessage(*msg));
    msg->Release();
  }
  m_sink.Dispose();
}

//-----------------------------------------------------------------------------
// Behavior
//-----------------------------------------------------------------------------

enum AE_STATES
{
  AE_TOP = 0,                      // 0
  AE_TOP_WAIT_PRECOND,             // 1
  AE_TOP_ERROR,                    // 2
  AE_TOP_UNCONFIGURED,             // 3
  AE_TOP_RECONFIGURING,            // 4
  AE_TOP_CONFIGURED,               // 5
  AE_TOP_CONFIGURED_SUSPEND,       // 6
  AE_TOP_CONFIGURED_IDLE,          // 6
  AE_TOP_CONFIGURED_PLAY,          // 7
};

int AE_parentStates[] = {
    -1,
    0, //TOP_ERROR
    0, //AE_TOP_WAIT_PRECOND
    0, //TOP_UNCONFIGURED
    0, //TOP_CONFIGURED
    0, //TOP_RECONFIGURING
    5, //TOP_CONFIGURED_SUSPEND
    5, //TOP_CONFIGURED_IDLE
    5, //TOP_CONFIGURED_PLAY
};

void CActiveAE::StateMachine(int signal, Protocol *port, Message *msg)
{
  for (int state = m_state; ; state = AE_parentStates[state])
  {
    switch (state)
    {
    case AE_TOP: // TOP
      if (port == &m_controlPort)
      {
        switch (signal)
        {
        case CActiveAEControlProtocol::GETSTATE:
          msg->Reply(CActiveAEControlProtocol::ACC, &m_state, sizeof(m_state));
          return;
        case CActiveAEControlProtocol::VOLUME:
          m_volume = *(float*)msg->data;
          m_volumeScaled = CAEUtil::GainToScale(CAEUtil::PercentToGain(m_volume));
          if (m_sinkHasVolume)
            m_sink.m_controlPort.SendOutMessage(CSinkControlProtocol::VOLUME, &m_volume, sizeof(float));
          return;
        case CActiveAEControlProtocol::MUTE:
          m_muted = *(bool*)msg->data;
          return;
        case CActiveAEControlProtocol::KEEPCONFIG:
          m_extKeepConfig = std::chrono::milliseconds(*reinterpret_cast<unsigned int*>(msg->data));
          return;
        case CActiveAEControlProtocol::DISPLAYRESET:
          return;
        case CActiveAEControlProtocol::DISPLAYLOST:
          // a state that does not act on it (unconfigured, draining to reconfigure) still
          // answers: OnLostDisplay() waits for this on the thread that changes the mode
          msg->Reply(CActiveAEControlProtocol::ACC);
          return;
        case CActiveAEControlProtocol::APPFOCUSED:
          m_sink.m_controlPort.SendOutMessage(CSinkControlProtocol::APPFOCUSED, msg->data, sizeof(bool));
          return;
        case CActiveAEControlProtocol::YIELDDEVICE:
        {
          Message* sinkReply = nullptr;
          bool success = false;
          if (m_sink.m_controlPort.SendOutMessageSync(CSinkControlProtocol::RESERVE, &sinkReply, 1s,
                                                      msg->data, sizeof(bool)))
          {
            success = sinkReply->signal == CSinkControlProtocol::ACC;
            sinkReply->Release();
          }
          if (!success)
            CLog::LogF(LOGERROR, "sink failed to handle the yield request");
          msg->Reply(success ? CActiveAEControlProtocol::ACC : CActiveAEControlProtocol::ERR);
          return;
        }
        case CActiveAEControlProtocol::STREAMRESAMPLEMODE:
          MsgStreamParameter *par;
          par = reinterpret_cast<MsgStreamParameter*>(msg->data);
          if (par->stream)
          {
            par->stream->m_resampleMode = par->parameter.int_par;
            par->stream->m_resampleIntegral = 0.0;
            m_stats.SetFollowsClock(par->stream->m_id, par->parameter.int_par != 0); // (Hades)
          }
          ConfigureLowLatency();
          return;

        // Hades: the orders of a stream, in the states without an output that plays (an error, a
        // change of the configuration). They were dropped there: a stream whose resume came while
        // the output could not be opened stayed paused once it could, a flush was answered by
        // nobody, and a volume or a replay gain was lost for the rest of the stream.
        case CActiveAEControlProtocol::PAUSESTREAM:
          PauseWithoutOutput(*reinterpret_cast<CActiveAEStream**>(msg->data));
          return;
        case CActiveAEControlProtocol::RESUMESTREAM:
          ResumeWithoutOutput(*reinterpret_cast<CActiveAEStream**>(msg->data));
          return;
        case CActiveAEControlProtocol::FLUSHSTREAM:
          FlushRequested(msg);
          return;
        case CActiveAEControlProtocol::STREAMAMP:
          par = reinterpret_cast<MsgStreamParameter*>(msg->data);
          par->stream->m_limiter.SetAmplification(par->parameter.float_par);
          par->stream->m_amplify = par->parameter.float_par;
          return;
        case CActiveAEControlProtocol::STREAMVOLUME:
          par = reinterpret_cast<MsgStreamParameter*>(msg->data);
          par->stream->m_volume = par->parameter.float_par;
          return;
        case CActiveAEControlProtocol::STREAMRGAIN:
          par = reinterpret_cast<MsgStreamParameter*>(msg->data);
          par->stream->m_rgain = par->parameter.float_par;
          return;
        case CActiveAEControlProtocol::STREAMRESAMPLERATIO:
          par = reinterpret_cast<MsgStreamParameter*>(msg->data);
          if (par->stream->m_processingBuffers)
          {
            par->stream->m_processingBuffers->SetRR(par->parameter.double_par,
                                                    m_settings.atempoThreshold);
          }
          return;
        case CActiveAEControlProtocol::STREAMFFMPEGINFO:
          MsgStreamFFmpegInfo* info;
          info = reinterpret_cast<MsgStreamFFmpegInfo*>(msg->data);
          info->stream->m_profile = info->profile;
          info->stream->m_matrixEncoding = info->matrix_encoding;
          info->stream->m_audioServiceType = info->audio_service_type;
          return;
        case CActiveAEControlProtocol::STREAMFADE:
          MsgStreamFade* fade;
          fade = reinterpret_cast<MsgStreamFade*>(msg->data);
          if (StartChainFade(*fade)) // (Hades)
            return;
          fade->stream->m_fadingBase = fade->from;
          fade->stream->m_fadingTarget = fade->target;
          fade->stream->m_fadingTime = fade->millis;
          fade->stream->m_fadingSamples = -1;
          fade->stream->m_fadeToPause = fade->pause && !fade->stream->m_pClock;
          return;
        case CActiveAEControlProtocol::STOPSOUND:
          SStopSound(SoundFromMessage(*msg));
          return;
        default:
          break;
        }
      }
      else if (port == &m_dataPort)
      {
        switch (signal)
        {
        case CActiveAEDataProtocol::NEWSOUND:
          CActiveAESound *sound;
          sound = SoundFromMessage(*msg);
          if (sound)
          {
            m_sounds.push_back(sound);
            ResampleSounds();
          }
          return;
        case CActiveAEDataProtocol::FREESTREAM:
          MsgStreamFree *msgStreamFree;
          // The message carries the structure itself, as the handler of the configured states
          // reads it. Read as a pointer to it, the stream was never found: it stayed in the list
          // for good, and a leftover passthrough stream makes CreateStream() refuse every other.
          msgStreamFree = reinterpret_cast<MsgStreamFree*>(msg->data);
          DiscardStream(msgStreamFree->stream);
          msg->Reply(CActiveAEDataProtocol::ACC);
          // the sink may open without the stream: do not wait for the next retry
          if (m_state == AE_TOP_ERROR)
          {
            m_extErrorRetries = 0;
            m_extTimeout = 0ms;
          }
          return;
        case CActiveAEDataProtocol::FREESOUND:
          DiscardSound(SoundFromMessage(*msg));
          return;
        // Hades: the samples of a stream are taken in every state
        case CActiveAEDataProtocol::STREAMSAMPLE:
          TakeStreamSample(*reinterpret_cast<MsgStreamSample*>(msg->data));
          return;
        case CActiveAEDataProtocol::DRAINSTREAM:
          CActiveAEStream *stream;
          stream = *(CActiveAEStream**)msg->data;
          stream->m_drain = true;
          // a stream that was made while the sink could not be opened has no buffers
          if (stream->m_processingBuffers)
            stream->m_processingBuffers->SetDrain(true);
          msg->Reply(CActiveAEDataProtocol::ACC);
          stream->m_streamPort->SendInMessage(CActiveAEDataProtocol::STREAMDRAINED);
          return;
        default:
          break;
        }
      }
      else if (port == &m_sink.m_dataPort)
      {
        switch (signal)
        {
        case CSinkDataProtocol::RETURNSAMPLE:
        // (Hades: a packet that the sink gave back unwritten after a pause that HoldRawStream() did
        // not wait for to the end: it goes back to its pool, as a flush has it)
        case CSinkDataProtocol::RETURNUNWRITTEN:
          CSampleBuffer **buffer;
          buffer = (CSampleBuffer**)msg->data;
          if (buffer)
          {
            (*buffer)->Return();
          }
          return;
        // (Hades: the output is opened again in any case: in an error, or by a reconfiguration)
        case CSinkDataProtocol::OPENFAILED:
          m_sinkInitFailed = true;
          return;
        default:
          break;
        }
      }
      {
        std::string portName = port == NULL ? "timer" : port->portName;
        CLog::Log(LOGWARNING, "CActiveAE::{} - signal: {} from port: {} not handled for state: {}",
                  __FUNCTION__, signal, portName, m_state);
      }
      return;

    case AE_TOP_WAIT_PRECOND:
      if (port == &m_controlPort)
      {
        switch (signal)
        {
          case CActiveAEControlProtocol::INIT:
            LoadSettings();
            if (!m_settings.device.empty() && CAESinkFactory::HasSinks())
            {
              m_state = AE_TOP_UNCONFIGURED;
              m_bStateMachineSelfTrigger = true;
            }
            else
            {
              // Application can't handle error case and work without an AE
              msg->Reply(CActiveAEControlProtocol::ACC);
            }
            return;

          case CActiveAEControlProtocol::DEVICECHANGE:
          case CActiveAEControlProtocol::DEFAULTDEVICECHANGE:
          case CActiveAEControlProtocol::DEVICECOUNTCHANGE:
            LoadSettings();
            if (!m_settings.device.empty() && CAESinkFactory::HasSinks())
            {
              m_controlPort.SendOutMessage(CActiveAEControlProtocol::INIT);
            }
            return;

          // see AE_TOP_ERROR
          case CActiveAEControlProtocol::DISPLAYLOST:
            msg->Reply(CActiveAEControlProtocol::ACC);
            return;

          default:
            break;
        }
      }
      else if (port == &m_dataPort)
      {
        switch (signal)
        {
          // see AE_TOP_ERROR
          case CActiveAEDataProtocol::NEWSTREAM:
            msg->Reply(CActiveAEDataProtocol::ERR);
            return;

          default:
            break;
        }
      }
      break;

    case AE_TOP_ERROR:
      if (port == &m_controlPort)
      {
        switch (signal)
        {
          case CActiveAEControlProtocol::DEVICECHANGE:
          case CActiveAEControlProtocol::DEFAULTDEVICECHANGE:
          case CActiveAEControlProtocol::DEVICECOUNTCHANGE:
            // (Hades: not while the display is lost, see DISPLAYLOST)
            if (m_extTimeout != 0ms && !m_extDisplayLost)
            {
              m_sink.EnumerateSinkList(true, "");
              m_extErrorRetries = 0;
              m_extTimeout = 0ms;
            }
            return;
          case CActiveAEControlProtocol::RECONFIGURE:
            m_extErrorRetries = 0;
            m_extTimeout = 0ms;
            return;
          // There is no sink to suspend. Without an answer the caller, which is the thread of the
          // user interface, waits five seconds at every change of the display mode.
          case CActiveAEControlProtocol::DISPLAYLOST:
            msg->Reply(CActiveAEControlProtocol::ACC);
            // Hades: and an HDMI device goes away with the display and comes back with it: a retry
            // in between opens nothing, or a device that is going, and each of the device changes
            // that the change of mode brings asked for one. The next try is when the display is
            // back, or after DISPLAY_LOST_RETRY if it never says so.
            m_extDisplayLost = true;
            m_extTimeout = DISPLAY_LOST_RETRY;
            return;
          // Hades: the display is back (also when it took longer than DISPLAY_LOST_RETRY): the
          // devices as they are now, and the sink at once rather than at the end of the wait
          case CActiveAEControlProtocol::DISPLAYRESET:
            m_extDisplayLost = false;
            m_sink.EnumerateSinkList(true, "");
            m_extErrorRetries = 0;
            m_extTimeout = 0ms;
            return;
          default:
            break;
        }
      }
      else if (port == &m_dataPort)
      {
        switch (signal)
        {
          // No stream can be served without a sink. Without an answer the caller waits ten seconds
          // and fails all the same, even when the sink is back by then, because the request is
          // dropped here. A caller that wants to wait for the sink asks again.
          case CActiveAEDataProtocol::NEWSTREAM:
            msg->Reply(CActiveAEDataProtocol::ERR);
            return;
          default:
            break;
        }
      }
      else if (port == NULL) // timeout
      {
        switch (signal)
        {
        case CActiveAEControlProtocol::TIMEOUT:
          // Hades: a lost display that never said it was back: its device changes were not acted
          // on, so the devices are enumerated as for one
          if (m_extDisplayLost)
          {
            m_extDisplayLost = false;
            m_sink.EnumerateSinkList(true, "");
          }
          m_extError = false;
          LoadSettings();
          Configure();
          if (!m_extError)
          {
            m_extErrorRetries = 0;
            m_state = AE_TOP_CONFIGURED_PLAY;
            m_extTimeout = 0ms;
          }
          else
          {
            m_state = AE_TOP_ERROR;
            m_extTimeout = ErrorRetryDelay(++m_extErrorRetries);
          }
          return;
        default:
          break;
        }
      }
      break;

    case AE_TOP_UNCONFIGURED:
      if (port == &m_controlPort)
      {
        switch (signal)
        {
        case CActiveAEControlProtocol::INIT:
          m_extError = false;
          m_sink.EnumerateSinkList(false, "");
          LoadSettings();
          ValidateOutputDevices(true);
          Configure();
          if (!m_isWinSysReg)
          {
            CWinSystemBase *winsystem = CServiceBroker::GetWinSystem();
            if (winsystem)
            {
              winsystem->Register(this);
              m_isWinSysReg = true;
            }
          }
          msg->Reply(CActiveAEControlProtocol::ACC);
          if (!m_extError)
          {
            m_state = AE_TOP_CONFIGURED_IDLE;
            m_extTimeout = 0ms;
          }
          else
          {
            m_state = AE_TOP_ERROR;
            m_extTimeout = 500ms;
          }
          return;

        default:
          break;
        }
      }
      break;

    case AE_TOP_RECONFIGURING:
      // Hades: a device change event is not acted on while the engine drains to reconfigure,
      // and AE_TOP, the parent of this state, dropped it ("not handled"): the outputs stayed as
      // listed before the drain. It is kept, each kind once, and sent again once the engine is
      // configured, or in error (SendKeptDeviceChanges()).
      if (port == &m_controlPort)
      {
        switch (signal)
        {
          case CActiveAEControlProtocol::RECONFIGURE:
            // Keep draining in the old format. Read the latest settings once, before committing
            // to a new output, even if several more notifications arrive during this drain.
            m_reloadSettings = true;
            return;
          case CActiveAEControlProtocol::DEVICECHANGE:
          case CActiveAEControlProtocol::DEFAULTDEVICECHANGE:
          case CActiveAEControlProtocol::DEVICECOUNTCHANGE:
            KeepDeviceChangeWhileReconfiguring(signal, msg);
            return;
          // Hades: the drain plays what each stream has, as the configuration it was queued for:
          // the last pause or resume of a stream is applied once the engine is configured, or in
          // error (ApplyKeptPauses())
          case CActiveAEControlProtocol::PAUSESTREAM:
          case CActiveAEControlProtocol::RESUMESTREAM:
            (*reinterpret_cast<CActiveAEStream**>(msg->data))->m_pauseKept =
                signal == CActiveAEControlProtocol::PAUSESTREAM;
            return;
          default:
            break;
        }
      }
      else if (port == NULL) // timeout
      {
        switch (signal)
        {
        case CActiveAEControlProtocol::TIMEOUT:
          // (Hades: a resampler that did not open drains nothing, and waiting for it was for good)
          if (ResamplerFailed())
          {
            // The retry reads the latest settings.
            m_reloadSettings = false;
            m_state = AE_TOP_ERROR;
            m_extTimeout = 500ms;
            m_extDeferData = false;
            SendKeptDeviceChanges();
            ApplyKeptPauses();
            return;
          }
          // drain
          if (RunStages())
          {
            m_extTimeout = 0ms;
            return;
          }
          if (!m_sinkBuffers->m_inputSamples.empty() || !m_sinkBuffers->m_outputSamples.empty())
          {
            m_extTimeout = 100ms;
            return;
          }
          if (m_reloadSettings && !m_extError)
            ApplyOutputSettings();
          m_reloadSettings = false;
          if (NeedReconfigureSink())
            DrainSink();

          if (!m_extError)
            Configure();
          if (!m_extError)
          {
            m_state = AE_TOP_CONFIGURED_PLAY;
            m_extTimeout = 0ms;
          }
          else
          {
            m_state = AE_TOP_ERROR;
            m_extTimeout = 500ms;
          }
          m_extDeferData = false;
          SendKeptDeviceChanges();
          ApplyKeptPauses();
          return;
        default:
          break;
        }
      }
      break;

    case AE_TOP_CONFIGURED:
      if (port == &m_controlPort)
      {
        bool streaming;
        switch (signal)
        {
        case CActiveAEControlProtocol::RECONFIGURE:
        {
          if (m_streams.empty())
          {
            streaming = false;
            m_sink.m_controlPort.SendOutMessage(CSinkControlProtocol::STREAMING, &streaming, sizeof(bool));
          }
          ApplyOutputSettings();
          if (!NeedReconfigureBuffers() && !NeedReconfigureSink())
            return;
          m_reloadSettings = false;
          m_state = AE_TOP_RECONFIGURING;
          m_extTimeout = 0ms;
          // don't accept any data until we are reconfigured
          m_extDeferData = true;
          return;
        }
        case CActiveAEControlProtocol::SUSPEND:
          m_reloadSettings = false;
          UnconfigureSink();
          m_stats.SetSuspended(true);
          m_state = AE_TOP_CONFIGURED_SUSPEND;
          m_extDeferData = true;
          m_extSuspended = true;
          return;
        case CActiveAEControlProtocol::DISPLAYLOST:
          if (m_sink.GetDeviceType(m_mode == MODE_PCM ? m_settings.device : m_settings.passthroughdevice) == AE_DEVTYPE_HDMI)
          {
            m_reloadSettings = false;
            // Hades: (an ELD that was being waited for is away still: known when the display is back)
            if (m_extEldAway.Waiting())
              m_extSuspendedChanges.Eld(false);
            m_extEldAway.End();
            UnconfigureSink();
            m_stats.SetSuspended(true);
            m_state = AE_TOP_CONFIGURED_SUSPEND;
            m_extDeferData = true;
          }
          msg->Reply(CActiveAEControlProtocol::ACC);
          return;
        case CActiveAEControlProtocol::DEVICECHANGE:
        {
          // Hades: Kodi's bound of three listings of the outputs within a second, with an event
          // over it kept and acted on once when the bound allows, not dropped for good
          // (CDeviceChangePace); the wake-up for that comes back here, marked
          const auto changeStart = std::chrono::steady_clock::now();
          const bool wakeUp = msg->data && msg->data[0] == DEVICE_CHANGE_WAKE_UP;
          // Hades (3.0.1): an ELD that is away is waited for a moment, and one that is back as it was
          // listed needs no listing (CEldAway); not so where an event is kept for one
          const auto then = EldThen(*msg, changeStart);
          if (then != INTERNAL::CEldAway::Then::LIST_AGAIN &&
              then != INTERNAL::CEldAway::Then::OPEN_AGAIN)
            return;
          const bool list =
              then == INTERNAL::CEldAway::Then::LIST_AGAIN || m_extDeviceChangePace.Due();
          switch (m_extDeviceChangePace.Event(changeStart, wakeUp))
          {
            case INTERNAL::CDeviceChangePace::Action::NOTHING:
            case INTERNAL::CDeviceChangePace::Action::KEEP:
              return;
            case INTERNAL::CDeviceChangePace::Action::KEEP_FIRST:
              if (KeepDeviceChangeForLater(changeStart))
                return;
              break;
            case INTERNAL::CDeviceChangePace::Action::ACT:
              break;
          }
          // Hades: told without debug logging, with how long the output was closed (a cut in the
          // sound of whatever plays)
          CLog::Log(LOGINFO,
                    "CActiveAE - device change event{}: the output is closed, {} opened again",
                    wakeUp ? " (for the events kept over the bound of a second)" : "",
                    list ? "the outputs are listed again and it is"
                         : "and with every ELD as the outputs were listed it is");
          UnconfigureSink();
          if (list)
          {
            m_controlPort.PurgeOut(CActiveAEControlProtocol::DEVICECHANGE);
            m_sink.EnumerateSinkList(true, "");
            LoadSettings();
            ValidateOutputDevices(false);
          }
          m_extErrorRetries = 0;
          m_extError = false;
          Configure();
          CLog::Log(LOGINFO, "CActiveAE - device change event: the output was {} after {} ms",
                    m_extError ? "not opened again" : "opened again",
                    std::chrono::duration_cast<std::chrono::milliseconds>(
                        std::chrono::steady_clock::now() - changeStart)
                        .count());
          if (!m_extError)
          {
            m_state = AE_TOP_CONFIGURED_PLAY;
            m_extTimeout = 0ms;
          }
          else
          {
            m_state = AE_TOP_ERROR;
            m_extTimeout = 500ms;
          }
          return;
        }
        case CActiveAEControlProtocol::DEVICECOUNTCHANGE:
        case CActiveAEControlProtocol::DEFAULTDEVICECHANGE:
        {
          // endpoints report several changes for one event, e.g. display audio during a
          // display mode switch, and each of them would enumerate all sinks again
          const bool defaultDeviceChanged =
              m_controlPort.PurgeOut(CActiveAEControlProtocol::DEFAULTDEVICECHANGE) > 0 ||
              signal == CActiveAEControlProtocol::DEFAULTDEVICECHANGE;

          std::string driver;
          if (signal == CActiveAEControlProtocol::DEVICECOUNTCHANGE)
            driver = reinterpret_cast<const char*>(msg->data);

          bool allDrivers = defaultDeviceChanged;
          m_controlPort.PurgeOut(CActiveAEControlProtocol::DEVICECOUNTCHANGE,
                                 [&driver, &allDrivers](const Message& purged)
                                 {
                                   if (driver != reinterpret_cast<const char*>(purged.data))
                                     allDrivers = true;
                                 });
          if (allDrivers)
            driver.clear();

          HandleDeviceCountChange(driver, defaultDeviceChanged);
          return;
        }
        case CActiveAEControlProtocol::PAUSESTREAM:
          PauseWithOutput(*reinterpret_cast<CActiveAEStream**>(msg->data));
          return;
        case CActiveAEControlProtocol::RESUMESTREAM:
          ResumeWithOutput(*reinterpret_cast<CActiveAEStream**>(msg->data));
          m_extTimeout = 0ms;
          return;
        case CActiveAEControlProtocol::FLUSHSTREAM:
          FlushRequested(msg);
          m_extTimeout = 0ms;
          return;
        default:
          break;
        }
      }
      else if (port == &m_dataPort)
      {
        switch (signal)
        {
        case CActiveAEDataProtocol::PLAYSOUND:
          CActiveAESound *sound;
          sound = SoundFromMessage(*msg);
          if (sound && sound->IsContent())
            PlayContentSound(sound);
          else if (sound)
          {
            if (m_settings.guisoundmode == AE_SOUND_OFF ||
               (m_settings.guisoundmode == AE_SOUND_IDLE && !m_streams.empty()))
              return;

            SoundState st = {sound, 0};
            m_sounds_playing.push_back(st);
            m_extTimeout = 0ms;
            m_state = AE_TOP_CONFIGURED_PLAY;
          }
          return;
        case CActiveAEDataProtocol::NEWSTREAM:
          MsgStreamNew *streamMsg;
          CActiveAEStream *stream;
          streamMsg = reinterpret_cast<MsgStreamNew*>(msg->data);
          stream = CreateStream(streamMsg);
          if(stream)
          {
            // Hades: MakeStream() waits ten seconds for the stream. One made after that has
            // nobody to free it: it stayed for good, and a passthrough stream after it was refused
            // (CreateStream()). It is freed as its player would free it: after the orders that its
            // making sent (the control port goes first), and without its clock from now on
            if (!msg->Reply(CActiveAEDataProtocol::ACC, &stream, sizeof(CActiveAEStream*)))
            {
              CLog::Log(LOGWARNING, "ActiveAE - a stream was made after its maker had stopped "
                                    "waiting for it: it is freed");
              if (stream->m_pClock)
                stream->m_pClock->Release();
              MsgStreamFree msgFree;
              msgFree.stream = stream;
              msgFree.finish = false;
              m_dataPort.SendOutMessage(CActiveAEDataProtocol::FREESTREAM, &msgFree,
                                        sizeof(MsgStreamFree));
              return;
            }
            LoadSettings();
            Configure();
            if (!m_extError)
            {
              m_state = AE_TOP_CONFIGURED_PLAY;
              m_extTimeout = 0ms;
            }
            else
            {
              m_state = AE_TOP_ERROR;
              m_extTimeout = 500ms;
            }
          }
          else
            msg->Reply(CActiveAEDataProtocol::ERR);
          return;
        case CActiveAEDataProtocol::STREAMSAMPLE:
          TakeStreamSample(*reinterpret_cast<MsgStreamSample*>(msg->data));
          m_extTimeout = 0ms;
          m_state = AE_TOP_CONFIGURED_PLAY;
          return;
        case CActiveAEDataProtocol::FREESTREAM:
          MsgStreamFree *msgStreamFree;
          msgStreamFree = reinterpret_cast<MsgStreamFree*>(msg->data);
          DiscardStream(msgStreamFree->stream);
          msg->Reply(CActiveAEDataProtocol::ACC);
          if (m_streams.empty())
          {
            if (m_extKeepConfig > 0ms)
              m_extDrainTimer.Set(m_extKeepConfig);
            else
            {
              AEDelayStatus status;
              m_stats.GetDelay(status);
              // (Hades: and until the end of what it left in the chain has been heard)
              if (const size_t rest = m_chain.Rest(); rest > m_chain.Latency())
                status.delay +=
                    static_cast<double>(rest - m_chain.Latency()) / m_internalFormat.m_sampleRate;
              if (msgStreamFree->finish)
                m_extDrainTimer.Set(
                    std::chrono::milliseconds(static_cast<int>(status.GetDelay() * 1000)));
              else
                m_extDrainTimer.Set(
                    std::chrono::milliseconds(static_cast<int>(status.GetDelay() * 1000)) + 1s);
            }
            m_extDrain = true;
          }
          m_extTimeout = 0ms;
          m_state = AE_TOP_CONFIGURED_PLAY;
          return;
        case CActiveAEDataProtocol::DRAINSTREAM:
          stream = *(CActiveAEStream**)msg->data;
          stream->m_drain = true;
          stream->m_processingBuffers->SetDrain(true);
          m_extTimeout = 0ms;
          m_state = AE_TOP_CONFIGURED_PLAY;
          msg->Reply(CActiveAEDataProtocol::ACC);
          return;
        default:
          break;
        }
      }
      else if (port == &m_sink.m_dataPort)
      {
        switch (signal)
        {
        case CSinkDataProtocol::RETURNSAMPLE:
        case CSinkDataProtocol::RETURNUNWRITTEN: // (Hades, see AE_TOP)
          CSampleBuffer **buffer;
          buffer = (CSampleBuffer**)msg->data;
          if (buffer)
          {
            (*buffer)->Return();
          }
          m_extTimeout = 0ms;
          m_state = AE_TOP_CONFIGURED_PLAY;
          return;
        // Hades: the sink was closed (idle, or after an error) and does not open: as an output that
        // does not open when it is configured, it is tried again, and the player knows meanwhile
        case CSinkDataProtocol::OPENFAILED:
          CLog::Log(LOGERROR, "CActiveAE - the output did not open again for a packet");
          m_sinkInitFailed = true;
          m_extError = true;
          m_state = AE_TOP_ERROR;
          m_extTimeout = 500ms;
          return;
        default:
          break;
        }
      }
      break;

    case AE_TOP_CONFIGURED_SUSPEND:
      if (port == &m_controlPort)
      {
        bool displayReset = false;
        switch (signal)
        {
        case CActiveAEControlProtocol::DISPLAYRESET:
          if (m_extSuspended)
            return;
          CLog::Log(LOGDEBUG,"CActiveAE - display reset event");
          displayReset = true;
          [[fallthrough]];
        case CActiveAEControlProtocol::INIT:
          m_extError = false;
          m_extSuspended = false;
          // Hades: and when the display is back after device changes that came while the sink was
          // suspended for it (see DEVICECHANGE below), the outputs as they are now; not where only
          // ELDs changed and every one is back as the last listing read it, which a listing would
          // read again the same (ActiveAESuspendedChanges.h): the audio of a video that starts with
          // a change of mode is then not held back by a listing of every output
          if (displayReset && m_extSuspendedChanges.ListAgain())
            CLog::Log(LOGINFO, "ActiveAE - the outputs changed while the display was being reset: "
                               "they are listed again");
          else if (displayReset && m_extSuspendedChanges.EldsBackAsListed())
            CLog::Log(LOGINFO,
                      "ActiveAE - the ELDs of the outputs changed while the display was being "
                      "reset and are back as they were listed (the same bytes, and no other device "
                      "changed): the outputs are not listed again, and the output is opened again "
                      "as it was");
          if (!displayReset || m_extSuspendedChanges.ListAgain())
          {
            m_controlPort.PurgeOut(CActiveAEControlProtocol::DEVICECHANGE);
            m_controlPort.PurgeOut(CActiveAEControlProtocol::DEFAULTDEVICECHANGE);
            m_controlPort.PurgeOut(CActiveAEControlProtocol::DEVICECOUNTCHANGE);
            m_sink.EnumerateSinkList(true, "");
            LoadSettings();
            ValidateOutputDevices(false);
          }
          else if (m_reloadSettings)
          {
            LoadSettings();
          }
          m_reloadSettings = false;
          m_extSuspendedChanges.Reset();
          Configure();
          if (!displayReset)
            msg->Reply(CActiveAEControlProtocol::ACC);
          if (!m_extError)
          {
            m_state = AE_TOP_CONFIGURED_PLAY;
            m_extTimeout = 0ms;
          }
          else
          {
            m_state = AE_TOP_ERROR;
            m_extTimeout = 500ms;
          }
          m_stats.SetSuspended(false);
          m_extDeferData = false;
          return;
        case CActiveAEControlProtocol::DISPLAYLOST:
          // The output is already suspended. Keep settings and device changes
          // accumulated since the first notification.
          msg->Reply(CActiveAEControlProtocol::ACC);
          return;
        case CActiveAEControlProtocol::SUSPEND:
          m_extSuspended = true;
          return;
        case CActiveAEControlProtocol::RECONFIGURE:
          // Do not reopen the HDMI output before the display is back (or the
          // application resumes). The new settings will be read at that point.
          m_reloadSettings = true;
          return;
        case CActiveAEControlProtocol::DEVICECHANGE:
        case CActiveAEControlProtocol::DEFAULTDEVICECHANGE:
        case CActiveAEControlProtocol::DEVICECOUNTCHANGE:
          // Hades: not acted on while suspended, as before, but not forgotten: a change of display
          // mode takes the audio of an HDMI output away and brings it back (amdgpu tells the audio
          // driver both in the commit that sets the mode), and when that falls here, between
          // DISPLAYLOST and DISPLAYRESET, the outputs were not listed again. A listing read while
          // the audio data were away then stayed (the TV of 2026-10-21 got 5.1 PCM for a film).
          // An ELD event says whether every ELD is as the last listing read it: the last one
          // stands for all (ActiveAESuspendedChanges.h)
          // (3.0.1: the end of a wait that began before is of no use here: DISPLAYLOST)
          if (signal == CActiveAEControlProtocol::DEVICECHANGE && msg->data &&
              msg->data[0] == DEVICE_CHANGE_ELD_WAIT_OVER)
            return;
          if (signal == CActiveAEControlProtocol::DEVICECHANGE && msg->data &&
              (msg->data[0] == DEVICE_CHANGE_ELD_AS_LISTED ||
               msg->data[0] == DEVICE_CHANGE_ELD_CHANGED ||
               msg->data[0] == DEVICE_CHANGE_ELD_AWAY))
            m_extSuspendedChanges.Eld(msg->data[0] == DEVICE_CHANGE_ELD_AS_LISTED);
          else
            m_extSuspendedChanges.Device();
          return;
        default:
          break;
        }
      }
      else if (port == &m_sink.m_dataPort)
      {
        switch (signal)
        {
        case CSinkDataProtocol::RETURNSAMPLE:
        case CSinkDataProtocol::RETURNUNWRITTEN: // (Hades, see AE_TOP)
          CSampleBuffer **buffer;
          buffer = (CSampleBuffer**)msg->data;
          if (buffer)
          {
            (*buffer)->Return();
          }
          return;
        case CSinkDataProtocol::OPENFAILED: // (Hades: it is opened when this state ends)
          return;
        default:
          break;
        }
      }
      else if (port == NULL) // timeout
      {
        switch (signal)
        {
        case CActiveAEControlProtocol::TIMEOUT:
          m_extTimeout = 1000ms;
          return;
        default:
          break;
        }
      }
      break;

    case AE_TOP_CONFIGURED_IDLE:
      if (port == &m_controlPort)
      {
        switch (signal)
        {
        case CActiveAEControlProtocol::RESUMESTREAM:
          CActiveAEStream *stream;
          stream = *(CActiveAEStream**)msg->data;
          // Hades: a stream held at its pause goes on where it was, and the sink is told that it
          // streams again, as in the configured state (it ends the pause bursts of the pause)
          if (stream->m_rawHold)
          {
            if (!ResumeRawStream(stream))
              stream->m_syncState = CAESyncInfo::AESyncState::SYNC_START;
            bool streaming = true;
            m_sink.m_controlPort.SendOutMessage(CSinkControlProtocol::STREAMING, &streaming,
                                                sizeof(bool));
          }
          else
            stream->m_syncState = CAESyncInfo::AESyncState::SYNC_START;
          stream->m_paused = false;
          m_state = AE_TOP_CONFIGURED_PLAY;
          m_extTimeout = 0ms;
          return;
        case CActiveAEControlProtocol::FLUSHSTREAM:
          FlushRequested(msg);
          m_state = AE_TOP_CONFIGURED_PLAY;
          m_extTimeout = 0ms;
          return;
        default:
          break;
        }
      }
      else if (port == NULL) // timeout
      {
        switch (signal)
        {
        case CActiveAEControlProtocol::TIMEOUT:
          ResampleSounds();
          ClearDiscardedBuffers();
          if (m_extDrain)
          {
            if (m_extDrainTimer.IsTimePast())
            {
              Configure();
              if (!m_extError)
              {
                m_state = AE_TOP_CONFIGURED_PLAY;
                m_extTimeout = 0ms;
              }
              else
              {
                m_state = AE_TOP_ERROR;
                m_extTimeout = 500ms;
              }
            }
            else
              m_extTimeout = m_extDrainTimer.GetTimeLeft();
          }
          else
            m_extTimeout = 5000ms;
          return;
        default:
          break;
        }
      }
      break;

    case AE_TOP_CONFIGURED_PLAY:
      if (port == NULL) // timeout
      {
        switch (signal)
        {
        case CActiveAEControlProtocol::TIMEOUT:
          if (m_extError || ResamplerFailed()) // (Hades: ResamplerFailed())
          {
            m_state = AE_TOP_ERROR;
            m_extTimeout = 100ms;
            return;
          }
          if (RunStages())
          {
            m_extTimeout = 0ms;
            return;
          }
          if (!m_extDrain && HasWork())
          {
            ClearDiscardedBuffers();
            m_extTimeout = 100ms;
            return;
          }
          m_extTimeout = 0ms;
          m_state = AE_TOP_CONFIGURED_IDLE;
          return;
        default:
          break;
        }
      }
      break;

    default: // we are in no state, should not happen
      CLog::Log(LOGERROR, "CActiveAE::{} - no valid state: {}", __FUNCTION__, m_state);
      return;
    }
  } // for
}

void CActiveAE::Process()
{
  Message *msg = NULL;
  Protocol *port = NULL;
  bool gotMsg;
  XbmcThreads::EndTime<> timer;

  m_state = AE_TOP_WAIT_PRECOND;
  m_extTimeout = 1000ms;
  m_bStateMachineSelfTrigger = false;
  m_extDrain = false;
  m_extDeferData = false;
  m_extKeepConfig = 0ms;

  // start sink
  m_sink.Start();

  while (!m_bStop)
  {
    gotMsg = false;
    timer.Set(m_extTimeout);
    m_noSink = m_state == AE_TOP_ERROR || m_state == AE_TOP_WAIT_PRECOND;

    if (m_bStateMachineSelfTrigger)
    {
      m_bStateMachineSelfTrigger = false;
      // self trigger state machine
      StateMachine(msg->signal, port, msg);
      if (!m_bStateMachineSelfTrigger)
      {
        msg->Release();
        msg = NULL;
      }
      continue;
    }
    // check control port
    else if (m_controlPort.ReceiveOutMessage(&msg))
    {
      gotMsg = true;
      port = &m_controlPort;
    }
    // check sink data port
    else if (m_sink.m_dataPort.ReceiveInMessage(&msg))
    {
      gotMsg = true;
      port = &m_sink.m_dataPort;
    }
    else if (!m_extDeferData)
    {
      // check data port
      if (m_dataPort.ReceiveOutMessage(&msg))
      {
        gotMsg = true;
        port = &m_dataPort;
      }
      // stream data ports
      else
      {
        std::list<CActiveAEStream*>::iterator it;
        for(it=m_streams.begin(); it!=m_streams.end(); ++it)
        {
          if((*it)->m_streamPort->ReceiveOutMessage(&msg))
          {
            gotMsg = true;
            port = &m_dataPort;
            break;
          }
        }
      }
    }

    if (gotMsg)
    {
      StateMachine(msg->signal, port, msg);
      if (!m_bStateMachineSelfTrigger)
      {
        msg->Release();
        msg = NULL;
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
      msg->signal = CActiveAEControlProtocol::TIMEOUT;
      port = 0;
      // signal timeout to state machine
      StateMachine(msg->signal, port, msg);
      if (!m_bStateMachineSelfTrigger)
      {
        msg->Release();
        msg = NULL;
      }
    }
  }
}

AEAudioFormat CActiveAE::GetInputFormat(AEAudioFormat *desiredFmt)
{
  AEAudioFormat inputFormat;

  if (m_streams.empty())
  {
    inputFormat.m_dataFormat    = AE_FMT_FLOAT;
    inputFormat.m_sampleRate    = 48000;
    inputFormat.m_channelLayout = AE_CH_LAYOUT_2_0;
    inputFormat.m_frames        = 0;
    inputFormat.m_frameSize     = 0;
  }
  // force input format after unpausing slave
  else if (desiredFmt != NULL)
  {
    inputFormat = *desiredFmt;
  }
  // keep format when having multiple streams
  else if (m_streams.size() > 1 && m_silenceBuffers == NULL)
  {
    inputFormat = m_inputFormat;
  }
  else
  {
    inputFormat = m_streams.front()->m_format;
    m_inputFormat = inputFormat;
  }

  return inputFormat;
}

void CActiveAE::Configure(AEAudioFormat *desiredFmt)
{
  bool initSink = false;

  AEAudioFormat sinkInputFormat, inputFormat;
  AEAudioFormat oldInternalFormat = m_internalFormat;
  AEAudioFormat oldSinkRequestFormat = m_sinkRequestFormat;

  inputFormat = GetInputFormat(desiredFmt);

  m_sinkRequestFormat = inputFormat;
  ApplySettingsToFormat(m_sinkRequestFormat, m_settings, (int*)&m_mode);
  m_extKeepConfig = 0ms;

  std::string device = (m_sinkRequestFormat.m_dataFormat == AE_FMT_RAW) ? m_settings.passthroughdevice : m_settings.device;

  const AESinkDevice dev = CAESinkFactory::ParseDevice(device);
  const bool requestedDefaultDevice = IsDefaultDevice(dev);

  // After an InitSink() that failed, m_sinkRequestFormat already holds the request that failed:
  // compared with itself, the next attempt would not open the sink, and would configure the
  // buffers and the resamplers for the format of a sink that is no longer there.
  if (m_sinkInitFailed ||
      (!CompareFormat(m_sinkRequestFormat, m_sinkFormat) &&
       !CompareFormat(m_sinkRequestFormat, oldSinkRequestFormat)) ||
      m_currDevice.compare(dev.name) != 0 || m_settings.driver.compare(dev.driver) != 0)
  {
    // (Hades: as what the streams have, below)
    for (CActiveAEStream* stream : m_streams)
      DropRawHold(stream, "the output is opened again");
    // (Hades: the output is opened again: no longer suspended, as Kodi had it with the flush below,
    // CEngineStats::Reset())
    m_stats.SetSuspended(false);
    FlushEngine();
    m_sinkInitFailed = !InitSink();
    if (m_sinkInitFailed)
      return;
    m_settings.driver = dev.driver;
    m_currDevice = dev.name;
    m_currentDeviceFollowsDefault =
        requestedDefaultDevice || !IsSameDevice(m_openedDriver, m_openedDevice, dev);
    initSink = true;
    m_stats.Reset(m_sinkFormat.m_sampleRate, m_mode == MODE_PCM);
    m_sink.m_controlPort.SendOutMessage(CSinkControlProtocol::VOLUME, &m_volume, sizeof(float));
    for (CActiveAEStream* stream : m_streams)
      SyncWithNewOutput(stream);

    if (m_sinkRequestFormat.m_dataFormat != AE_FMT_RAW)
    {
      // limit buffer size in case of sink returns large buffer
      double buffertime = (double)m_sinkFormat.m_frames / m_sinkFormat.m_sampleRate;
      if (buffertime > MAX_BUFFER_TIME)
      {
        CLog::Log(LOGWARNING,
                  "ActiveAE::{} - sink returned large period time of {} ms, reducing to {} ms",
                  __FUNCTION__, (int)(buffertime * 1000), (int)(MAX_BUFFER_TIME * 1000));
        m_sinkFormat.m_frames = MAX_BUFFER_TIME * m_sinkFormat.m_sampleRate;
      }
    }
  }

  if (m_silenceBuffers)
  {
    m_discardBufferPools.push_back(std::move(m_silenceBuffers));
    m_silenceBuffers = NULL;
  }

  // buffers for driving gui sounds if no streams are active
  if (m_streams.empty())
  {
    inputFormat = m_sinkFormat;
    if (m_sinkFormat.m_channelLayout.Count() > m_sinkRequestFormat.m_channelLayout.Count())
    {
      inputFormat.m_channelLayout = m_sinkRequestFormat.m_channelLayout;
      inputFormat.m_channelLayout.ResolveChannels(m_sinkFormat.m_channelLayout);
    }
    inputFormat.m_dataFormat = AE_FMT_FLOAT;
    inputFormat.m_frameSize = inputFormat.m_channelLayout.Count() *
                              (CAEUtil::DataFormatToBits(inputFormat.m_dataFormat) >> 3);
    m_silenceBuffers = std::make_unique<CActiveAEBufferPool>(inputFormat);
    m_silenceBuffers->Create(MAX_WATER_LEVEL*1000);
    sinkInputFormat = inputFormat;
    m_internalFormat = inputFormat;

    bool streaming = false;
    m_sink.m_controlPort.SendOutMessage(CSinkControlProtocol::STREAMING, &streaming, sizeof(bool));

    delete m_encoder;
    m_encoder = NULL;

    if (m_encoderBuffers)
    {
      m_discardBufferPools.push_back(std::move(m_encoderBuffers));
    }
    if (m_vizBuffers)
    {
      m_discardBufferPools.push_back(std::move(m_vizBuffers));
    }
    if (m_vizBuffersInput)
    {
      m_discardBufferPools.push_back(std::move(m_vizBuffersInput));
    }
  }
  // resample buffers for streams
  else
  {
    // Hades: the only stream, paused once it had started (PauseWithOutput()), is still paused: the
    // sink is told so again (STREAMPAUSED), not that it streams, which held the output for good,
    // whatever "Keep audio device alive" says, and ended the pause bursts of a pause that keeps its
    // packets
    if (m_streams.size() == 1 && m_streams.front()->m_paused && m_streams.front()->m_started)
      m_sink.m_controlPort.SendOutMessage(CSinkControlProtocol::STREAMPAUSED);
    else
    {
      bool streaming = true;
      m_sink.m_controlPort.SendOutMessage(CSinkControlProtocol::STREAMING, &streaming,
                                          sizeof(bool));
    }

    AEAudioFormat outputFormat;
    if (m_mode == MODE_RAW)
    {
      inputFormat.m_frames = m_sinkFormat.m_frames;
      outputFormat = inputFormat;
      sinkInputFormat = m_sinkFormat;
    }
    // transcode everything with more than 2 channels
    else if (m_mode == MODE_TRANSCODE)
    {
      outputFormat = inputFormat;
      outputFormat.m_dataFormat = AE_FMT_FLOATP;
      outputFormat.m_sampleRate = 48000;
      outputFormat.m_streamInfo.m_type = m_sinkRequestFormat.m_streamInfo.m_type;

      // setup encoder
      if (!m_encoder)
      {
        m_encoder = new CAEEncoderFFmpeg();
        const CAEStreamInfo::DataType wanted = outputFormat.m_streamInfo.m_type;
        const bool opened = m_encoder->Initialize(outputFormat, true);
        m_encoderFormat = outputFormat;
        // Hades: fail closed for the Dolby of a display of stereo PCM (DolbyForDisplay(), which
        // tried the encoder already): an encoder that does not open, or opens another format than
        // the sink was opened for, is not used, and the engine is configured again with PCM,
        // mixed down to stereo as before. ("Enable Dolby Digital transcoding" is as Kodi has it.)
        if (!m_settings.ac3transcode &&
            m_settings.dolbyForDisplay != CAEStreamInfo::STREAM_TYPE_NULL &&
            (!opened || outputFormat.m_streamInfo.m_type != wanted))
        {
          CLog::Log(LOGERROR,
                    "ActiveAE - the encoder of {} did not open: multichannel tracks that Kodi "
                    "decodes are mixed down to stereo PCM",
                    CAEUtil::StreamTypeToStr(wanted));
          m_encoderOpens[wanted] = false;
          delete m_encoder;
          m_encoder = nullptr;
          m_settings.dolbyForDisplay = CAEStreamInfo::STREAM_TYPE_NULL;
          Configure(desiredFmt);
          return;
        }
      }
      else
        outputFormat = m_encoderFormat;

      outputFormat.m_channelLayout = m_encoderFormat.m_channelLayout;
      outputFormat.m_frames = m_encoderFormat.m_frames;

      // encoder buffer
      if (m_encoder->GetCodecID() == AV_CODEC_ID_AC3 || m_encoder->GetCodecID() == AV_CODEC_ID_EAC3)
      {
        AEAudioFormat format;
        format.m_channelLayout += AE_CH_FC;
        format.m_dataFormat = AE_FMT_RAW;
        format.m_sampleRate = 48000;
        format.m_channelLayout = AE_CH_LAYOUT_2_0;
        format.m_streamInfo.m_type = (m_encoder->GetCodecID() == AV_CODEC_ID_EAC3)
                                         ? CAEStreamInfo::STREAM_TYPE_EAC3
                                         : CAEStreamInfo::STREAM_TYPE_AC3;
        format.m_streamInfo.m_channels = 2;
        format.m_streamInfo.m_sampleRate = 48000;
        format.m_streamInfo.m_frameSize = m_encoderFormat.m_frames;
        //! @todo implement
        if (m_encoderBuffers && initSink)
        {
          m_discardBufferPools.push_back(std::move(m_encoderBuffers));
        }
        if (!m_encoderBuffers)
        {
          m_encoderBuffers = std::make_unique<CActiveAEBufferPool>(format);
          m_encoderBuffers->Create(MAX_WATER_LEVEL*1000);
        }
      }

      sinkInputFormat = m_sinkFormat;
    }
    else
    {
      outputFormat = m_sinkFormat;
      outputFormat.m_dataFormat = AE_IS_PLANAR(outputFormat.m_dataFormat) ? AE_FMT_FLOATP : AE_FMT_FLOAT;
      outputFormat.m_frameSize = outputFormat.m_channelLayout.Count() *
                                 (CAEUtil::DataFormatToBits(outputFormat.m_dataFormat) >> 3);

      // due to channel ordering of the driver, a sink may return more channels than
      // requested, i.e. 2.1 request returns FL,FR,BL,BR,FC,LFE for ALSA
      // in this case we need to downmix to requested format
      if (m_sinkFormat.m_channelLayout.Count() > m_sinkRequestFormat.m_channelLayout.Count())
      {
        outputFormat.m_channelLayout = m_sinkRequestFormat.m_channelLayout;
        outputFormat.m_channelLayout.ResolveChannels(m_sinkFormat.m_channelLayout);
      }

      // internally we use ffmpeg layouts, means that layout won't change in resample
      // stage. preserve correct layout for sink stage where remapping is done
      uint64_t avlayout = CAEUtil::GetAVChannelLayout(outputFormat.m_channelLayout);
      outputFormat.m_channelLayout = CAEUtil::GetAEChannelLayout(avlayout);

      //! @todo adjust to decoder
      sinkInputFormat = outputFormat;
    }
    if (!CActiveAEBufferPool::HasPeriod(outputFormat))
    {
      CLog::Log(LOGERROR, "ActiveAE - no valid period for the audio buffers");
      m_sinkInitFailed = true;
      m_extError = true;
      return;
    }
    m_internalFormat = outputFormat;

    std::list<CActiveAEStream*>::iterator it;
    for(it=m_streams.begin(); it!=m_streams.end(); ++it)
    {
      if (!(*it)->m_inputBuffers)
      {
        // align input buffers with period of sink or encoder
        (*it)->m_format.m_frames = FramesAtRate(m_internalFormat, (*it)->m_format.m_sampleRate);

        // create buffer pool
        (*it)->m_inputBuffers = std::make_unique<CActiveAEBufferPool>((*it)->m_format);
        (*it)->m_inputBuffers->Create(MAX_CACHE_LEVEL*1000);
        {
          // Hades: the player reads it (GetSpace()) on its own thread, under this lock
          std::unique_lock lock((*it)->m_streamLock);
          (*it)->m_streamSpace = (*it)->m_format.m_frameSize * (*it)->m_format.m_frames;
        }

        // if input format does not follow ffmpeg channel mask, we may need to remap channels
        (*it)->InitRemapper();
      }
      double resampleRatio = 1.0;
      if (initSink && (*it)->m_processingBuffers)
      {
        resampleRatio = (*it)->m_processingBuffers->GetRR();
        (*it)->m_processingBuffers->Flush();
        m_discardBufferPools.push_back((*it)->m_processingBuffers->GetResampleBuffers());
        m_discardBufferPools.push_back((*it)->m_processingBuffers->GetAtempoBuffers());
        (*it)->m_processingBuffers.reset();
      }
      if (!(*it)->m_processingBuffers)
      {
        (*it)->m_processingBuffers = std::make_unique<CActiveAEStreamBuffers>(
            (*it)->m_inputBuffers->m_format, outputFormat, m_settings.resampleQuality);
        (*it)->m_processingBuffers->ForceResampler((*it)->m_forceResampler);

        (*it)->m_processingBuffers->Create(MAX_CACHE_LEVEL * 1000, false, m_settings.stereoupmix,
                                           m_settings.normalizelevels, m_settings.mixSubLevel);

        // A stream only sends its resample ratio when it changes, so keep it
        // across a sink change
        (*it)->m_processingBuffers->SetRR(resampleRatio, m_settings.atempoThreshold);
      }
      if (m_mode == MODE_TRANSCODE || m_streams.size() > 1)
        (*it)->m_processingBuffers->FillBuffer();

      // amplification
      (*it)->m_limiter.SetSamplerate(outputFormat.m_sampleRate);
    }

    // update buffered time of streams
    m_stats.AddSamples(0, m_streams);

    // buffers for viz
    if (!(inputFormat.m_dataFormat == AE_FMT_RAW))
    {
      if (initSink && m_vizBuffers)
      {
        m_discardBufferPools.push_back(std::move(m_vizBuffers));
        m_discardBufferPools.push_back(std::move(m_vizBuffersInput));
      }
      if (!m_vizBuffers && !m_audioCallback.empty())
      {
        AEAudioFormat vizFormat = m_internalFormat;
        vizFormat.m_channelLayout = AE_CH_LAYOUT_2_0;
        vizFormat.m_dataFormat = AE_FMT_FLOAT;
        vizFormat.m_sampleRate = 44100;
        vizFormat.m_frames = FramesAtRate(m_internalFormat, vizFormat.m_sampleRate);

        // input buffers
        m_vizBuffersInput = std::make_unique<CActiveAEBufferPool>(m_internalFormat);
        m_vizBuffersInput->Create(2000 + m_stats.GetMaxDelay() * 1000);

        // resample buffers
        m_vizBuffers = std::make_unique<CActiveAEBufferPoolResample>(m_internalFormat, vizFormat,
                                                                     m_settings.resampleQuality);
        //! @todo use cache of sync + water level
        m_vizBuffers->Create(2000 + m_stats.GetMaxDelay() * 1000, false, false);
        m_vizInitialized = false;
      }
    }

    // buffers need to sync
    m_silenceBuffers = std::make_unique<CActiveAEBufferPool>(outputFormat);
    m_silenceBuffers->Create(500);
  }

  // resample buffers for sink
  if (m_sinkBuffers &&
     (m_sinkBuffers->ResamplerFailed() || // (Hades: ResamplerFailed())
      !CompareFormat(m_sinkBuffers->m_format,m_sinkFormat) ||
      !CompareFormat(m_sinkBuffers->m_inputFormat, sinkInputFormat) ||
      m_sinkBuffers->m_format.m_frames != m_sinkFormat.m_frames))
  {
    m_discardBufferPools.push_back(std::move(m_sinkBuffers));
  }
  if (!m_sinkBuffers)
  {
    m_sinkBuffers = std::make_unique<CActiveAEBufferPoolResample>(sinkInputFormat, m_sinkFormat,
                                                                  m_settings.resampleQuality);
    m_sinkBuffers->Create(MAX_WATER_LEVEL*1000, true, false);
  }

  ConfigureLowLatency();

  // reset gui sounds
  if (!CompareFormat(oldInternalFormat, m_internalFormat))
  {
    CServiceBroker::GetDataCacheCore().ResetAudioCache();
    if (m_settings.guisoundmode == AE_SOUND_ALWAYS ||
       (m_settings.guisoundmode == AE_SOUND_IDLE && m_streams.empty()) ||
       m_aeGUISoundForce)
    {
      std::vector<CActiveAESound*>::iterator it;
      for (it = m_sounds.begin(); it != m_sounds.end(); ++it)
      {
        (*it)->SetConverted(false);
      }
    }
    // Hades: ... and those of what plays, which are also mixed while a stream runs
    for (CActiveAESound* sound : m_sounds)
    {
      if (sound->IsContent())
        sound->SetConverted(false);
    }
    m_sounds_playing.clear();
  }

  ClearDiscardedBuffers();
  m_extDrain = false;

  // (Hades: every caller of Configure() goes to AE_TOP_ERROR on m_extError)
  ResamplerFailed();
  ConfigureEqualizer();
}

// Hades: the output is opened again, and what was measured with the one before says nothing of this
// one: what that one held of the sound is gone, the picture went on while it was closed, and this
// one has a delay of its own. A stream that was in sync stayed so until its next average, of
// readings from both, a second later: the sound was heard out of place until then, and was put back
// with a cut, or not at all under the threshold. One whose start was being measured took the
// readings from before for its error at once, as the time to average them had passed. The sync
// starts again. Where the stream was in sync the picture has shown what its sound went with, and it
// does not go back for it: PCM is placed by its time too, as after a pause that found it run dry.
void CActiveAE::SyncWithNewOutput(CActiveAEStream* stream)
{
  if (!stream->m_pClock || stream->m_syncState == CAESyncInfo::AESyncState::SYNC_OFF ||
      stream->m_syncState == CAESyncInfo::AESyncState::SYNC_START)
    return;
  stream->m_placeResume |= stream->m_syncState == CAESyncInfo::AESyncState::SYNC_INSYNC;
  stream->m_syncState = CAESyncInfo::AESyncState::SYNC_START;
  stream->m_syncError.Flush();
  stream->m_rawAdjusting = false;
  stream->m_rawResumeCheck = false;
  CLog::Log(LOGINFO, "ActiveAE - the output was opened again: the sync of its {} stream starts anew",
            m_mode == MODE_RAW ? "passthrough" : "PCM");
}

// Hades: the filters that the user chose, made for the rate and the speakers of the output that has
// just been set up, before it plays anything. None for passthrough nor for sound that is encoded.
void CActiveAE::ConfigureEqualizer()
{
  std::optional<AE::PEQ::Output> output;
  if (m_mode == MODE_PCM && !m_extError)
  {
    const auto& layout = m_internalFormat.m_channelLayout;
    output.emplace(AE::PEQ::Output{m_internalFormat.m_sampleRate, {}});
    for (unsigned int i = 0; i < layout.Count(); ++i)
      output->speakers.push_back(layout[i]);
  }
  m_chain.Open(std::move(output), EqualizerPlace());
  m_stats.SetChainDelay(ChainDelay());
  SayEqualizer();
}

AE::PEQ::Place CActiveAE::EqualizerPlace() const
{
  if (m_mode != MODE_PCM || m_openedDevice.empty())
    return PlaceOfOutput(KeyOfOutput(m_settings.device));
  return PlaceOfOutput(m_openedDriver + ':' + m_openedDevice);
}

std::string CActiveAE::KeyOfOutput(const std::string& device) const
{
  AESinkDevice dev = CAESinkFactory::ParseDevice(device);
  // (a value that names no driver, Kodi's "Default", as PublishSoundOutputs())
  if (dev.driver.empty() || dev.name.empty())
    dev = CAESinkFactory::ParseDevice(m_sink.FallbackOutput(false));
  if (dev.driver.empty() || dev.name.empty())
    return {};
  return dev.driver + ':' + dev.name;
}

AE::PEQ::Place CActiveAE::PlaceOfOutput(const std::string& key) const
{
  if (key.empty())
    return {};

  // Its display, or the last one that it had: one in standby can say nothing of itself
  std::string title;
  KODI::UTILS::DisplayIdentity display;
  if (const auto seen = m_soundSeen.find(key); seen != m_soundSeen.end())
    display = seen->second.identity;
  for (const auto& [listed, info] : m_sink.ListedOutputs())
  {
    if (listed != key)
      continue;
    title = info.GetFriendlyName();
    if (info.m_display == CAEDeviceInfo::Display::PRESENT && info.m_displayIdentity.Known())
      display = info.m_displayIdentity;
  }
  const auto played = m_played.find(key);
  const auto [name, playedTitle] = played != m_played.end() ? played->second : AEPlayedOutput{};
  return AE::PEQ::PlaceOf(key, title, display, name, playedTitle);
}

// (by its key, as its file: the name of some headphones can be that of a person)
void CActiveAE::SayEqualizer()
{
  const std::string whose = m_chain.Equalizer().Get().Whose();
  if (whose == m_equalizerTold)
    return;
  m_equalizerTold = whose;
  if (whose.empty())
    CLog::Log(LOGINFO, "ActiveAE - this output plays the general equalizer");
  else
    CLog::Log(LOGINFO, "ActiveAE - this output has its own equalizer ({})", whose);
}

bool CActiveAE::ResamplerFailed()
{
  // Hades: a resampler that did not open passes nothing on. Its stream would have waited for good,
  // in silence, or the engine would have ended on a SIGSEGV in libswresample (reported by
  // dangerouslaser). As after a sink that did not open, the engine goes to AE_TOP_ERROR,
  // opens its output again after its retry interval and makes every resampler anew. The player
  // sees no sink meanwhile: it plays the video, drops the sound of the stream as its time comes,
  // and if that lasts it closes the stream and says so (CVideoPlayerAudio::OutputPacket());
  // without the stream (FREESTREAM) the engine tries again at once.
  bool failed = m_sinkBuffers && m_sinkBuffers->ResamplerFailed();
  for (const CActiveAEStream* stream : m_streams)
    failed = failed ||
             (stream->m_processingBuffers && stream->m_processingBuffers->ResamplerFailed());
  if (!failed)
    return false;

  if (!m_extError)
    CLog::Log(LOGERROR, "CActiveAE - a resampler did not open: the output is opened again, and "
                        "every resampler is made anew");
  m_sinkInitFailed = true;
  m_extError = true;
  return true;
}

CActiveAEStream* CActiveAE::CreateStream(MsgStreamNew *streamMsg)
{
  // we only can handle a single pass through stream
  bool hasRawStream = false;
  bool hasStream = false;
  std::list<CActiveAEStream*>::iterator it;
  for(it = m_streams.begin(); it != m_streams.end(); ++it)
  {
    if ((*it)->IsDrained())
      continue;
    if ((*it)->m_format.m_dataFormat == AE_FMT_RAW)
      hasRawStream = true;
    hasStream = true;
  }
  if (hasRawStream || (hasStream && (streamMsg->format.m_dataFormat == AE_FMT_RAW)))
  {
    return NULL;
  }

  // create the stream
  CActiveAEStream *stream;
  stream = new CActiveAEStream(&streamMsg->format, m_streamIdGen++, this);
  stream->m_streamPort =
      std::make_unique<CActiveAEDataProtocol>("stream", &stream->m_inMsgEvent, &m_outMsgEvent);

  // create buffer pool
  stream->m_inputBuffers = NULL; // create in Configure when we know the sink format
  stream->m_fadingSamples = 0;
  stream->m_started = false;
  stream->m_resampleMode = 0;
  stream->m_syncState = CAESyncInfo::AESyncState::SYNC_OFF;

  if (streamMsg->options & AESTREAM_PAUSED)
  {
    stream->m_paused = true;
    stream->m_streamIsBuffering = true;
  }

  if (streamMsg->options & AESTREAM_FORCE_RESAMPLE)
    stream->m_forceResampler = true;

  if (streamMsg->clock)
    stream->m_pClock = std::make_unique<CActiveAEStreamClock>(streamMsg->clock);

  // Hades: what the user changed while nothing played is in the delay that the stream tells at once
  UpdateChain();
  m_streams.push_back(stream);
  m_stats.AddStream(stream->m_id);

  return stream;
}

void CActiveAE::DiscardStream(CActiveAEStream *stream)
{
  std::list<CActiveAEStream*>::iterator it;
  for (it=m_streams.begin(); it!=m_streams.end(); )
  {
    if (stream == (*it))
    {
      DropRawHold(*it, "the stream was closed"); // (Hades)
      while (!(*it)->m_processingSamples.empty())
      {
        (*it)->m_processingSamples.front()->Return();
        (*it)->m_processingSamples.pop_front();
      }
      if ((*it)->m_inputBuffers)
        m_discardBufferPools.push_back(std::move((*it)->m_inputBuffers));
      if ((*it)->m_processingBuffers)
      {
        (*it)->m_processingBuffers->Flush();
        m_discardBufferPools.push_back((*it)->m_processingBuffers->GetResampleBuffers());
        m_discardBufferPools.push_back((*it)->m_processingBuffers->GetAtempoBuffers());
      }
      // Hades: a stream still draining must not resume this one once it is gone
      for (CActiveAEStream* other : m_streams)
      {
        std::unique_lock lock(other->m_streamLock);
        if (other->m_streamSlave == stream)
          other->m_streamSlave = nullptr;
      }
      // Hades: what a stream left in the chain goes on to be heard, but not after a pause
      if ((*it)->m_paused && (*it)->m_started && m_streams.size() == 1)
      {
        RestartChain();
      }
      CLog::Log(LOGDEBUG, "CActiveAE::DiscardStream - audio stream deleted");
      m_stats.RemoveStream((*it)->m_id);
      delete (*it);
      it = m_streams.erase(it);
    }
    else
      ++it;
  }

  ClearDiscardedBuffers();
}

void CActiveAE::TakeStreamSample(const MsgStreamSample& msg)
{
  CSampleBuffer* samples = nullptr;
  if (!msg.stream->m_processingSamples.empty())
  {
    samples = msg.stream->m_processingSamples.front();
    msg.stream->m_processingSamples.pop_front();
  }
  if (samples != msg.buffer)
    CLog::Log(LOGERROR, "CActiveAE - inconsistency in stream sample message");
  if (msg.buffer->pkt->nb_samples == 0 || !msg.stream->m_processingBuffers)
    msg.buffer->Return();
  else
    msg.stream->m_processingBuffers->m_inputSamples.push_back(msg.buffer);
}

void CActiveAE::PauseWithOutput(CActiveAEStream* stream)
{
  if (!stream->m_paused && m_streams.size() == 1)
  {
    // (Hades: a passthrough stream keeps what the sink had not played, PassthroughPause.h, and a
    // PCM stream of the video player, also what the device had not, PcmPause.h; one of the music
    // player, which faded itself out, plays out what was mixed of it, its fade-out, and keeps what
    // it has)
    if (!HoldRawStream(stream) && !HoldPcmStream(stream) && !PlaysOutPcmStream(stream))
    {
      // A RAW AudioTrack would otherwise play its queued audio on resume, ahead of the sync
      // correction. Discarding it makes resume start on an empty sink, as after a seek. As
      // that lengthens the gap on resume, only where the queued audio disturbs it.
      const CAEStreamInfo::DataType type{m_sinkFormat.m_streamInfo.m_type};
      const bool discard = m_mode == MODE_TRANSCODE ||
                           (m_mode == MODE_RAW && (type == CAEStreamInfo::STREAM_TYPE_TRUEHD ||
                                                   type == CAEStreamInfo::STREAM_TYPE_DTSHD_MA ||
                                                   type == CAEStreamInfo::STREAM_TYPE_DTSHD));
      FlushEngine(discard);
    }
    // Hades: paused, not stopped: the sink keeps the output open for as long as the pause lasts
    // (CActiveAESink::SetSilenceTimer())
    m_sink.m_controlPort.SendOutMessage(CSinkControlProtocol::STREAMPAUSED);
    // Hades: a passthrough stream paused right after its flush is a seek (the player flushes the
    // stream and pauses it until it is fed at its new place, CVideoPlayerAudio, GENERAL_FLUSH): it
    // waits for its new place, and the silence that keeps the device alive meanwhile goes out as
    // pause bursts, not zeros (PLACEWAIT). Its first packet is placed at once (PlacesStart()), with
    // no pause of the sync before it: after zeros, a receiver takes the zeros for the end of the
    // stream, and lets go of it right before that packet.
    if (m_mode == MODE_RAW && stream->m_syncState == CAESyncInfo::AESyncState::SYNC_START)
      m_sink.m_controlPort.SendOutMessage(CSinkControlProtocol::PLACEWAIT);
  }
  stream->m_fadeToPause = false;
  stream->m_paused = true;
}

void CActiveAE::ResumeWithOutput(CActiveAEStream* stream)
{
  ResumeWithoutOutput(stream);
  bool streaming = true;
  m_sink.m_controlPort.SendOutMessage(CSinkControlProtocol::STREAMING, &streaming, sizeof(bool));
}

void CActiveAE::PauseWithoutOutput(CActiveAEStream* stream)
{
  // (nothing of it is in the sink. One held at an earlier pause stays held.)
  stream->m_fadeToPause = false;
  stream->m_paused = true;
}

void CActiveAE::ResumeWithoutOutput(CActiveAEStream* stream)
{
  // (Hades: one held at its pause goes on where it was)
  if (stream->m_paused && !ResumeRawStream(stream))
    stream->m_syncState = CAESyncInfo::AESyncState::SYNC_START;
  // (Hades: it has not run dry (ChainStarves()): it has to have the time to give more)
  if (stream->m_paused && stream->m_started)
    m_chainFed = std::chrono::steady_clock::now();
  stream->m_paused = false;
}

void CActiveAE::ApplyKeptPauses()
{
  const bool output = m_state != AE_TOP_ERROR;
  for (CActiveAEStream* stream : m_streams)
  {
    if (!stream->m_pauseKept)
      continue;
    const bool pause = *stream->m_pauseKept;
    stream->m_pauseKept.reset();
    if (pause)
      output ? PauseWithOutput(stream) : PauseWithoutOutput(stream);
    else
      output ? ResumeWithOutput(stream) : ResumeWithoutOutput(stream);
  }
}

void CActiveAE::FlushRequested(Message* msg)
{
  const MsgStreamFlush flush = *reinterpret_cast<MsgStreamFlush*>(msg->data);
  if (!flush.stream->m_flushRequest.Begin(flush.request))
  {
    // (the caller took it back)
    msg->Reply(CActiveAEControlProtocol::ERR);
    return;
  }

  // A flush leaves the stream playing. One that is asked again is older than the last pause.
  const bool paused = flush.stream->m_paused;
  SFlushStream(flush.stream);
  if (flush.again)
    flush.stream->m_paused = paused;
  else
    flush.stream->m_pauseKept.reset();
  flush.stream->m_flushRequest.Finish();
  msg->Reply(CActiveAEControlProtocol::ACC);
}

void CActiveAE::SFlushStream(CActiveAEStream *stream)
{
  DropRawHold(stream, "the stream was flushed (a seek, or another track)"); // (Hades)
  stream->m_placeResume = false; // (Hades)
  while (!stream->m_processingSamples.empty())
  {
    stream->m_processingSamples.front()->Return();
    stream->m_processingSamples.pop_front();
  }
  // (Hades: a stream that was made while the sink could not be opened has none)
  if (stream->m_processingBuffers)
    stream->m_processingBuffers->Flush();
  stream->m_streamPort->Purge();
  stream->m_bufferedTime = 0.0;
  stream->m_fadeToPause = false;
  stream->m_chainFade = {}; // (Hades: nothing of it is left in the chain)
  stream->m_paused = false;
  stream->m_syncState = CAESyncInfo::AESyncState::SYNC_START;
  stream->m_syncError.Flush();
  stream->ResetFreeBuffers();

  // Reset Logic State Variables to revive Servo
  stream->m_lastPts = 0.0;
  stream->m_lastPtsJump = 0.0;
  stream->m_errorInterval = std::chrono::milliseconds(1000);

  // Synchronously reset servo state to prevent stale cache interaction.
  // This MUST be done before m_stats.UpdateStream(stream) is called.
  stream->m_resampleIntegral = 0.0;
  if (stream->m_processingBuffers)
  {
    stream->m_processingBuffers->SetRR(1.0, m_settings.atempoThreshold);
  }

  // flush the engine if we only have a single stream
  if (m_streams.size() == 1)
  {
    FlushEngine(true);
  }

  m_stats.UpdateStream(stream);
}

void CActiveAE::FlushEngine(bool discardOutput)
{
  RestartChain();
  if (m_sinkBuffers)
    m_sinkBuffers->Flush();
  if (m_vizBuffers)
    m_vizBuffers->Flush();

  // The AC3/EAC3 encoder keeps internal state (MDCT overlap, partially filled input frame).
  // If it survives a flush, the first encoded frame after seek/pause mixes stale data from the
  // old position with the new audio, which results in an audible pop. Start from a clean encoder.
  if (m_mode == MODE_TRANSCODE && m_encoder)
  {
    AEAudioFormat encFormat = m_encoderFormat;
    delete m_encoder;
    m_encoder = new CAEEncoderFFmpeg();
    if (m_encoder->Initialize(encFormat, true))
    {
      m_encoderFormat = encFormat;
    }
    else
    {
      CLog::Log(LOGERROR, "ActiveAE::{} - failed to re-initialize encoder on flush", __FUNCTION__);
      delete m_encoder;
      m_encoder = nullptr;
      m_extError = true;
    }
  }

  // send message to sink
  Message *reply;
  bool flushed{false}; // (Hades)
  // Hades: decoded sound that is thrown away does not wait for room in the device first (a period,
  // 50 ms, of the place that a seek leaves)
  if (discardOutput && m_mode == MODE_PCM)
    m_sink.WantHold();
  if (m_sink.m_controlPort.SendOutMessageSync(CSinkControlProtocol::FLUSH, &reply, 2s,
                                              &discardOutput, sizeof(discardOutput)))
  {
    bool success = reply->signal == CSinkControlProtocol::ACC;
    if (!success)
    {
      CLog::Log(LOGERROR, "ActiveAE::{} - returned error on flush", __FUNCTION__);
      m_extError = true;
    }
    flushed = success;
    reply->Release();
  }
  else
  {
    CLog::Log(LOGERROR, "ActiveAE::{} - failed to flush", __FUNCTION__);
    m_extError = true;
  }
  // (Hades: the sink told the flush of the device first, CEngineStats::SinkFlushed())
  m_stats.Reset(m_sinkFormat.m_sampleRate, m_mode == MODE_PCM, flushed);
}

bool CActiveAE::SinkHold(SinkHeldRaw& held, std::deque<CSampleBuffer*>& unwritten)
{
  Message* reply;
  bool ok = false;
  if (m_sink.m_controlPort.SendOutMessageSync(CSinkControlProtocol::HOLD, &reply, 2s))
  {
    ok = reply->signal == CSinkControlProtocol::ACC && reply->data;
    if (ok)
      memcpy(&held, reply->data, sizeof(held));
    reply->Release();
  }
  else
  {
    CLog::Log(LOGERROR, "ActiveAE::{} - failed to hold", __FUNCTION__);
    m_extError = true;
  }

  // What the sink gave back before it answered is all in the queue: what it wrote, and then, in
  // order, what it had not. A packet given back after an answer that did not come is returned to
  // its pool by the state machine, as a flush has it.
  Message* msg;
  while (m_sink.m_dataPort.ReceiveInMessage(&msg))
  {
    if (msg->signal == CSinkDataProtocol::OPENFAILED)
    {
      m_sinkInitFailed = true;
      m_extError = true;
    }
    CSampleBuffer* buffer = msg->data ? *reinterpret_cast<CSampleBuffer**>(msg->data) : nullptr;
    if (buffer && ok && msg->signal == CSinkDataProtocol::RETURNUNWRITTEN)
      unwritten.push_back(buffer);
    else if (buffer)
      buffer->Return();
    msg->Release();
  }
  return ok;
}

bool CActiveAE::HoldRawStream(CActiveAEStream* stream)
{
  if (m_mode != MODE_RAW)
    return false;

  const char* refused = nullptr;
  const auto state = stream->m_syncState;
  if (!m_stats.SinkNeedsIecPack())
    refused = "the output takes it without IEC 61937 packing";
  else if (m_state != AE_TOP_CONFIGURED_PLAY && m_state != AE_TOP_CONFIGURED_IDLE)
    refused = "the output is not open";
  else if (!stream->m_started || stream->m_drain || !stream->m_processingBuffers ||
           !stream->m_inputBuffers || !stream->m_pClock)
    refused = "the stream is not playing";
  else if (state != CAESyncInfo::AESyncState::SYNC_INSYNC &&
           state != CAESyncInfo::AESyncState::SYNC_ADJUST &&
           state != CAESyncInfo::AESyncState::SYNC_MUTE)
    refused = "its sync is not measured yet";
  else if (static_cast<unsigned int>(stream->m_format.m_streamInfo.GetDuration()) == 0)
    refused = "its frames have no length";
  else if (!stream->ClockFrozenFor(std::chrono::steady_clock::now(), stream->m_pClock->GetClock()))
    refused = "the engine has no recent reading of the video clock";
  const std::string type = CAEUtil::StreamTypeToStr(stream->m_format.m_streamInfo.m_type);
  if (refused)
  {
    CLog::Log(LOGINFO,
              "ActiveAE - the passthrough stream ({}) is paused as before, what the output had not "
              "played let go: {}",
              type, refused);
    return false;
  }

  // the averages of the sync, as they are at the pause
  const auto averageLeft = stream->m_syncError.GetTimeLeft();
  unsigned int before;
  const double lastError = stream->m_syncError.GetLastError(before);
  double soFar;
  const bool measured =
      state == CAESyncInfo::AESyncState::SYNC_MUTE && stream->m_syncError.GetSoFar(soFar);

  // what the sink had not written, then what the engine had for it after that, in this order
  SinkHeldRaw held;
  std::deque<CSampleBuffer*> unwritten;
  const bool sinkHeld = SinkHold(held, unwritten);
  if (m_sinkBuffers)
  {
    for (auto* buffers : {&m_sinkBuffers->m_outputSamples, &m_sinkBuffers->m_inputSamples})
    {
      unwritten.insert(unwritten.end(), buffers->begin(), buffers->end());
      buffers->clear();
    }
    m_sinkBuffers->Flush();
  }
  m_stats.Reset(m_sinkFormat.m_sampleRate, m_mode == MODE_PCM);

  const auto releaseAll = [&unwritten]()
  {
    for (CSampleBuffer* buffer : unwritten)
      buffer->Return();
    unwritten.clear();
  };
  if (!sinkHeld)
  {
    releaseAll();
    CLog::Log(LOGWARNING,
              "ActiveAE - the passthrough stream ({}) is paused as before: the output did not give "
              "back what it had not played",
              type);
    return true;
  }

  // copies of the packets and pauses, in their order; the packets go back to the pool of the stream
  // (or to the pool of the copies of a pause before, still going out) as a flush has them, so that
  // the player feeds it as before
  const auto ofStream = [stream](const CSampleBuffer* buffer)
  {
    if (buffer->pool == stream->m_inputBuffers.get())
      return true;
    return std::any_of(stream->m_rawCopyPools.begin(), stream->m_rawCopyPools.end(),
                       [buffer](const auto& pool) { return buffer->pool == pool.get(); });
  };
  std::deque<CSampleBuffer*> kept;
  bool unknown = false;
  for (CSampleBuffer* buffer : unwritten)
  {
    const PTPAUSE::Kept what = PTPAUSE::Classify(
        ofStream(buffer), m_silenceBuffers && buffer->pool == m_silenceBuffers.get(),
        buffer->pkt->nb_samples, buffer->pkt->pause_burst_ms);
    if (what == PTPAUSE::Kept::UNKNOWN ||
        buffer->pkt->nb_samples > static_cast<int>(stream->m_inputBuffers->m_format.m_frames))
      unknown = true;
    else if (what != PTPAUSE::Kept::NOTHING)
      kept.push_back(buffer);
  }
  if (unknown)
  {
    releaseAll();
    CLog::Log(LOGWARNING,
              "ActiveAE - the passthrough stream ({}) is paused as before: the output gave back a "
              "packet that is not of the stream",
              type);
    return true;
  }

  if (held.ranDry && std::none_of(kept.begin(), kept.end(), [](const CSampleBuffer* buffer)
                                  { return buffer->pkt->nb_samples > 0; }))
  {
    releaseAll();
    HoldDryStream(stream, false);
    return true;
  }

  CActiveAEStream::RawHold hold;
  const unsigned int frameMs =
      static_cast<unsigned int>(stream->m_format.m_streamInfo.GetDuration());
  CActiveAEBufferPool* pool = nullptr;
  if (!kept.empty())
  {
    auto copies = std::make_unique<CActiveAEBufferPool>(stream->m_inputBuffers->m_format);
    copies->Create(static_cast<unsigned int>(kept.size()) * frameMs);
    pool = copies.get();
    stream->m_rawCopyPools.push_back(std::move(copies));
  }
  double soundMs = 0;
  double pauseMs = 0;
  unsigned int sounds = 0;
  for (CSampleBuffer* buffer : kept)
  {
    CSampleBuffer* copy = pool->GetFreeBuffer();
    copy->pkt->nb_samples = buffer->pkt->nb_samples;
    copy->pkt->pause_burst_ms = buffer->pkt->pause_burst_ms;
    if (buffer->pkt->nb_samples > 0)
      memcpy(copy->pkt->data[0], buffer->pkt->data[0], buffer->pkt->nb_samples);
    // (a pause of the engine has no time of its own: it is not measured)
    copy->timestamp = ofStream(buffer) ? buffer->timestamp : std::nullopt;
    copy->pkt_start_offset = buffer->pkt_start_offset;
    copy->centerMixLevel = buffer->centerMixLevel;
    copy->surroundMixLevel = buffer->surroundMixLevel;
    hold.packets.push_back(copy);
    if (buffer->pkt->nb_samples > 0)
    {
      soundMs += stream->m_format.m_streamInfo.GetDuration();
      sounds++;
    }
    else
      pauseMs += buffer->pkt->pause_burst_ms;
  }
  releaseAll();
  // (the pools of copies that all came back are let go)
  std::erase_if(stream->m_rawCopyPools, [](const auto& copies)
                { return copies->m_allSamples.size() == copies->m_freeSamples.size(); });

  // what the device played after the picture stopped: while the pause reached the engine, and all
  // that it held when the sink answered (it plays out)
  const auto now = std::chrono::steady_clock::now();
  const double clockMs = stream->m_pClock->GetClock();
  const double frozenMs = stream->ClockFrozenFor(now, clockMs).value_or(0.0);
  const double deviceMs = held.device.GetDelay() * 1000;
  hold.clockMs = clockMs;
  hold.heardMs = held.gapPending ? stream->StillAheadMs(clockMs) : frozenMs + deviceMs;
  hold.syncState = state;
  hold.averageLeft = averageLeft;
  if (measured)
    hold.averageSoFar = soFar;
  hold.at = now;
  stream->m_rawHold = std::move(hold);
  stream->m_rawResumeCheck = false;
  stream->m_rawLandedAt.reset();

  const double scale{IsTrueHDPassthrough() ? TRUEHD_SYNC_ERROR_SCALE : 1.0};
  CLog::Log(LOGINFO,
            "ActiveAE - the passthrough stream ({}) is paused: {} packets ({:.0f} ms of sound) and "
            "{:.0f} ms of pauses that the output had not played are kept for the resume; {}; its "
            "sync was {} ({:+.0f} ms)",
            type, sounds, soundMs, pauseMs,
            held.gapPending
                ? StringUtils::Format("none of it had gone out since the last resume, {:.0f} ms "
                                      "ahead of the picture still",
                                      stream->m_rawHold->heardMs)
                : StringUtils::Format("{:.0f} ms play with the picture stopped ({:.0f} in the "
                                      "device, {:.0f} before the pause reached the engine)",
                                      frozenMs + deviceMs, deviceMs, frozenMs),
            state == CAESyncInfo::AESyncState::SYNC_INSYNC   ? "in sync"
            : state == CAESyncInfo::AESyncState::SYNC_ADJUST ? "being corrected"
                                                             : "being measured",
            lastError / scale);
  return true;
}

// Hades: the player ran out of data and pauses to fill its cache (CVideoPlayer, CACHESTATE_FULL), or
// the user paused right then. Nothing is left of the stream to keep, and the device holds the
// silence that the sink has written since. Taken for sound that plays with the picture stopped, as
// at any other pause, that silence put the next sound after itself: 200 to 300 ms late at each of
// these resumes, put back about half a second later with that much of the sound cut out, or by the
// clock of the player, which moved the picture. The next sound is placed by its own time instead, as
// it comes, and the sink keeps its silence low meanwhile (PassthroughPause.h, LowSilenceWaitMs()).
void CActiveAE::HoldDryStream(CActiveAEStream* stream, bool pcm)
{
  CActiveAEStream::RawHold hold;
  hold.pcm = pcm;
  hold.ranDry = true;
  hold.at = std::chrono::steady_clock::now();
  stream->m_rawHold = std::move(hold);
  stream->m_rawResumeCheck = false;
  stream->m_rawLandedAt.reset();
  CLog::Log(LOGINFO,
            "ActiveAE - the {} stream is paused with none of its sound left to keep (the player had "
            "run out of data): its next sound is placed as it comes",
            pcm ? "PCM" : "passthrough");
}

void CActiveAE::ResumeDryStream(CActiveAEStream* stream)
{
  const auto paused = std::chrono::duration_cast<std::chrono::milliseconds>(
      std::chrono::steady_clock::now() - stream->m_rawHold->at);
  CLog::Log(LOGINFO,
            "ActiveAE - the {} stream resumes after {} ms from a pause that came once it had run "
            "out of data",
            stream->m_rawHold->pcm ? "PCM" : "passthrough", paused.count());
  stream->m_rawHold.reset();
  stream->m_placeResume = true;
}

// Hades: the player was about to run dry at the pause. What was left plays out at the resume before
// it can give more, and the silence that the sink puts after it makes the next sound late: that one
// is placed as it comes too, which does nothing to it when it comes in time.
void CActiveAE::PlaceAfterThinResume(CActiveAEStream* stream, double leftMs)
{
  constexpr double THIN_RESUME_MS = 100.0;
  if (leftMs >= THIN_RESUME_MS || stream->m_syncState != CAESyncInfo::AESyncState::SYNC_INSYNC ||
      !stream->m_processingBuffers->m_inputSamples.empty() ||
      !stream->m_processingBuffers->m_outputSamples.empty())
    return;
  stream->m_placeResume = true;
  if (PlacesStart(stream))
    stream->m_syncState = CAESyncInfo::AESyncState::SYNC_START;
  else
    stream->m_placeResume = false;
}

bool CActiveAE::ResumeRawStream(CActiveAEStream* stream)
{
  if (!stream->m_rawHold)
    return false;
  if (stream->m_rawHold->ranDry)
  {
    ResumeDryStream(stream);
    return false;
  }
  if (stream->m_rawHold->pcm) // (Hades: PcmPause.h)
    return ResumePcmStream(stream);

  CActiveAEStream::RawHold hold = std::move(*stream->m_rawHold);
  stream->m_rawHold.reset();
  const std::string type = CAEUtil::StreamTypeToStr(stream->m_format.m_streamInfo.m_type);
  const auto now = std::chrono::steady_clock::now();
  const auto paused = std::chrono::duration_cast<std::chrono::milliseconds>(now - hold.at);

  const size_t packets = hold.packets.size();
  const auto letGoFreePools = [stream]()
  {
    // (the pools of the copies that all came back are let go)
    std::erase_if(stream->m_rawCopyPools, [](const auto& copies)
                  { return copies->m_allSamples.size() == copies->m_freeSamples.size(); });
  };

  const char* again = nullptr;
  if (m_mode != MODE_RAW || !m_stats.SinkNeedsIecPack() || !m_sinkBuffers)
    again = "the output is no longer passthrough";
  else if (m_streams.size() != 1)
    again = "another stream plays";
  else if (m_state != AE_TOP_CONFIGURED_PLAY && m_state != AE_TOP_CONFIGURED_IDLE)
    again = "the output is not open";
  else if (!stream->m_processingBuffers || !stream->m_pClock)
    again = "the stream is not playing";
  if (again)
  {
    // the sound kept is what comes next: it goes first, and the sync starts again as at a start,
    // which measures where it is (the pauses kept are let go)
    if (m_mode == MODE_RAW && stream->m_processingBuffers)
    {
      auto& out = stream->m_processingBuffers->m_outputSamples;
      auto at = out.begin();
      for (CSampleBuffer* buffer : hold.packets)
      {
        if (buffer->pkt->nb_samples > 0)
          at = std::next(out.insert(at, buffer));
        else
          buffer->Return();
      }
    }
    else
    {
      for (CSampleBuffer* buffer : hold.packets)
        buffer->Return();
    }
    letGoFreePools();
    CLog::Log(LOGINFO,
              "ActiveAE - the passthrough stream ({}) resumes after {} ms with the sound kept at "
              "the pause, and its sync starts again as at a start: {}",
              type, paused.count(), again);
    return false;
  }

  // The picture moved this much before the engine heard of the resume: the sound that the device
  // played after it stopped is what it is ahead now. The sink puts a pause of what is left of it,
  // less what the device holds then, before the first packet it writes (PTPAUSE::GapMs()). What it
  // moved is film, and the gap is time: a film at 1.5 times its speed moves 1.5 ms each ms.
  const double clockMs = stream->m_pClock->GetClock();
  const double movedMs = (clockMs - hold.clockMs) / stream->GetForwardClockSpeed();
  SinkResumeGap gap;
  gap.aheadMs = hold.heardMs - movedMs;
  gap.at = now;
  // What the output holds plays before the sound does. Where the picture is past the sound by then,
  // by as much as its first average would be put back for, that much of the sound is left out.
  AEDelayStatus sinkDelay;
  m_stats.GetDelay(sinkDelay);
  const double soonestMs = sinkDelay.GetDelay() * 1000;
  double behindMs = 0;
  if (gap.aheadMs - soonestMs <= -AE::SYNC::RAW_RESUME_CHECK_MS)
  {
    const double left =
        LeaveOutPassed(hold.packets, gap.aheadMs - soonestMs,
                       stream->m_format.m_streamInfo.GetDuration(), false);
    gap.aheadMs = soonestMs + std::max(0.0, left);
    behindMs = std::max(0.0, -left);
  }
  const size_t leftOut = packets - hold.packets.size();
  const double scale{IsTrueHDPassthrough() ? TRUEHD_SYNC_ERROR_SCALE : 1.0};
  stream->m_resumePlaceMs = clockMs + gap.aheadMs * stream->GetForwardClockSpeed();
  m_sink.m_controlPort.SendOutMessage(CSinkControlProtocol::RESUMEGAP, &gap, sizeof(gap));
  // Nothing of the stream plays before that: the engine counts the sink to hold at least that much
  // until it says what it holds, or the measurements of the packets it sends now (all of them at
  // once for TrueHD) would take a device that the pause let empty for the time to the sound.
  if (sinkDelay.GetDelay() * 1000 < gap.aheadMs)
  {
    sinkDelay.SetDelay(gap.aheadMs / 1000);
    m_stats.UpdateSinkDelay(sinkDelay, 0);
  }

  // What the sink had not written goes back to it as it was, in its order: the sync decided it
  // before the pause, and decides from the packet after it, as it would have.
  double leftMs = gap.aheadMs; // (until the last of it has played)
  for (CSampleBuffer* buffer : hold.packets)
  {
    m_stats.AddSamples(1, m_streams,
                       ShortBy(*buffer->pkt, stream->m_format.m_streamInfo.GetDuration()));
    m_sinkBuffers->m_inputSamples.push_back(buffer);
    leftMs += buffer->pkt->nb_samples > 0 ? stream->m_format.m_streamInfo.GetDuration()
                                          : buffer->pkt->pause_burst_ms;
  }
  hold.packets.clear();
  letGoFreePools();

  // the sync goes on as it was, on averages taken from now (the readings made while the picture
  // stood still and the engine did not know it yet are left out)
  stream->m_syncState = hold.syncState;
  switch (hold.syncState)
  {
    case CAESyncInfo::AESyncState::SYNC_INSYNC:
      // what the player was told stays told; its first average is held to the band of a correction
      stream->m_syncError.Flush(stream->GetErrorInterval());
      stream->m_startHandedOver = false;
      stream->m_rawResumeCheck = true;
      // (none of the sound kept is left and the picture is further on still: that average is known,
      // and the sync leaves the rest out of what the stream has queued)
      if (behindMs > 0)
      {
        stream->m_syncError.Flush(0ms);
        stream->m_syncError.Add(-behindMs * scale);
      }
      break;
    case CAESyncInfo::AESyncState::SYNC_ADJUST:
      // the error left to correct stays (m_lastError)
      stream->m_syncError.SetErrorInterval(100ms);
      stream->m_syncError.Correction(-behindMs * scale);
      stream->m_rawSilenceWaitSince.reset();
      stream->m_rawAdjustSince += paused;
      break;
    default:
      // measuring (SYNC_MUTE): the average it had is what it measured; it ends with the first
      // reading taken from now. Measured on for the rest of its time, it would turn into pauses the
      // packets that the player fed while paused, which went out only after the measurement without
      // the pause. With no reading yet, it measures for the rest of its time.
      if (hold.averageSoFar)
      {
        stream->m_syncError.Flush(0ms);
        stream->m_syncError.Add(*hold.averageSoFar - behindMs * scale);
      }
      else
        stream->m_syncError.SetErrorInterval(std::max<std::chrono::milliseconds>(
            hold.averageLeft,
            std::chrono::milliseconds(
                2 * static_cast<int>(stream->m_format.m_streamInfo.GetDuration()) + 1)));
      break;
  }
  PlaceAfterThinResume(stream, leftMs);
  stream->m_rawClockRead = PTPAUSE::ClockRead{now, clockMs};

  CLog::Log(LOGINFO,
            "ActiveAE - the passthrough stream ({}) resumes after {} ms where it stopped: the {} "
            "packets kept at the pause go first, after a pause of what the device played with the "
            "picture stopped ({:.0f} ms, the picture moved {:.0f} ms before the engine heard of "
            "the resume), and its sync goes on as it was{}",
            type, paused.count(), packets, hold.heardMs, movedMs,
            leftOut > 0 || behindMs > 0
                ? StringUtils::Format(": the picture is past {} of them, which are left out{}",
                                      leftOut,
                                      behindMs > 0 ? StringUtils::Format(
                                                         ", and {:.0f} ms more of the stream", behindMs)
                                                   : std::string())
                : std::string());
  return true;
}

void CActiveAE::DropRawHold(CActiveAEStream* stream, const char* why)
{
  stream->m_rawResumeCheck = false;
  stream->m_rawLandedAt.reset();
  // the pools of copies go with the stream's buffers: deleted once the last of them is back, as
  // those of a stream (ClearDiscardedBuffers())
  for (auto& copies : stream->m_rawCopyPools)
    m_discardBufferPools.push_back(std::move(copies));
  stream->m_rawCopyPools.clear();
  if (!stream->m_rawHold)
    return;

  const size_t packets = stream->m_rawHold->packets.size();
  const bool pcm = stream->m_rawHold->pcm;
  double pcmMs = 0;
  for (CSampleBuffer* buffer : stream->m_rawHold->packets)
  {
    if (pcm && buffer->pkt->config.sample_rate > 0)
      pcmMs += 1000.0 * buffer->pkt->nb_samples / buffer->pkt->config.sample_rate;
    buffer->Return();
  }
  stream->m_rawHold.reset();
  // the sink sends its silence as after a pause that keeps nothing
  m_sink.m_controlPort.SendOutMessage(CSinkControlProtocol::HOLDDROPPED);
  if (pcm)
    CLog::Log(LOGINFO,
              "ActiveAE - the {:.1f} ms of the PCM stream kept at its pause are let go: {}", pcmMs,
              why);
  else
    CLog::Log(LOGINFO,
              "ActiveAE - the {} packets of the passthrough stream ({}) kept at its pause are "
              "let go: {}",
              packets, CAEUtil::StreamTypeToStr(stream->m_format.m_streamInfo.m_type), why);
}

// Hades: a PCM stream of the video player paused with its sound kept (PcmPause.h)
bool CActiveAE::SinkHoldPcm(SinkHeldPcm& held,
                            std::vector<uint8_t>& frames,
                            std::deque<CSampleBuffer*>& unwritten)
{
  Message* reply;
  bool ok = false;
  // (the sink stops waiting for room in the device, and writes nothing more of the engine's)
  m_sink.WantHold();
  if (m_sink.m_controlPort.SendOutMessageSync(CSinkControlProtocol::HOLDPCM, &reply, 2s))
  {
    ok = reply->signal == CSinkControlProtocol::ACC && reply->data;
    if (ok)
    {
      memcpy(&held, reply->data, sizeof(held));
      const uint8_t* data = reply->data + sizeof(held);
      frames.assign(data, data + static_cast<size_t>(held.frames) * held.frameSize);
    }
    reply->Release();
  }
  else
  {
    CLog::Log(LOGERROR, "ActiveAE::{} - failed to hold", __FUNCTION__);
    m_extError = true;
  }

  // (as SinkHold(): what came back before the answer is in the queue, in order)
  Message* msg;
  while (m_sink.m_dataPort.ReceiveInMessage(&msg))
  {
    if (msg->signal == CSinkDataProtocol::OPENFAILED)
    {
      m_sinkInitFailed = true;
      m_extError = true;
    }
    CSampleBuffer* buffer = msg->data ? *reinterpret_cast<CSampleBuffer**>(msg->data) : nullptr;
    if (buffer && ok && msg->signal == CSinkDataProtocol::RETURNUNWRITTEN)
      unwritten.push_back(buffer);
    else if (buffer)
      buffer->Return();
    msg->Release();
  }
  return ok;
}

bool CActiveAE::PlaysOutPcmStream(const CActiveAEStream* stream) const
{
  const auto& behind = stream->m_chainFade;
  if (!PCMPAUSE::PlaysOutAtPause(m_mode == MODE_PCM, stream->m_pClock != nullptr,
                                 behind.on ? behind.left != 0 : stream->m_fadingSamples != 0,
                                 behind.on ? behind.volume : stream->m_volume))
    return false;
  CLog::Log(LOGINFO, "ActiveAE - the PCM stream faded itself out before its pause: what was mixed "
                     "of it plays out, and none of it is flushed");
  return true;
}

bool CActiveAE::HoldPcmStream(CActiveAEStream* stream)
{
  // (a stream without a clock is not the video player's: the music player fades its sound out
  // before it pauses and in when it resumes, and the fade that the engine mixed would come back)
  if (m_mode != MODE_PCM || !stream->m_pClock)
    return false;

  const auto state = stream->m_syncState;
  const auto now = std::chrono::steady_clock::now();
  const double clockMs = stream->m_pClock->GetClock();
  const std::optional<double> frozen = stream->ClockFrozenFor(now, clockMs);
  const char* refused = nullptr;
  if (m_state != AE_TOP_CONFIGURED_PLAY && m_state != AE_TOP_CONFIGURED_IDLE)
    refused = "the output is not open";
  else if (!stream->m_started || stream->m_drain || !stream->m_processingBuffers ||
           !stream->m_inputBuffers || stream->m_placingPcm)
    refused = "the stream is not playing";
  else if (state != CAESyncInfo::AESyncState::SYNC_INSYNC &&
           state != CAESyncInfo::AESyncState::SYNC_ADJUST &&
           state != CAESyncInfo::AESyncState::SYNC_MUTE)
    refused = "its sync is not measured yet";
  else if (!m_sinkBuffers || m_sinkFormat.m_sampleRate == 0 || m_sinkFormat.m_frameSize == 0 ||
           m_sinkFormat.m_frames * 1000 < m_sinkFormat.m_sampleRate)
    refused = "the output has no format to keep it in";
  else if (!frozen)
    refused = "the engine has no recent reading of the video clock";
  if (refused)
  {
    CLog::Log(LOGINFO,
              "ActiveAE - the PCM stream is paused as before, what the output had not played let "
              "go: {}",
              refused);
    return false;
  }

  // the averages of the sync, as they are at the pause
  const auto averageLeft = stream->m_syncError.GetTimeLeft();
  unsigned int before;
  const double lastError = stream->m_syncError.GetLastError(before);
  double soFar;
  const bool measured =
      state == CAESyncInfo::AESyncState::SYNC_MUTE && stream->m_syncError.GetSoFar(soFar);
  // when the clock of the picture stopped
  const auto stoppedAt = now - std::chrono::duration_cast<std::chrono::steady_clock::duration>(
                                   std::chrono::duration<double, std::milli>(*frozen));

  // what the device gave back and the sink had not written, then what the engine had for it after
  // that, in this order and in the format of the sink
  SinkHeldPcm held;
  std::vector<uint8_t> frames;
  std::deque<CSampleBuffer*> unwritten;
  const bool sinkHeld = SinkHoldPcm(held, frames, unwritten);
  const unsigned int frameSize = m_sinkFormat.m_frameSize;
  bool unknown = sinkHeld && held.frameSize != frameSize;
  const auto keep = [&](CSampleBuffer* buffer)
  {
    const CSoundPacket& pkt = *buffer->pkt;
    if (sinkHeld)
    {
      if (pkt.planes != 1 ||
          pkt.config.channels != static_cast<int>(m_sinkFormat.m_channelLayout.Count()) ||
          pkt.config.sample_rate != static_cast<int>(m_sinkFormat.m_sampleRate))
        unknown = true;
      else if (pkt.nb_samples > 0)
        frames.insert(frames.end(), pkt.data[0],
                      pkt.data[0] + static_cast<size_t>(pkt.nb_samples) * frameSize);
    }
    buffer->Return();
  };
  for (CSampleBuffer* buffer : unwritten)
    keep(buffer);
  for (CSampleBuffer* buffer : m_sinkBuffers->m_outputSamples)
    keep(buffer);
  m_sinkBuffers->m_outputSamples.clear();
  // (what is still in the format of the engine is made into that of the sink first)
  for (int i = 0; sinkHeld && !m_sinkBuffers->m_inputSamples.empty() && i < 1000; ++i)
  {
    m_sinkBuffers->ResampleBuffers();
    for (CSampleBuffer* buffer : m_sinkBuffers->m_outputSamples)
      keep(buffer);
    m_sinkBuffers->m_outputSamples.clear();
  }
  if (sinkHeld && !m_sinkBuffers->m_inputSamples.empty())
    unknown = true;
  m_sinkBuffers->Flush();
  if (m_vizBuffers)
    m_vizBuffers->Flush();
  m_stats.Reset(m_sinkFormat.m_sampleRate, true);

  if (!sinkHeld || unknown)
  {
    m_sink.m_controlPort.SendOutMessage(CSinkControlProtocol::HOLDDROPPED);
    CLog::Log(LOGWARNING, "ActiveAE - the PCM stream is paused as before: {}",
              !sinkHeld ? "the output did not give back what it had not played"
                        : "the output gave back sound that is not in its format");
    return true;
  }

  if (held.ranDry && frames.empty())
  {
    HoldDryStream(stream, true);
    return true;
  }

  // copies of it, in the format of the sink, in a pool of their own: the pools of the engine go
  // back to work (the sounds of the interface, the stream that the player feeds)
  CActiveAEStream::RawHold hold;
  hold.pcm = true;
  hold.format = m_sinkFormat;
  const unsigned int total = static_cast<unsigned int>(frames.size() / frameSize);
  if (total > 0)
  {
    const unsigned int per = m_sinkFormat.m_frames;
    const unsigned int count = (total + per - 1) / per;
    auto copies = std::make_unique<CActiveAEBufferPool>(m_sinkFormat);
    copies->Create(count * (per * 1000 / m_sinkFormat.m_sampleRate));
    for (unsigned int done = 0; done < total;)
    {
      CSampleBuffer* copy = copies->GetFreeBuffer();
      const unsigned int n = std::min(total - done, per);
      memcpy(copy->pkt->data[0], frames.data() + static_cast<size_t>(done) * frameSize,
             static_cast<size_t>(n) * frameSize);
      copy->pkt->nb_samples = static_cast<int>(n);
      copy->timestamp.reset();
      hold.packets.push_back(copy);
      done += n;
    }
    stream->m_rawCopyPools.push_back(std::move(copies));
  }
  // (the pools of copies that all came back are let go)
  std::erase_if(stream->m_rawCopyPools, [](const auto& copies)
                { return copies->m_allSamples.size() == copies->m_freeSamples.size(); });

  // what the device played after the picture stopped: until the sink stopped it, and what it
  // could not give back (it plays out)
  const double stoppingMs =
      std::max(0.0, std::chrono::duration<double, std::milli>(held.at - stoppedAt).count());
  const double deviceMs = held.device.delay * 1000;
  hold.clockMs = clockMs;
  hold.heardMs = held.gapPending ? stream->StillAheadMs(clockMs) : stoppingMs + deviceMs;
  hold.givesBack =
      held.canTakeBack && deviceMs <= 1000.0 * m_sinkFormat.m_frames / m_sinkFormat.m_sampleRate;
  hold.syncState = state;
  hold.averageLeft = averageLeft;
  if (measured)
    hold.averageSoFar = soFar;
  hold.at = std::chrono::steady_clock::now();
  stream->m_rawHold = std::move(hold);
  stream->m_rawResumeCheck = false;
  stream->m_rawLandedAt.reset();

  CLog::Log(LOGINFO,
            "ActiveAE - the PCM stream is paused: {:.1f} ms of its sound that the output had not "
            "played are kept for the resume ({:.1f} ms of them given back by the device); {}; its "
            "sync was {} ({:+.1f} ms)",
            1000.0 * total / m_sinkFormat.m_sampleRate,
            1000.0 * held.tookBack / m_sinkFormat.m_sampleRate,
            held.gapPending
                ? StringUtils::Format("none of it had gone out since the last resume, {:.1f} ms "
                                      "ahead of the picture still",
                                      stream->m_rawHold->heardMs)
                : StringUtils::Format(
                      "{:.1f} ms play with the picture stopped ({:.1f} until the output stopped{})",
                      stoppingMs + deviceMs, stoppingMs,
                      held.canTakeBack
                          ? std::string()
                          : StringUtils::Format(
                                ", {:.1f} that the device holds and cannot give back", deviceMs)),
            state == CAESyncInfo::AESyncState::SYNC_INSYNC   ? "in sync"
            : state == CAESyncInfo::AESyncState::SYNC_ADJUST ? "being corrected"
                                                             : "being measured",
            lastError);
  return true;
}

bool CActiveAE::ResumePcmStream(CActiveAEStream* stream)
{
  CActiveAEStream::RawHold hold = std::move(*stream->m_rawHold);
  stream->m_rawHold.reset();
  const auto now = std::chrono::steady_clock::now();
  const auto paused = std::chrono::duration_cast<std::chrono::milliseconds>(now - hold.at);
  double keptMs = 0;
  for (const CSampleBuffer* buffer : hold.packets)
    keptMs += 1000.0 * buffer->pkt->nb_samples / hold.format.m_sampleRate;
  const auto letGoFreePools = [stream]()
  {
    std::erase_if(stream->m_rawCopyPools, [](const auto& copies)
                  { return copies->m_allSamples.size() == copies->m_freeSamples.size(); });
  };

  const char* again = nullptr;
  if (m_mode != MODE_PCM || !m_sinkBuffers)
    again = "the output is no longer PCM";
  else if (m_sinkFormat.m_sampleRate != hold.format.m_sampleRate ||
           m_sinkFormat.m_dataFormat != hold.format.m_dataFormat ||
           m_sinkFormat.m_frameSize != hold.format.m_frameSize ||
           m_sinkFormat.m_channelLayout.Count() != hold.format.m_channelLayout.Count())
    again = "the output was opened in another format";
  else if (m_streams.size() != 1)
    again = "another stream plays";
  else if (m_state != AE_TOP_CONFIGURED_PLAY && m_state != AE_TOP_CONFIGURED_IDLE)
    again = "the output is not open";
  else if (!stream->m_processingBuffers || !stream->m_pClock)
    again = "the stream is not playing";
  if (again)
  {
    for (CSampleBuffer* buffer : hold.packets)
      buffer->Return();
    letGoFreePools();
    m_sink.m_controlPort.SendOutMessage(CSinkControlProtocol::HOLDDROPPED);
    CLog::Log(LOGINFO,
              "ActiveAE - the PCM stream resumes after {} ms without the {:.1f} ms kept at the "
              "pause, and its sync starts again as at a start: {}",
              paused.count(), keptMs, again);
    return false;
  }

  // The picture moved this much before the engine heard of the resume: the sound that the device
  // played after it stopped is what it is ahead now. The sink puts what is left of it, less what
  // the device holds, as silence before the first copy, to the frame (PcmPause.h). What it moved is
  // film, and the gap is time (as in ResumeRawStream()).
  const double clockMs = stream->m_pClock->GetClock();
  const double movedMs = (clockMs - hold.clockMs) / stream->GetForwardClockSpeed();
  SinkResumeGap gap;
  gap.aheadMs = hold.heardMs - movedMs;
  gap.at = now;
  // The sound that the picture is past by the time that it can be heard is left out (as in
  // ResumeRawStream()): an output that gives back what it holds has it heard at once.
  double soonestMs = 0;
  if (!hold.givesBack)
  {
    AEDelayStatus output;
    m_stats.GetDelay(output);
    soonestMs = output.GetDelay() * 1000;
    // (Hades: the sound that was kept has gone through the chain already)
    soonestMs -= 1000.0 * m_chain.Latency() / m_internalFormat.m_sampleRate;
  }
  double passedMs = LeaveOutPassed(hold.packets, gap.aheadMs - soonestMs, 0, true);
  // (Hades: and then of what comes after it, which is in the chain)
  if (hold.packets.empty() && passedMs < 0)
    passedMs += SkipChain(-passedMs);
  const double leftOutMs = passedMs - (gap.aheadMs - soonestMs);
  const double behindMs = hold.packets.empty() ? std::max(0.0, -passedMs) : 0.0;
  gap.aheadMs += leftOutMs + behindMs;
  stream->m_resumePlaceMs = clockMs + gap.aheadMs * stream->GetForwardClockSpeed();
  m_sink.WakeForOrder();
  m_sink.m_controlPort.SendOutMessage(CSinkControlProtocol::RESUMEGAP, &gap, sizeof(gap));
  // The engine counts the device to hold that silence until the sink says what it holds (it takes
  // back what it holds of its own silence beyond it), and the copies to be in the sink.
  AEDelayStatus sinkDelay;
  sinkDelay.SetDelay(std::max(0.0, gap.aheadMs) / 1000);
  m_stats.UpdateSinkDelay(sinkDelay, 0);
  const size_t copies = hold.packets.size();
  double leftMs = gap.aheadMs; // (until the last of it has played)
  for (CSampleBuffer* buffer : hold.packets)
  {
    leftMs += 1000.0 * buffer->pkt->nb_samples / hold.format.m_sampleRate;
    m_stats.AddSamples(buffer->pkt->nb_samples, m_streams);
    m_sink.m_dataPort.SendOutMessage(CSinkDataProtocol::SAMPLE, &buffer, sizeof(CSampleBuffer*));
  }
  hold.packets.clear();
  letGoFreePools();

  // the sync goes on as it was, on averages taken from now (as ResumeRawStream())
  stream->m_syncState = hold.syncState;
  switch (hold.syncState)
  {
    case CAESyncInfo::AESyncState::SYNC_INSYNC:
      stream->m_syncError.Flush(stream->GetErrorInterval());
      stream->m_startHandedOver = false;
      if (behindMs > 0)
      {
        stream->m_syncState = CAESyncInfo::AESyncState::SYNC_ADJUST;
        stream->m_syncError.Flush(100ms);
        stream->m_syncError.Correction(-behindMs * stream->GetSyncSpeed());
        stream->m_lastSyncError = -behindMs * stream->GetSyncSpeed();
      }
      break;
    case CAESyncInfo::AESyncState::SYNC_ADJUST:
      stream->m_syncError.SetErrorInterval(100ms);
      stream->m_syncError.Correction(-behindMs * stream->GetSyncSpeed());
      break;
    default:
      if (hold.averageSoFar)
      {
        stream->m_syncError.Flush(0ms);
        stream->m_syncError.Add(*hold.averageSoFar - behindMs * stream->GetSyncSpeed());
      }
      else
        stream->m_syncError.SetErrorInterval(
            std::max<std::chrono::milliseconds>(hold.averageLeft, std::chrono::milliseconds(100)));
      break;
  }
  // (Hades: where the picture is past all of it and the chain has to take in more before any comes
  // out, the sink has the place of what comes, as when frames of the stream are left out. Not where
  // it had run dry.)
  if (m_chainDry || m_chain.Needs() == 0)
    PlaceAfterThinResume(stream, leftMs);
  stream->m_rawClockRead = PTPAUSE::ClockRead{now, clockMs};

  CLog::Log(
      LOGINFO,
      "ActiveAE - the PCM stream resumes after {} ms where it stopped: the {:.1f} ms of sound "
      "kept at the pause ({} packets) go first, where the picture reaches them ({:.2f} ms "
      "played with the picture stopped, the picture moved {:.2f} ms before the engine heard "
      "of the resume), and its sync goes on as it was{}",
      paused.count(), keptMs, copies, hold.heardMs, movedMs,
      leftOutMs > 0 || behindMs > 0
          ? StringUtils::Format(": the picture is past {:.2f} ms of it, which are left out{}",
                                leftOutMs,
                                behindMs > 0 ? StringUtils::Format(
                                                   ", and {:.2f} ms more of the stream", behindMs)
                                             : std::string())
          : std::string());
  return true;
}

void CActiveAE::ClearDiscardedBuffers()
{
  // Hades: the copies that a pause of passthrough kept, once all of them are back (HoldRawStream())
  for (CActiveAEStream* stream : m_streams)
    std::erase_if(stream->m_rawCopyPools, [](const auto& copies)
                  { return copies->m_allSamples.size() == copies->m_freeSamples.size(); });

  auto it = m_discardBufferPools.begin();
  while (it != m_discardBufferPools.end())
  {
    CActiveAEBufferPoolResample* rbuf = dynamic_cast<CActiveAEBufferPoolResample*>((*it).get());
    if (rbuf)
    {
      rbuf->Flush();
    }
    // if all buffers have returned, we can delete the buffer pool
    if ((*it)->m_allSamples.size() == (*it)->m_freeSamples.size())
    {
      CLog::Log(LOGDEBUG, "CActiveAE::ClearDiscardedBuffers - buffer pool deleted");
      it = m_discardBufferPools.erase(it);
    }
    else
      ++it;
  }
}

void CActiveAE::SStopSound(CActiveAESound *sound)
{
  // A sound played again before it finished is in the list once for each play.
  const auto removed = std::erase_if(m_sounds_playing, [sound](const SoundState& state)
                                     { return state.sound == sound; });
  if (removed > 0 && sound->GetChannel() != AE_CH_NULL)
    m_aeGUISoundForce = false;
}

void CActiveAE::DiscardSound(CActiveAESound *sound)
{
  SStopSound(sound);

  // NEWSOUND can still be queued at shutdown. In that case the sound never
  // entered the list, but its owner has already released it.
  const auto it = std::find(m_sounds.begin(), m_sounds.end(), sound);
  if (it != m_sounds.end())
    m_sounds.erase(it);
  delete sound;
}

void CActiveAE::ChangeResamplers()
{
  std::list<CActiveAEStream*>::iterator it;
  for(it=m_streams.begin(); it!=m_streams.end(); ++it)
  {
    (*it)->m_processingBuffers->ConfigureResampler(
        m_settings.normalizelevels, m_settings.stereoupmix, m_settings.resampleQuality,
        m_settings.mixSubLevel);
  }
}

// Configure buffer level ramp-up when low latency mode is enabled
// Resample OFF --> from ~20ms to ~200ms
// Resample ON --> from ~100ms to ~200ms
// Low latency OFF --> constant to ~200ms (no ramp-up)
// The increment is added to avoid ambiguous float comparisons (0.0199999 instead of 0.020001)
void CActiveAE::ConfigureLowLatency()
{
  bool resample{false};

  if (m_settings.lowLatencyMode)
  {
    if (!m_streams.empty())
    {
      for (const auto& stream : m_streams)
      {
        if (stream->m_streamResampleMode != 0 || stream->m_resampleMode != 0)
        {
          resample = true;
          break;
        }
      }
    }
    if (resample)
      m_initialTargetBufferLevel = MIN_WATER_LEVEL_RESAMPLE + BUFFER_LEVEL_INCREMENT;
    else
      m_initialTargetBufferLevel = MIN_WATER_LEVEL + BUFFER_LEVEL_INCREMENT;
  }
  else
  {
    m_initialTargetBufferLevel = MAX_WATER_LEVEL + BUFFER_LEVEL_INCREMENT;
  }

  m_targetBufferLevel = m_initialTargetBufferLevel;

  CLog::LogF(LOGDEBUG, "Low latency mode: {} - Initial buffer level: {:.0f}ms (resample: {})",
             m_settings.lowLatencyMode, m_initialTargetBufferLevel * 1000.0f, resample);
}

void CActiveAE::ApplySettingsToFormat(AEAudioFormat& format,
                                      const AudioSettings& settings,
                                      int* mode)
{
  int oldMode = m_mode;
  if (mode)
    *mode = MODE_PCM;

  // raw pass through
  if (format.m_dataFormat == AE_FMT_RAW)
  {
    if (mode)
      *mode = MODE_RAW;
  }
  // transcode
  else if (settings.channels <= AE_CH_LAYOUT_2_0 && // no multichannel pcm
           settings.passthrough &&
           settings.ac3passthrough &&
           !m_streams.empty() &&
           ((settings.ac3transcode &&
             (format.m_channelLayout.Count() > 2 || settings.stereoupmix)) ||
            // Hades: a multichannel track for a display that takes stereo PCM only and Dolby in
            // more channels (DolbyForDisplay())
            (settings.dolbyForDisplay != CAEStreamInfo::STREAM_TYPE_NULL &&
             format.m_channelLayout.Count() > 2)))
  {
    format.m_dataFormat = AE_FMT_RAW;
    format.m_sampleRate = 48000;
    format.m_channelLayout = AE_CH_LAYOUT_2_0;
    format.m_streamInfo.m_channels = 2;
    format.m_streamInfo.m_sampleRate = 48000;
    if (settings.ac3transcode)
    {
      format.m_streamInfo.m_type = CAEStreamInfo::STREAM_TYPE_EAC3;
      if (!settings.eac3passthrough || !m_sink.SupportsFormat(settings.passthroughdevice, format))
        format.m_streamInfo.m_type = CAEStreamInfo::STREAM_TYPE_AC3;
    }
    else
      format.m_streamInfo.m_type = settings.dolbyForDisplay;
    if (mode)
      *mode = MODE_TRANSCODE;
  }
  else
  {
    format.m_dataFormat = AE_IS_PLANAR(format.m_dataFormat) ? AE_FMT_FLOATP : AE_FMT_FLOAT;
    // consider user channel layout for those cases
    // 1. input stream is multichannel
    // 2. stereo upmix is selected
    // 3. fixed mode
    if ((format.m_channelLayout.Count() > 2) ||
         settings.stereoupmix ||
         (settings.config == AE_CONFIG_FIXED))
    {
      CAEChannelInfo stdLayout;
      switch (settings.channels)
      {
        default:
        case  0: stdLayout = AE_CH_LAYOUT_2_0; break;
        case  1: stdLayout = AE_CH_LAYOUT_2_0; break;
        case  2: stdLayout = AE_CH_LAYOUT_2_1; break;
        case  3: stdLayout = AE_CH_LAYOUT_3_0; break;
        case  4: stdLayout = AE_CH_LAYOUT_3_1; break;
        case  5: stdLayout = AE_CH_LAYOUT_4_0; break;
        case  6: stdLayout = AE_CH_LAYOUT_4_1; break;
        case  7: stdLayout = AE_CH_LAYOUT_5_0; break;
        case  8: stdLayout = AE_CH_LAYOUT_5_1; break;
        case  9: stdLayout = AE_CH_LAYOUT_7_0; break;
        case 10: stdLayout = AE_CH_LAYOUT_7_1; break;
      }

      if (m_settings.config == AE_CONFIG_FIXED || (settings.stereoupmix && format.m_channelLayout.Count() <= 2))
        format.m_channelLayout = stdLayout;
      else if ((m_extKeepConfig > 0ms) && (settings.config == AE_CONFIG_AUTO) &&
               (oldMode != MODE_RAW))
        format.m_channelLayout = m_internalFormat.m_channelLayout;
      else
      {
        if (stdLayout == AE_CH_LAYOUT_5_0 || stdLayout == AE_CH_LAYOUT_5_1)
        {
          std::vector<CAEChannelInfo> alts;
          alts.push_back(stdLayout);
          stdLayout.ReplaceChannel(AE_CH_BL, AE_CH_SL);
          stdLayout.ReplaceChannel(AE_CH_BR, AE_CH_SR);
          alts.push_back(stdLayout);
          int bestMatch = format.m_channelLayout.BestMatch(alts);
          stdLayout = alts[bestMatch];
        }
        // Hades: the back centre of a 6.1 or 6.0 track goes to the back centre speaker that the
        // output declares, instead of into the two back speakers (AEBackCentre.h)
        const CAEChannelInfo track = format.m_channelLayout;
        CAEChannelInfo wanted;
        if (m_channelsSetting > AE_CH_LAYOUT_INVALID && m_channelsSetting < AE_CH_LAYOUT_MAX)
          wanted = static_cast<AEStdChLayout>(m_channelsSetting);
        AE::PCM::BackCentre backCentre;
        stdLayout = AE::PCM::SpeakersForBackCentre(
            track, stdLayout, wanted, m_sink.GetDeviceChannels(settings.device), backCentre);
        format.m_channelLayout.ResolveChannels(stdLayout);
        SayBackCentre(backCentre, track, format.m_channelLayout, settings.device);
      }
    }
    // don't change from multi to stereo in AUTO mode
    // (Hades: from multichannel PCM. After passthrough the engine's format is that of the bursts,
    // channels without a speaker (AE_CH_RAW): a stereo stream that started while the output
    // still played them was mixed to those, which no resampler can do, and was not heard)
    else if ((settings.config == AE_CONFIG_AUTO) && m_stats.GetWaterLevel() > 0 &&
             m_internalFormat.m_channelLayout.Count() > 2 &&
             m_internalFormat.m_dataFormat != AE_FMT_RAW)
    {
      format.m_channelLayout = m_internalFormat.m_channelLayout;
    }

    if (m_sink.GetDeviceType(m_settings.device) == AE_DEVTYPE_IEC958)
    {
      if (format.m_sampleRate > m_settings.samplerate)
      {
        format.m_sampleRate = m_settings.samplerate;
        CLog::Log(LOGINFO, "CActiveAE::ApplySettings - limit samplerate for SPDIF to {}",
                  format.m_sampleRate);
      }
      format.m_channelLayout = AE_CH_LAYOUT_2_0;
    }

    if (m_settings.config == AE_CONFIG_FIXED)
    {
      format.m_sampleRate = m_settings.samplerate;
      format.m_dataFormat = AE_FMT_FLOAT;
      CLog::Log(LOGINFO, "CActiveAE::ApplySettings - Forcing samplerate to {}",
                format.m_sampleRate);
    }

    AddSubwoofer(format.m_channelLayout, settings); // (Hades)

    // Use one LPCM profile for the resolved layout. Mono is sent as stereo.
    const unsigned int channels = std::max(2u, format.m_channelLayout.Count());
    const auto pcm = settings.pcmProfiles.ForChannels(channels, settings.pcmOutput);
    // Select a divisor only within the profile already chosen for the mix.
    // Fixed, S/PDIF, missing profiles and unrecognized sources keep their policy.
    unsigned int divided = 0;
    if (format.m_sampleRate == 352800 && settings.pcmDivide > 0 && settings.pcmDivide <= 3 &&
        (settings.config == AE_CONFIG_AUTO || settings.config == AE_CONFIG_MATCH) &&
        (settings.pcmDivide & static_cast<int>(format.m_streamInfo.m_pcmSource)))
      divided = pcm.DividedRate();
    const unsigned int rate =
        divided ? divided : AE::PCM::PcmRateForDisplay(format.m_sampleRate, pcm.rates);
    if (rate != format.m_sampleRate)
    {
      const std::string told = settings.device + '|' + std::to_string(format.m_sampleRate) +
                               '|' + std::to_string(rate) + '|' + std::to_string(channels) +
                               (pcm.in16Bits ? "|16" : "|wide") + (divided ? "|divide" : "");
      if (told != m_rateLimitTold)
      {
        m_rateLimitTold = told;
        CLog::Log(LOGINFO,
                  "ActiveAE - requesting {} Hz instead of {} Hz on '{}' for {} PCM channels "
                  "({} format, {} with the display limit on)",
                  rate, format.m_sampleRate, settings.device, channels,
                  pcm.in16Bits ? "16-bit" : "wide",
                  divided ? "preferred integer divisor" : "nearest supported rate");
      }
      format.m_sampleRate = rate;
    }

    // The ALSA sink respects a request for 16 bits even when another layout
    // on this output also offers a wider format.
    if (pcm.in16Bits)
      format.m_dataFormat = AE_FMT_S16NE;

    // sinks may not support mono
    if (format.m_channelLayout.Count() == 1)
    {
      format.m_channelLayout = AE_CH_LAYOUT_2_0;
    }
  }
}

void CActiveAE::SayBackCentre(AE::PCM::BackCentre why,
                              const CAEChannelInfo& track,
                              const CAEChannelInfo& sent,
                              const std::string& device)
{
  const std::string told = why == AE::PCM::BackCentre::NOT_THE_CASE
                               ? std::string()
                               : device + '|' + std::string(track) + '|' + std::string(sent) + '|' +
                                     std::to_string(static_cast<int>(why));
  if (told == m_backCentreTold)
    return;
  m_backCentreTold = told;
  if (!told.empty())
    CLog::Log(LOGINFO,
              "ActiveAE - the back centre of a track in {} channels ({}) {} ('{}'): it goes out in "
              "{} channels ({})",
              track.Count(), std::string(track), AE::PCM::BackCentreText(why), device, sent.Count(),
              std::string(sent));
}

void CActiveAE::AddSubwoofer(CAEChannelInfo& layout, const AudioSettings& settings)
{
  // The speakers that the user has, by the setting (as in ApplySettingsToFormat())
  constexpr int WITH_SUBWOOFER[]{AE_CH_LAYOUT_2_1, AE_CH_LAYOUT_3_1, AE_CH_LAYOUT_4_1,
                                 AE_CH_LAYOUT_5_1, AE_CH_LAYOUT_7_1};
  if (layout.HasChannel(AE_CH_LFE) || layout.HasChannel(AE_CH_RAW) ||
      std::ranges::find(WITH_SUBWOOFER, settings.channels) == std::end(WITH_SUBWOOFER) ||
      m_sink.GetDeviceType(settings.device) == AE_DEVTYPE_IEC958)
    return;
  const auto speakers = m_chain.Speakers().For(PlaceOfOutput(KeyOfOutput(settings.device)).key);
  if (!speakers.on || !speakers.filters || !speakers.filters->MovesBass())
    return;
  if (layout.Count() == 1)
    layout = AE_CH_LAYOUT_2_0;
  layout += AE_CH_LFE;
  layout = CAEUtil::GetAEChannelLayout(CAEUtil::GetAVChannelLayout(layout));
}

bool CActiveAE::NeedReconfigureBuffers()
{
  AEAudioFormat newFormat = GetInputFormat();
  ApplySettingsToFormat(newFormat, m_settings);

  return newFormat.m_dataFormat != m_sinkRequestFormat.m_dataFormat ||
      newFormat.m_channelLayout != m_sinkRequestFormat.m_channelLayout ||
      newFormat.m_sampleRate != m_sinkRequestFormat.m_sampleRate;
}

bool CActiveAE::NeedReconfigureSink()
{
  AEAudioFormat newFormat = GetInputFormat();
  ApplySettingsToFormat(newFormat, m_settings);

  std::string device = (newFormat.m_dataFormat == AE_FMT_RAW) ? m_settings.passthroughdevice : m_settings.device;

  const AESinkDevice dev = CAESinkFactory::ParseDevice(device);

  return !CompareFormat(newFormat, m_sinkFormat) || m_currDevice.compare(dev.name) != 0 ||
         m_settings.driver.compare(dev.driver) != 0;
}

bool CActiveAE::InitSink()
{
  SinkConfig config;
  config.format = m_sinkRequestFormat;
  config.stats = &m_stats;
  config.device = (m_sinkRequestFormat.m_dataFormat == AE_FMT_RAW) ? &m_settings.passthroughdevice :
                                                                     &m_settings.device;

  // send message to sink
  m_sink.m_controlPort.SendOutMessage(CSinkControlProtocol::SETNOISETYPE, &m_settings.streamNoise, sizeof(bool));
  m_sink.m_controlPort.SendOutMessage(CSinkControlProtocol::SETSILENCETIMEOUT,
                                      &m_settings.silenceTimeoutMinutes, sizeof(int));
  m_sink.m_controlPort.SendOutMessage(CSinkControlProtocol::SETWAKERECEIVER, &m_settings.wakeReceiver,
                                      sizeof(bool)); // (Hades)

  Message *reply;
  if (m_sink.m_controlPort.SendOutMessageSync(CSinkControlProtocol::CONFIGURE, &reply, 5s, &config,
                                              sizeof(config)))
  {
    bool success = reply->signal == CSinkControlProtocol::ACC;
    if (!success)
    {
      reply->Release();
      CLog::Log(LOGERROR, "ActiveAE::{} - returned error", __FUNCTION__);
      m_extError = true;
      return false;
    }
    SinkReply *data;
    data = reinterpret_cast<SinkReply*>(reply->data);
    if (data)
    {
      m_sinkFormat = data->format;
      if (data->device)
      {
        const AESinkDevice openedDevice = CAESinkFactory::ParseDevice(*data->device);
        m_openedDriver = openedDevice.driver;
        m_openedDevice = openedDevice.name;
        if (data->played)
          m_played[m_openedDriver + ':' + m_openedDevice] = *data->played; // (Hades)
        // Hades: ... which the windowing system keeps on for the sound
        PublishSoundOutputs();
      }
      m_sinkHasVolume = data->hasVolume;
      m_stats.SetSinkCacheTotal(data->cacheTotal);
      m_stats.SetSinkLatency(data->latency);
      m_stats.SetCurrentSinkFormat(m_sinkFormat);
      m_stats.SetSinkNeedIec(m_sink.NeedIecPack());
    }
    reply->Release();
  }
  else
  {
    CLog::Log(LOGERROR, "ActiveAE::{} - failed to init", __FUNCTION__);
    m_stats.SetSinkCacheTotal(0);
    m_stats.SetSinkLatency(0);
    AEAudioFormat invalidFormat;
    invalidFormat.m_dataFormat = AE_FMT_INVALID;
    m_stats.SetCurrentSinkFormat(invalidFormat);
    m_extError = true;
    return false;
  }

  m_inMsgEvent.Reset();
  return true;
}

void CActiveAE::DrainSink()
{
  // send message to sink
  Message *reply;
  if (m_sink.m_dataPort.SendOutMessageSync(CSinkDataProtocol::DRAIN, &reply, 2s))
  {
    bool success = reply->signal == CSinkDataProtocol::ACC;
    if (!success)
    {
      reply->Release();
      CLog::Log(LOGERROR, "ActiveAE::{} - returned error on drain", __FUNCTION__);
      m_extError = true;
      return;
    }
    reply->Release();
  }
  else
  {
    CLog::Log(LOGERROR, "ActiveAE::{} - failed to drain", __FUNCTION__);
    m_extError = true;
    return;
  }
}

void CActiveAE::UnconfigureSink()
{
  m_chain.Open({});
  RestartChain();
  // send message to sink
  Message *reply;
  if (m_sink.m_controlPort.SendOutMessageSync(CSinkControlProtocol::UNCONFIGURE, &reply, 2s))
  {
    bool success = reply->signal == CSinkControlProtocol::ACC;
    if (!success)
    {
      CLog::Log(LOGERROR, "ActiveAE::{} - returned error", __FUNCTION__);
      m_extError = true;
    }
    reply->Release();
  }
  else
  {
    CLog::Log(LOGERROR, "ActiveAE::{} - failed to unconfigure", __FUNCTION__);
    m_extError = true;
  }

  // make sure we open sink on next configure
  m_currDevice = "";
  m_openedDevice = "";
  m_openedDriver = "";
  m_currentDeviceFollowsDefault = false;

  m_inMsgEvent.Reset();
}


// A music pause fades the stream before asking the engine to pause.
// Keep the next source frame in the normal output queue, where a seek,
// a new device or closing the stream will also release it.
bool CActiveAE::LimitPauseFade(CActiveAEStream* stream)
{
  if (m_mode != MODE_PCM || stream->m_drain)
    return true;

  // Do not consume a second packet at zero gain while the player
  // waits for the fade to end and sends the pause request.
  const bool behind = stream->m_chainFade.pause; // (Hades: StartChainFade())
  if ((behind ? stream->m_chainFade.left : stream->m_fadingSamples) == 0)
    return false;

  auto& queue = stream->m_processingBuffers->m_outputSamples;
  CSampleBuffer* current = queue.front();
  CSoundPacket& packet = *current->pkt;
  const int frames = behind ? stream->m_chainFade.left
                     : stream->m_fadingSamples < 0
                         ? static_cast<int>(m_internalFormat.m_sampleRate *
                                            static_cast<float>(stream->m_fadingTime) / 1000.0f)
                         : stream->m_fadingSamples;
  if (frames <= 0 || frames >= packet.nb_samples)
    return true;

  // Simultaneously mixed streams must advance by the same amount.
  // Prebuffered songs are paused and do not participate in the mix.
  if (m_streams.size() > 1 && std::ranges::any_of(m_streams, [stream](const auto* other)
                                                 { return other != stream && !other->m_paused; }))
    return true;

  // The sync pool already uses the internal format. Only the packet
  // crossing the end of a pause fade needs a copy.
  if (!m_silenceBuffers)
    return true;
  CSampleBuffer* tail = m_silenceBuffers->GetFreeBuffer();
  if (!tail)
    return false;

  const int count = packet.nb_samples - frames;
  if (tail->pkt->max_nb_samples < count || tail->pkt->planes != packet.planes ||
      tail->pkt->config.channels != packet.config.channels ||
      tail->pkt->config.sample_rate != packet.config.sample_rate ||
      tail->pkt->bytes_per_sample != packet.bytes_per_sample)
  {
    tail->Return();
    return true;
  }

  const int stride = packet.bytes_per_sample * packet.config.channels / packet.planes;
  tail->pkt->nb_samples = count;
  for (int plane = 0; plane < packet.planes; ++plane)
    std::memcpy(tail->pkt->data[plane], packet.data[plane] + frames * stride,
                tail->pkt->nb_samples * stride);
  tail->centerMixLevel = current->centerMixLevel;
  tail->surroundMixLevel = current->surroundMixLevel;
  tail->mediaSpeed = current->mediaSpeed;
  tail->timestamp = current->timestamp;
  if (tail->timestamp)
    *tail->timestamp += static_cast<double>(frames - current->pkt_start_offset) * 1000.0 /
                        packet.config.sample_rate * current->mediaSpeed;
  tail->pkt_start_offset = 0;
  packet.nb_samples = frames;
  queue.front() = tail;
  queue.push_front(current);
  return true;
}

bool CActiveAE::RunStages()
{
  UpdateChain();

  bool busy = false;

  // serve input streams
  std::list<CActiveAEStream*>::iterator it;
  for (it = m_streams.begin(); it != m_streams.end(); ++it)
  {
    // Until its sync starts, process a stream at the clock's speed. What it queues by then would
    // play at another speed than the clock, and fall behind at a tempo.
    if ((*it)->m_processingBuffers && (*it)->m_resampleMode && (*it)->m_pClock &&
        (*it)->m_syncState == CAESyncInfo::AESyncState::SYNC_START)
      (*it)->m_processingBuffers->SetRR(
          CActiveAEStream::RatioForSpeed((*it)->GetForwardClockSpeed(), 0.0),
          m_settings.atempoThreshold);

    if ((*it)->m_processingBuffers && !(*it)->m_paused)
      busy = (*it)->m_processingBuffers->ProcessBuffers();

    if ((*it)->m_streamIsBuffering &&
        (*it)->m_processingBuffers &&
        ((*it)->m_processingBuffers->HasInputLevel(50)))
    {
      std::unique_lock lock((*it)->m_streamLock);
      (*it)->m_streamIsBuffering = false;
    }

    // provide buffers to stream
    float time = m_stats.GetCacheTime((*it));
    CSampleBuffer *buffer;
    if (!(*it)->m_drain)
    {
      float buftime = (float)(*it)->m_inputBuffers->m_format.m_frames / (*it)->m_inputBuffers->m_format.m_sampleRate;
      if ((*it)->m_inputBuffers->m_format.m_dataFormat == AE_FMT_RAW)
        buftime = (*it)->m_inputBuffers->m_format.m_streamInfo.GetDuration() / 1000;
      while ((time < MAX_CACHE_LEVEL || (*it)->m_streamIsBuffering) &&
             !(*it)->m_inputBuffers->m_freeSamples.empty())
      {
        buffer = (*it)->m_inputBuffers->GetFreeBuffer();
        (*it)->m_processingSamples.push_back(buffer);
        (*it)->m_streamPort->SendInMessage(CActiveAEDataProtocol::STREAMBUFFER, &buffer, sizeof(CSampleBuffer*));
        (*it)->IncFreeBuffers();
        time += buftime;
      }
    }
    else
    {
      if ((*it)->m_processingBuffers->IsDrained() &&
          (*it)->m_processingSamples.empty())
      {
        (*it)->m_streamPort->SendInMessage(CActiveAEDataProtocol::STREAMDRAINED);
        (*it)->m_drain = false;
        (*it)->m_processingBuffers->SetDrain(false);
        (*it)->m_started = false;

        // set variables being polled via stream interface
        std::unique_lock lock((*it)->m_streamLock);
        if ((*it)->m_streamSlave)
        {
          CActiveAEStream *slave = (CActiveAEStream*)((*it)->m_streamSlave);
          slave->m_paused = false;

          //! @todo find better solution for this gapless bites audiophile
          if (m_settings.config == AE_CONFIG_MATCH)
            Configure(&slave->m_format);

          (*it)->m_streamSlave = NULL;
        }
        (*it)->m_streamDrained = true;
        (*it)->m_streamDraining = false;
        (*it)->m_streamFading = false;
      }
    }
  }

  // TrueHD is very jumpy, meaning the frames don't come in equidistantly. They are only smoothed
  // at the end when the IEC packing happens. Therefore adjust earlier.
  const bool isTrueHDPassthrough{IsTrueHDPassthrough()};
  // Hades: but not while the sync of a stream is measured. Every packet that goes to the sink then
  // is turned into a pause (SyncStream(), SYNC_MUTE): past the water level, a start or a seek of
  // TrueHD turned into pauses all that the player had cached (300 to 400 ms), where the water level
  // lets out 20 ms at a start in the low latency mode, 200 ms without it. The measure is the same:
  // the delay that it takes away counts every packet in the sink.
  const bool trueHDBypass{isTrueHDPassthrough && !IsSyncMeasuring()};

  if (m_settings.lowLatencyMode)
  {
    // m_targetBufferLevel grows progressively from ~20ms (virtual zero buffer and zero latency)
    // to ~200 ms (nominal buffer and nominal latency), same as before.
    // In resample mode is from ~100ms to ~200ms to prevent buffer underrun.
    if (m_targetBufferLevel < MAX_WATER_LEVEL)
      m_targetBufferLevel += BUFFER_LEVEL_INCREMENT; // 2000 iterations -> ramp-up of ~10 seconds
  }

  // The buffer level "GetWaterLevel()" always tries to follow m_targetBufferLevel because when it
  // is lower, audio samples are added, and when it is higher, audio samples stop being added
  // and the level goes down.
  if ((m_stats.GetWaterLevel() < m_targetBufferLevel || trueHDBypass) &&
      (m_mode != MODE_TRANSCODE || (m_encoderBuffers && !m_encoderBuffers->m_freeSamples.empty())))
  {
    // calculate sync error
    // (Hades: against when the output starts, if it is stopped: CEngineStats::SinkStops())
    std::chrono::steady_clock::time_point startedAt;
    const bool outputRuns{m_stats.SinkRunning(startedAt)};
    for (it = m_streams.begin(); it != m_streams.end(); ++it)
    {
      if (outputRuns)
        (*it)->m_syncError.Settle(startedAt);

      // reset target buffer level at pause (but not initial start pause)
      if ((*it)->m_paused && (*it)->m_started && m_settings.lowLatencyMode)
        m_targetBufferLevel = m_initialTargetBufferLevel;

      if ((*it)->m_paused || !(*it)->m_started || !(*it)->m_processingBuffers || !(*it)->m_pClock)
        continue;

      if ((*it)->m_processingBuffers->m_outputSamples.empty())
        continue;

      const auto& queued = (*it)->m_processingBuffers->m_outputSamples;
      CSampleBuffer* buf = queued.front();
      if (!buf->timestamp && isTrueHDPassthrough &&
          (*it)->m_syncState == CAESyncInfo::SYNC_START)
      {
        // One MAT frame per buffer. Use only frames already queued for
        // this start. Never wait for more input or borrow the old clock.
        const double duration = (*it)->m_format.m_streamInfo.GetDuration();
        double before = 0;
        for (const auto* next : queued)
        {
          if (next->timestamp)
          {
            if (next->pkt_start_offset == 0 && duration > 0)
              buf->timestamp = *next->timestamp - before;
            break;
          }
          before += duration;
        }
      }
      if (buf->timestamp)
      {
        AEDelayStatus status;
        m_stats.GetDelay(status);
        // The offset is output time, which covers media at the speed it was produced at
        // (Hades: in fractions of a ms; the offset in whole ms was up to 1 ms off in PCM). The delay
        // is the time until this buffer plays, in which the clock moves on at its own speed,
        // whatever speed the audio before it was produced at: the error is the one that this buffer
        // will have as it plays.
        double pts = *buf->timestamp - static_cast<double>(buf->pkt_start_offset) * 1000 /
                                           buf->pkt->config.sample_rate * buf->mediaSpeed;
        double delay = status.GetDelay() * 1000 * (*it)->GetSyncSpeed();
        double playingPts = pts - delay;
        double maxError = ((*it)->m_syncState == CAESyncInfo::SYNC_INSYNC) ? 1000 : 5000;
        const double clock = (*it)->m_pClock->GetClock();
        double error = playingPts - clock;
        // Hades: when the video clock last ran, for a pause of passthrough (HoldRawStream()) and of
        // PCM (HoldPcmStream())
        if (m_mode == MODE_RAW || m_mode == MODE_PCM)
          PTPAUSE::NoteClock((*it)->m_rawClockRead, std::chrono::steady_clock::now(), clock,
                             (*it)->GetForwardClockSpeed());

        // underestimate error for TrueHD passthrough
        // oscillations should be less than frametime 40ms to avoid unnecessary a/v sync corrections
        if (isTrueHDPassthrough)
          error *= TRUEHD_SYNC_ERROR_SCALE;

        if (error > maxError)
        {
          CLog::Log(LOGWARNING, "ActiveAE - large audio sync error: {:f}", error);
          error = maxError;
        }
        else if (error < -maxError)
        {
          CLog::Log(LOGWARNING, "ActiveAE - large audio sync error: {:f}", error);
          error = -maxError;
        }
        if (outputRuns)
          (*it)->m_syncError.Add(error);
        else
          (*it)->m_syncError.AddStopped(error, std::chrono::steady_clock::now());
      }
    }

    // mix streams and sounds sounds
    if (m_mode != MODE_RAW)
    {
      CSampleBuffer *out = NULL;
      if (SoundsGoOutAlone())
      {
        if (m_silenceBuffers && !m_silenceBuffers->m_freeSamples.empty())
        {
          out = m_silenceBuffers->GetFreeBuffer();
          for (int i=0; i<out->pkt->planes; i++)
          {
            memset(out->pkt->data[i], 0, out->pkt->linesize);
          }
          out->pkt->nb_samples = out->pkt->max_nb_samples;
        }
      }

      // mix streams
      std::list<CActiveAEStream*>::iterator it;

      // if we deal with more than a single stream, all streams
      // must provide samples for mixing
      // Hades: nor when there is sound in the chain that goes first
      ChainInput chain = ChainHolds() ? ChainInput::HELD : ChainInput::NONE;
      const bool starves = chain == ChainInput::NONE && ChainStarves();
      bool silent = false;
      bool allStreamsReady = chain != ChainInput::HELD;
      for (it = m_streams.begin(); it != m_streams.end(); ++it)
      {
        if ((*it)->m_paused || !(*it)->m_started || !(*it)->m_processingBuffers)
          continue;

        if ((*it)->m_processingBuffers->m_outputSamples.empty())
          allStreamsReady = false;
      }

      bool needClamp = false;
      int programFrames = 0;
      for (it = m_streams.begin(); it != m_streams.end() && allStreamsReady; ++it)
      {
        if ((*it)->m_paused || !(*it)->m_processingBuffers)
          continue;

        if (!(*it)->m_processingBuffers->m_outputSamples.empty())
        {
          auto& queue = (*it)->m_processingBuffers->m_outputSamples;
          if (m_mode == MODE_PCM && queue.front()->mixTail)
            FillMixTail(queue);
          // Hades: where it ran dry, what comes next does not wait behind the silence that went in
          if (m_chainDry && *m_chainDry == 0)
            RestartChain();
          else if (m_chainDry)
          {
            m_chainDry.reset();
            m_stats.SetChainDelay(ChainDelay());
          }
          const auto sync = SyncStream(*it);
          CSampleBuffer* tmp = sync.replacement;
          m_stats.UpdateStream(*it);
          if (tmp)
          {
            if (!sync.before) // (Hades: time of the program, for the chain)
              chain = ChainInput::PROGRAM;
            if (!out)
              out = tmp;
            else
              tmp->Return(); // The mix already has a buffer. This pause will not reach the sink.
            continue;
          }
          // Hades: a PCM stream placed at its start waits for the output to start or for a pause
          // to come back from the sink (PlacePcmStart()): none of it goes out meanwhile
          if ((*it)->m_rawSilenceWait)
            continue;

          if (((*it)->m_fadeToPause || (*it)->m_chainFade.pause) && !LimitPauseFade(*it))
            continue;
          (*it)->m_started = true;
          chain = (*it)->m_placingPcm ? ChainInput::START : ChainInput::PROGRAM;

          // Apply a sync mute only after splitting off any pause fade. With
          // several inputs, the leading packet also limits this contribution.
          // The remainder has not played and may be audible on the next step.
          // (Hades: a filter that has its sound for a while has some of before too, which nobody
          // must hear either: all that comes out is silent)
          if (sync.silence && AheadOfTheChain(*it))
          {
            silent = true;
            programFrames = queue.front()->pkt->nb_samples;
          }
          else if (sync.silence)
          {
            auto& packet = *queue.front()->pkt;
            const int frames = out ? std::min(out->pkt->nb_samples, packet.nb_samples)
                                   : packet.nb_samples;
            const int stride = packet.bytes_per_sample * packet.config.channels / packet.planes;
            for (int plane = 0; plane < packet.planes; ++plane)
              std::memset(packet.data[plane], 0, frames * stride);
          }
          else
          {
            // Contributions start at frame zero. A real zero in a recording
            // advances the filters. Padding for sync and GUI sounds do not.
            programFrames = std::max(programFrames, queue.front()->pkt->nb_samples);
            (*it)->m_unheard &= chain == ChainInput::START || programFrames == 0; // (Hades)
          }

          if (!out)
          {
            out = (*it)->m_processingBuffers->m_outputSamples.front();
            (*it)->m_processingBuffers->m_outputSamples.pop_front();

            int nb_floats = out->pkt->nb_samples * out->pkt->config.channels / out->pkt->planes;
            int nb_loops = 1;
            float fadingStep = 0.0f;

            // fading
            if ((*it)->m_fadingSamples == -1)
            {
              (*it)->m_fadingSamples = m_internalFormat.m_sampleRate * (float)(*it)->m_fadingTime / 1000.0f;
              if ((*it)->m_fadingSamples > 0)
                (*it)->m_volume = (*it)->m_fadingBase;
              else
              {
                (*it)->m_volume = (*it)->m_fadingTarget;
                std::unique_lock lock((*it)->m_streamLock);
                (*it)->m_streamFading = false;
              }
            }
            if ((*it)->m_fadingSamples > 0)
            {
              nb_floats = out->pkt->config.channels / out->pkt->planes;
              nb_loops = out->pkt->nb_samples;
              float delta = (*it)->m_fadingTarget - (*it)->m_fadingBase;
              int samples = m_internalFormat.m_sampleRate * (float)(*it)->m_fadingTime / 1000.0f;
              fadingStep = delta / samples;
            }

            // for stream amplification,
            // turned off downmix normalization,
            // or if sink format is float (in order to prevent from clipping)
            // we need to run on a per sample basis
            const bool limit =
                (*it)->m_amplify != 1.0f || !(*it)->m_processingBuffers->DoesNormalize() ||
                m_sinkFormat.m_dataFormat == AE_FMT_FLOAT;
            if (limit)
            {
              nb_floats = out->pkt->config.channels / out->pkt->planes;
              nb_loops = out->pkt->nb_samples;
            }

            for(int i=0; i<nb_loops; i++)
            {
              if ((*it)->m_fadingSamples > 0)
              {
                (*it)->m_fadingSamples--;
                if ((*it)->m_fadeToPause)
                  (*it)->m_volume = -fadingStep * (*it)->m_fadingSamples;
                else
                  (*it)->m_volume += fadingStep;

                if ((*it)->m_fadingSamples == 0)
                {
                  // set variables being polled via stream interface
                  std::unique_lock lock((*it)->m_streamLock);
                  (*it)->m_streamFading = false;
                }
              }

              // volume for stream
              float volume = (*it)->m_volume * (*it)->m_rgain;
              // A sync correction can leave exactly one frame in the lead stream.
              if (nb_loops > 1 || (m_mode == MODE_PCM && limit))
                volume *= (*it)->m_limiter.Run((float**)out->pkt->data, out->pkt->config.channels, i*nb_floats, out->pkt->planes > 1);

              for(int j=0; j<out->pkt->planes; j++)
              {
#if defined(HAVE_SSE) && defined(__SSE__)
                CAEUtil::SSEMulArray((float*)out->pkt->data[j]+i*nb_floats, volume, nb_floats);
#else
                float* fbuffer = (float*) out->pkt->data[j]+i*nb_floats;
                for (int k = 0; k < nb_floats; ++k)
                {
                  fbuffer[k] *= volume;
                }
#endif
              }
            }
          }
          else
          {
            CSampleBuffer* mix = queue.front();
            const int frames = std::min(out->pkt->nb_samples, mix->pkt->nb_samples);
            int nb_floats = frames * mix->pkt->config.channels / mix->pkt->planes;
            int nb_loops = 1;
            float fadingStep = 0.0f;

            // fading
            if ((*it)->m_fadingSamples == -1)
            {
              (*it)->m_fadingSamples = m_internalFormat.m_sampleRate * (float)(*it)->m_fadingTime / 1000.0f;
              (*it)->m_volume = (*it)->m_fadingBase;
            }
            if ((*it)->m_fadingSamples > 0)
            {
              nb_floats = mix->pkt->config.channels / mix->pkt->planes;
              nb_loops = frames;
              float delta = (*it)->m_fadingTarget - (*it)->m_fadingBase;
              int samples = m_internalFormat.m_sampleRate * (float)(*it)->m_fadingTime / 1000.0f;
              fadingStep = delta / samples;
            }

            // for streams amplification of turned off downmix normalization
            // we need to run on a per sample basis
            const bool limit =
                (*it)->m_amplify != 1.0f || !(*it)->m_processingBuffers->DoesNormalize();
            if (limit)
            {
              nb_floats = out->pkt->config.channels / out->pkt->planes;
              nb_loops = out->pkt->nb_samples;
            }

            // Sync may have shortened this stream. Keep the limiter for a last
            // single frame, but never mix or advance the fade past the valid data.
            const bool runLimiter = nb_loops > 1 || (m_mode == MODE_PCM && limit);
            if (out->pkt->nb_samples == 0)
              nb_loops = 0;
            nb_loops = std::min(nb_loops, mix->pkt->nb_samples);
            for (int i = 0; i < nb_loops; ++i)
            {
              if ((*it)->m_fadingSamples > 0)
              {
                (*it)->m_fadingSamples--;
                if ((*it)->m_fadeToPause)
                  (*it)->m_volume = -fadingStep * (*it)->m_fadingSamples;
                else
                  (*it)->m_volume += fadingStep;

                if ((*it)->m_fadingSamples == 0)
                {
                  // set variables being polled via stream interface
                  std::unique_lock lock((*it)->m_streamLock);
                  (*it)->m_streamFading = false;
                }
              }

              // volume for stream
              float volume = (*it)->m_volume * (*it)->m_rgain;
              if (runLimiter)
                volume *= (*it)->m_limiter.Run((float**)mix->pkt->data, mix->pkt->config.channels, i*nb_floats, mix->pkt->planes > 1);

              for(int j=0; j<out->pkt->planes && j<mix->pkt->planes; j++)
              {
                float *dst = (float*)out->pkt->data[j]+i*nb_floats;
                float *src = (float*)mix->pkt->data[j]+i*nb_floats;
#if defined(HAVE_SSE) && defined(__SSE__)
                CAEUtil::SSEMulAddArray(dst, src, volume, nb_floats);
                for (int k = 0; k < nb_floats; ++k)
                {
                  if (fabs(dst[k]) > 1.0f)
                  {
                    needClamp = true;
                    break;
                  }
                }
#else
                for (int k = 0; k < nb_floats; ++k)
                {
                  dst[k] += src[k] * volume;
                  if (fabs(dst[k]) > 1.0f)
                    needClamp = true;
                }
#endif
              }
            }
            if (m_mode == MODE_PCM && frames < mix->pkt->nb_samples)
              KeepMixTail(*mix, frames);
            else
            {
              queue.pop_front();
              mix->Return();
            }
          }
          busy = true;
        }
      }// for

      // finally clamp samples
      if (out && needClamp)
      {
        int nb_floats = out->pkt->nb_samples * out->pkt->config.channels / out->pkt->planes;
        for (int i=0; i<out->pkt->planes; i++)
        {
          CAEUtil::ClampArray((float*)out->pkt->data[i], nb_floats);
        }
      }

      // Hades: what the chain still has goes out with a silent buffer: before anything new, and
      // after the end of the program
      if (chain == ChainInput::NONE && (starves || ChainTails()))
      {
        chain = ChainInput::TAIL;
        if (starves && !m_chainDry)
          m_chainDry = m_chain.Latency();
      }
      if (!out && (chain == ChainInput::HELD || chain == ChainInput::TAIL) && m_silenceBuffers)
      {
        out = m_silenceBuffers->GetFreeBuffer();
        if (out)
        {
          for (int i = 0; i < out->pkt->planes; ++i)
            std::memset(out->pkt->data[i], 0, out->pkt->linesize);
          out->pkt->nb_samples = out->pkt->max_nb_samples;
          // (a little at a time: its next sound can still come)
          if (starves)
            out->pkt->nb_samples =
                std::min(out->pkt->nb_samples, out->pkt->config.sample_rate / 100);
        }
      }

      // process output buffer, gui sounds, encode, viz
      if (out)
      {
        // viz
        // (Hades: it has seen what the chain held)
        if (chain != ChainInput::HELD)
        {
          std::unique_lock lock(m_vizLock);
          if (!m_audioCallback.empty() && !m_streams.empty())
          {
            if (!m_vizInitialized || !m_vizBuffers)
            {
              Configure();
              for (auto& it : m_audioCallback)
                it->OnInitialize(2, m_vizBuffers->m_format.m_sampleRate, 32);
              m_vizInitialized = true;
            }

            if (!m_vizBuffersInput->m_freeSamples.empty())
            {
              // copy the samples into the viz input buffer
              CSampleBuffer *viz = m_vizBuffersInput->GetFreeBuffer();
              int samples = out->pkt->nb_samples;
              int bytes = samples * out->pkt->config.channels / out->pkt->planes * out->pkt->bytes_per_sample;
              for(int i= 0; i < out->pkt->planes; i++)
              {
                memcpy(viz->pkt->data[i], out->pkt->data[i], bytes);
              }
              viz->pkt->nb_samples = samples;
              m_vizBuffers->m_inputSamples.push_back(viz);
            }
            else
              CLog::Log(LOGWARNING, "ActiveAE::{} - viz ran out of free buffers", __FUNCTION__);
            AEDelayStatus status;
            m_stats.GetDelay(status);
            int64_t now = std::chrono::duration_cast<std::chrono::milliseconds>(
                              std::chrono::steady_clock::now().time_since_epoch())
                              .count();
            const double timestamp = now + status.GetDelay() * 1000;
            busy |= m_vizBuffers->ResampleBuffers(timestamp);
            while(!m_vizBuffers->m_outputSamples.empty())
            {
              CSampleBuffer *buf = m_vizBuffers->m_outputSamples.front();
              if (buf->timestamp && now < *buf->timestamp)
                break;
              else
              {
                unsigned int samples = static_cast<unsigned int>(buf->pkt->nb_samples) *
                                       buf->pkt->config.channels / buf->pkt->planes;
                for (auto& it : m_audioCallback)
                  it->OnAudioData((float*)(buf->pkt->data[0]), samples);
                buf->Return();
                m_vizBuffers->m_outputSamples.pop_front();
              }
            }
          }
          else if (m_vizBuffers)
            m_vizBuffers->Flush();
        }

        // Hades: what the user does to the sound (nothing by default) is for the program alone
        RunChain(out, chain, programFrames, silent);
        if (out && silent)
          for (int i = 0; i < out->pkt->planes; ++i)
            std::memset(out->pkt->data[i], 0, out->pkt->linesize);
        busy = true;
      }
      if (out)
      {
        // mix gui sounds
        MixSounds(*(out->pkt));
        if (!m_sinkHasVolume || m_muted)
          Deamplify(*(out->pkt));

        if (m_mode == MODE_TRANSCODE && m_encoder)
        {
          CSampleBuffer *buf = nullptr;
          if (out->pkt->nb_samples)
          {
            buf = m_encoderBuffers->GetFreeBuffer();
            buf->pkt->nb_samples = m_encoder->Encode(out->pkt->data[0], out->pkt->planes*out->pkt->linesize,
                                                     buf->pkt->data[0], buf->pkt->planes*buf->pkt->linesize);

            // set pts of last sample
            buf->pkt_start_offset = buf->pkt->nb_samples;
            buf->timestamp = out->timestamp;
          }

          out->Return();
          out = buf;
        }
        busy = true;
      }

      // update stats
      if(out)
      {
        int samples = (m_mode == MODE_TRANSCODE) ? 1 : out->pkt->nb_samples;
        // (Hades: in one step with what the chain has of them, or a player that asks meanwhile would
        // count them in both, or in none)
        m_stats.AddSamples(samples, m_streams, 0.0, ChainDelay());
        m_sinkBuffers->m_inputSamples.push_back(out);
      }
    }
    // pass through
    else
    {
      std::list<CActiveAEStream*>::iterator it;
      CSampleBuffer *buffer;
      for (it = m_streams.begin(); it != m_streams.end(); ++it)
      {
        if (!(*it)->m_processingBuffers->m_outputSamples.empty() && !(*it)->m_paused)
        {
          (*it)->m_started = true;
          buffer = SyncStream(*it).replacement;
          m_stats.UpdateStream(*it);
          if (!buffer)
          {
            // Hades: the stream waits for a pause to come back from the sink (SyncStream())
            if ((*it)->m_rawSilenceWait)
              continue;
            buffer = (*it)->m_processingBuffers->m_outputSamples.front();
            (*it)->m_processingBuffers->m_outputSamples.pop_front();
          }
          // Hades: a packet left out for the sync (SyncStream()) holds nothing: counted as a frame
          // of the stream until the sink has it, it hid its own correction from the measurements
          // meanwhile, and a correction went on past the error (CActiveAESink::OutputSamples() does
          // not count it either)
          const bool counted{buffer->pkt->nb_samples > 0 || buffer->pkt->pause_burst_ms > 0};
          m_stats.AddSamples(counted ? 1 : 0, m_streams,
                             ShortBy(*buffer->pkt, (*it)->m_format.m_streamInfo.GetDuration()));
          m_sinkBuffers->m_inputSamples.push_back(buffer);
        }
      }
    }
  }

  // serve sink buffers
  busy |= m_sinkBuffers->ResampleBuffers();
  while(!m_sinkBuffers->m_outputSamples.empty())
  {
    CSampleBuffer *out = NULL;
    out = m_sinkBuffers->m_outputSamples.front();
    m_sinkBuffers->m_outputSamples.pop_front();
    m_sink.m_dataPort.SendOutMessage(CSinkDataProtocol::SAMPLE,
        &out, sizeof(CSampleBuffer*));
    busy = true;
  }

  return busy;
}

bool CActiveAE::HasWork()
{
  if (!m_sounds_playing.empty())
    return true;
  if (!m_sinkBuffers->m_inputSamples.empty())
    return true;
  if (!m_sinkBuffers->m_outputSamples.empty())
    return true;

  std::list<CActiveAEStream*>::iterator it;
  for (it = m_streams.begin(); it != m_streams.end(); ++it)
  {
    if (!(*it)->m_processingBuffers->HasWork())
      return true;
    if (!(*it)->m_processingSamples.empty())
      return true;
  }

  return ChainTails(); // (Hades)
}

// Hades: sound that a change of the room correction left before what comes next, for the program
// that plays. A pause keeps it.
// (Not a few frames for an output that has nothing. It would be at the end of them before the next
// ones came, and put silence of its own there: they go out together.)
bool CActiveAE::ChainHolds() const
{
  if (m_mode != MODE_PCM || m_chain.Surplus() == 0 ||
      (m_chainShort && std::chrono::steady_clock::now() - m_chainFed < CHAIN_DRY))
    return false;
  bool plays = false;
  for (const CActiveAEStream* stream : m_streams)
  {
    if (stream->m_paused || !stream->m_started || !stream->m_processingBuffers)
      continue;
    if (!stream->GoesOn())
      return false;
    plays = true;
  }
  return plays;
}

// Hades: a stream that plays has run dry, and the sink is about to put silence after what it has. The
// sound that is still in the chain goes out first, as it would have without a filter that keeps it.
// (Not where a filter still has to take sound in: none would come out for the silence that goes in,
// and all of that would be heard before what the stream gives next.)
bool CActiveAE::ChainStarves()
{
  if (m_mode != MODE_PCM || (m_chain.Rest() == 0 && ChainFrames() == 0) ||
      m_chain.Needs() > 0 || m_stats.GetWaterLevel() >= CHAIN_LOW ||
      std::chrono::steady_clock::now() - m_chainFed < CHAIN_DRY)
    return false;
  bool plays = false;
  for (const CActiveAEStream* stream : m_streams)
  {
    if (stream->m_paused || !stream->m_started || !stream->m_processingBuffers)
      continue;
    if (!stream->GoesOn() || stream->m_placeResume || stream->m_unheard ||
        stream->m_syncState == CAESyncInfo::AESyncState::SYNC_START ||
        !stream->m_processingBuffers->m_inputSamples.empty() ||
        !stream->m_processingBuffers->m_outputSamples.empty())
      return false;
    plays = true;
  }
  return plays;
}

// Hades: every program is at its end. One that is paused, or late with its sound, is not. A stream
// that is about to start goes on right after the last one if it can (albums without gaps): only one
// that takes its time does not hold back the end of the other.
bool CActiveAE::ChainEnded() const
{
  const bool waited = std::chrono::steady_clock::now() - m_chainFed > CHAIN_WAIT;
  return std::none_of(m_streams.begin(), m_streams.end(),
                      [waited](CActiveAEStream* stream)
                      {
                        if (stream->IsDrained())
                          return false;
                        return stream->m_started ||
                               (!stream->m_paused && stream->m_processingBuffers &&
                                (!waited || !stream->m_processingBuffers->m_outputSamples.empty()));
                      });
}

// Hades: the end of a program is still in the chain, and nothing comes to push it out.
bool CActiveAE::ChainTails() const
{
  return m_mode == MODE_PCM && m_chain.Rest() > 0 && ChainEnded();
}

void CActiveAE::UpdateChain()
{
  m_chain.Exchange(std::any_of(m_streams.begin(), m_streams.end(),
                               [](const auto* stream) { return stream->m_started; }));
  m_stats.SetChainDelay(ChainDelay());
}

// Hades: of the program, in the chain. The silence that goes in where it has run dry is none of it.
size_t CActiveAE::ChainFrames() const
{
  return m_chainDry.value_or(m_chain.Latency());
}

double CActiveAE::ChainDelay() const
{
  return m_internalFormat.m_sampleRate > 0
             ? static_cast<double>(ChainFrames()) / m_internalFormat.m_sampleRate
             : 0.0;
}

// Hades: what comes next is a start for the chain, with nothing of before.
void CActiveAE::RestartChain()
{
  m_chain.Discontinuity();
  m_chainDry.reset();
  m_stats.SetChainDelay(ChainDelay());
}

// Hades: nothing of the only stream has been heard yet, and a filter has its first sound, or needs it.
bool CActiveAE::AheadOfTheChain(const CActiveAEStream* stream) const
{
  return m_mode == MODE_PCM && stream->m_unheard && m_streams.size() == 1 && m_chain.Delays();
}

double CActiveAE::SkipChain(double ms)
{
  const double rate = m_internalFormat.m_sampleRate;
  const size_t frames =
      std::min(static_cast<size_t>(std::lround(ms / 1000 * rate)), ChainFrames());
  if (frames == 0)
    return 0;
  m_chain.Skip(frames);
  if (m_chainDry)
    *m_chainDry -= frames;
  m_stats.SetChainDelay(ChainDelay());
  return 1000.0 * static_cast<double>(frames) / rate;
}

void CActiveAE::RunChain(CSampleBuffer*& out, ChainInput input, int programFrames, bool silent)
{
  if (input == ChainInput::NONE)
    return;
  CSoundPacket& packet = *out->pkt;
  const std::span<float* const> planes(reinterpret_cast<float* const*>(packet.data),
                                       static_cast<size_t>(packet.planes));
  const size_t frames = packet.nb_samples;
  const float volume = m_muted ? 0.0f : m_sinkHasVolume ? 1.0f : m_volumeScaled;
  const auto fading = std::find_if(m_streams.begin(), m_streams.end(), [](const auto* stream)
                                   { return stream->m_chainFade.on && !stream->m_paused; });
  const size_t heard = std::min<size_t>(std::max(programFrames, 0), frames);
  size_t given = 0;
  if (input == ChainInput::START)
    m_chain.Take(planes, heard, frames);
  else if (input == ChainInput::HELD || (input == ChainInput::TAIL && m_chain.Surplus() > 0))
  {
    // (as LimitPauseFade(): nothing goes out after the end of a fade to a pause)
    size_t most = frames;
    if (fading != m_streams.end() && (*fading)->m_chainFade.pause)
      most = std::min(most, static_cast<size_t>((*fading)->m_chainFade.left));
    given = m_chain.Release(planes, most, volume);
  }
  else
  {
    if (input == ChainInput::PROGRAM)
      m_chainFed = std::chrono::steady_clock::now();
    // (what is left of the packet that completes what a filter needs can be a few frames)
    const size_t needs = m_chain.Needs();
    m_chainShort = input == ChainInput::PROGRAM && !silent && needs > frames / 2 &&
                   needs < frames && m_stats.GetWaterLevel() <= 0;
    if (m_chainShort)
      m_chain.Take(planes, heard, frames);
    else
      given = m_chain.Process(planes, heard, frames, volume);
  }
  if (input == ChainInput::TAIL)
  {
    if (m_chainDry)
      *m_chainDry -= std::min(given, *m_chainDry);
    // (all of it has been heard: what comes next is a start)
    if (m_chain.Rest() == 0 && m_chainDry.value_or(0) == 0)
      m_chain.Discontinuity();
  }
  packet.nb_samples = static_cast<int>(given);
  if (given == 0 && frames > 0)
  {
    // It took all of it in, for a filter that needs to know what comes next.
    out->Return();
    out = nullptr;
    m_stats.AddSamples(0, m_streams, 0.0, ChainDelay());
    return;
  }
  if (fading != m_streams.end())
    PlayChainFade(*fading, packet);
}

bool CActiveAE::StartChainFade(const MsgStreamFade& fade)
{
  CActiveAEStream* const stream = fade.stream;
  auto& behind = stream->m_chainFade;
  if (fade.pause)
  {
    // (the chain has one sound for all: not while another stream goes on)
    if (m_mode != MODE_PCM || stream->m_pClock || !stream->m_started || m_chain.Latency() == 0 ||
        std::any_of(m_streams.begin(), m_streams.end(),
                    [stream](const auto* other)
                    {
                      return other != stream && !other->m_paused && !other->m_fadeToPause &&
                             !other->m_chainFade.pause;
                    }))
      return false;
  }
  else if (!behind.on || fade.target != 1.0f)
    return false;
  behind.on = true;
  behind.pause = fade.pause;
  behind.base = behind.volume; // (one that has not ended goes on from where it is)
  behind.target = fade.target;
  behind.length = behind.left = static_cast<int>(static_cast<float>(m_internalFormat.m_sampleRate) *
                                                 static_cast<float>(fade.millis) / 1000.0f);
  return true;
}

void CActiveAE::PlayChainFade(CActiveAEStream* stream, CSoundPacket& packet)
{
  auto& fade = stream->m_chainFade;
  const bool planar = packet.planes > 1;
  const int channels = packet.config.channels;
  for (int i = 0; i < packet.nb_samples; ++i)
  {
    if (fade.left > 0)
      --fade.left;
    fade.volume = fade.target;
    if (fade.left > 0)
      fade.volume += static_cast<float>(fade.left) / static_cast<float>(fade.length) *
                     (fade.base - fade.target);
    for (int channel = 0; channel < channels; ++channel)
    {
      float* const samples = reinterpret_cast<float*>(packet.data[planar ? channel : 0]);
      samples[planar ? i : i * channels + channel] *= fade.volume;
    }
  }
  if (fade.left > 0)
    return;
  {
    // set variables being polled via stream interface
    std::unique_lock lock(stream->m_streamLock);
    stream->m_streamFading = false;
  }
  // After a pause it waits for the resume, which goes on from here.
  if (!fade.pause)
    fade = {};
}

bool CActiveAE::IsTrueHDPassthrough() const
{
  return m_mode == MODE_RAW &&
         m_sinkFormat.m_streamInfo.m_type == CAEStreamInfo::STREAM_TYPE_TRUEHD;
}

bool CActiveAE::IsSyncMeasuring() const
{
  // (a stream without a clock is never synced: SyncStream() leaves it as it is)
  return std::any_of(m_streams.begin(), m_streams.end(),
                     [](const CActiveAEStream* stream)
                     {
                       return !stream->m_paused && stream->m_pClock &&
                              (stream->m_syncState == CAESyncInfo::AESyncState::SYNC_START ||
                               stream->m_syncState == CAESyncInfo::AESyncState::SYNC_MUTE);
                     });
}

bool CActiveAE::PlacesStart(const CActiveAEStream* stream) const
{
  if (!stream->m_pClock)
    return false;
  // decoded sound, to the sample (PlacePcmStart()), with the setting; not when it is encoded
  // (MODE_TRANSCODE): its frames of 1536 samples are only put right whole
  // (Hades: and at a resume that found it run dry, always)
  if (m_mode == MODE_PCM)
    return m_settings.placeStart || stream->m_placeResume;
  if (m_mode != MODE_RAW)
    return false;
  // Passthrough always (1.3.1). Measured as Kodi has it, every packet of the stream went out as a
  // pause of its length while its error was averaged, at every start, seek and change of track:
  // the beginning was never heard (6 packets of TrueHD, 120 ms, at each start and seek of a
  // kodi.log of 1.3 on NVIDIA HDMI to a sound bar; 15 of TrueHD, 300 ms, and 9 of E-AC-3, 288 ms,
  // on the simulated device), and the stream then started 3 to 38 ms off the video, put right with
  // a pause or packets left out that cut the sound once more. Placed, the first packet goes out
  // where the video is, behind a pause as long as the error (or with the packets that would be late
  // left out), and none of the rest is lost. The measure relies on the delay that the output tells,
  // as the average does; the first average after it is logged ("measured after its correction").
  // (TrueHD too: its MAT frames carry the time of their first unit, and its error is scaled
  // as every error of TrueHD is in SyncStream())
  switch (stream->m_format.m_streamInfo.m_type)
  {
    case CAEStreamInfo::STREAM_TYPE_AC3:
    case CAEStreamInfo::STREAM_TYPE_EAC3:
    case CAEStreamInfo::STREAM_TYPE_DTS_512:
    case CAEStreamInfo::STREAM_TYPE_DTS_1024:
    case CAEStreamInfo::STREAM_TYPE_DTS_2048:
    case CAEStreamInfo::STREAM_TYPE_DTSHD_CORE:
    case CAEStreamInfo::STREAM_TYPE_DTSHD:
    case CAEStreamInfo::STREAM_TYPE_DTSHD_MA:
    case CAEStreamInfo::STREAM_TYPE_TRUEHD:
      return true;
    default:
      return false;
  }
}

namespace
{
// Hades: how many times a placed start reads the clock of the player at most (StartError())
constexpr int START_CLOCK_READS_MAX = 16;

// the delay that a status tells at a time of the host counter (AEDelayStatus::GetDelay() at that time)
double DelayAt(const AEDelayStatus& status, int64_t counter)
{
  double elapsed = 0;
  if (status.tick)
    elapsed = static_cast<double>(counter - status.tick) / CurrentHostFrequency();
  return status.delay - std::min(elapsed, status.maxcorrection);
}
} // namespace

std::optional<double> CActiveAE::StartError(CActiveAEStream* stream)
{
  // (as RunStages() measures each packet that it puts out)
  if (!stream->m_pClock || stream->m_processingBuffers->m_outputSamples.empty())
    return std::nullopt;
  const CSampleBuffer* buf = stream->m_processingBuffers->m_outputSamples.front();
  if (!buf->timestamp)
    return std::nullopt;
  const double speed = stream->GetSyncSpeed();
  const double pts = *buf->timestamp - static_cast<double>(buf->pkt_start_offset) * 1000 /
                                           buf->pkt->config.sample_rate * buf->mediaSpeed;
  // Hades: the delay of the output is a value at a time (AEDelayStatus), and the clock of the player
  // is read at its own: both are taken at the time that the clock was read, the middle of two
  // readings of the host counter around it. A start is placed from this one measure, not from an
  // average: a thread switched out between the delay and the clock (a third of a millisecond, in
  // 1 start of 100 placed 120 ms ahead with ThreadSanitizer on a loaded machine) made the measure
  // late by that much, and 16 frames were left out that were not late, the sound ahead by them for
  // the whole film. A read that took more than half a sample is taken again, a few times at most,
  // and the closest is used.
  // The delay is taken again with it: it is told down to nothing and no further, so one from before
  // a stop of the thread that is longer than what the device held then is no delay any more. After
  // a pause for lack of data the device holds little, and a stop of 120 ms there put passthrough
  // 20 ms and more off, with nothing after it that measures it again.
  const int64_t halfSample = CurrentHostFrequency() / (2 * buf->pkt->config.sample_rate);
  std::optional<double> error;
  int64_t closest = 0;
  for (int i = 0; i < START_CLOCK_READS_MAX; ++i)
  {
    const int64_t asked = CurrentHostCounter();
    // (no period of the sink's own silence goes before the packet after this measure)
    AEDelayStatus status;
    // (one that went out since the measure before this one is only in this one)
    if (m_stats.GetDelayHoldingSilence(status))
      error.reset();
    const int64_t before = CurrentHostCounter();
    const double clock = stream->m_pClock->GetClock();
    const int64_t after = CurrentHostCounter();
    if (!error || after - asked < closest)
    {
      closest = after - asked;
      error = pts - DelayAt(status, before + (after - before) / 2) * 1000 * speed - clock;
    }
    if (closest <= halfSample)
      break;
  }
  return error;
}

// Hades: decoded sound (PCM) placed at its start (audiooutput.hadesplacestart, off by default). As
// Kodi has it, the error is averaged over 100 ms while the first buffers go out, muted where the
// average so far is beyond the threshold or there is none yet (the first buffer always), and is
// then put right with a pause or with frames left out in the middle of the sound, or left to the
// player's clock when the sound is late. Placed, none of the stream goes out until it is in place:
// the buffer that is about to go out is measured as it goes, and has a pause before it as long as
// the error, or loses the frames that would be late, until a measure puts it within a sample of the
// video; every step is measured again, so the time that passes while the stream waits for its next
// buffer counts. Late by more than the player's clock lets pass (maxpassthroughoffsyncduration,
// 50 ms) and up to MAX_LATE_START_MS, it is left to that clock at once, as after the average; late
// by less, that clock would not move, and the frames are left out. A stopped output is started
// first with 1 ms of silence, and the stream waits until the sink writes: until then the time that
// it takes to open the device is not known (CEngineStats::SinkRunning()).
CSampleBuffer* CActiveAE::PlacePcmStart(CActiveAEStream* stream)
{
  // (a measure taken before, whose packet did not go out, holds nothing: StartError())
  m_stats.ReleaseSilence();
  const auto now = std::chrono::steady_clock::now();
  const auto took = [&]
  {
    return std::chrono::duration_cast<std::chrono::milliseconds>(now - stream->m_rawAdjustSince)
        .count();
  };
  const auto giveUp = [&](const char* why)
  {
    m_stats.ReleaseSilence();
    stream->m_placingPcm = false;
    stream->m_placeResume = false;
    stream->m_syncState = CAESyncInfo::AESyncState::SYNC_MUTE;
    stream->m_syncError.Flush(100ms);
    CLog::Log(LOGWARNING,
              "ActiveAE::SyncStream - the PCM stream is not placed at its start ({} in {} ms): "
              "its sync is averaged as Kodi has it",
              why, took());
  };
  const auto inPlace = [&](double error, bool leftToTheClock)
  {
    stream->m_placingPcm = false;
    stream->m_placeResume = false;
    stream->m_syncState = CAESyncInfo::AESyncState::SYNC_INSYNC;
    stream->m_syncError.Flush(1000ms);
    stream->m_resampleIntegral = 0;
    stream->m_processingBuffers->SetRR(
        stream->m_resampleMode ? stream->CalcResampleRatio(0.0) : 1.0, m_settings.atempoThreshold);
    if (leftToTheClock)
    {
      // (reported to the player at once, as after the average)
      stream->m_syncError.Correction(error);
      stream->m_startHandedOver = true;
    }
    else
      stream->m_rawLandedAt = error;
    CLog::Log(LOGINFO,
              "ActiveAE::SyncStream - the PCM stream is placed at its start after {} ms: {:.3f} ms "
              "of pauses, {} frames left out; its first sample goes out {:+.3f} ms against the "
              "video (positive: the sound ahead){}",
              took(), stream->m_rawPauseMs, stream->m_rawDropped, error,
              leftToTheClock ? ", left to the clock of the video, which moves to it" : "");
  };

  std::chrono::steady_clock::time_point startedAt;
  if (!m_stats.SinkRunning(startedAt))
  {
    if (now - stream->m_rawAdjustSince > PCM_PLACE_WAIT_MAX)
    {
      giveUp("the output did not start");
      return nullptr;
    }
    if (!stream->m_placingStartedOutput && m_silenceBuffers)
    {
      if (CSampleBuffer* silence = m_silenceBuffers->GetFreeBuffer())
      {
        stream->m_placingStartedOutput = true;
        silence->pkt->nb_samples =
            std::min(silence->pkt->max_nb_samples,
                     std::max(1, static_cast<int>(silence->pkt->config.sample_rate / 1000)));
        silence->pkt->pause_burst_ms = 0;
        for (int i = 0; i < silence->pkt->planes; i++)
          memset(silence->pkt->data[i], 0, silence->pkt->linesize);
        stream->m_rawPauseMs +=
            static_cast<double>(silence->pkt->nb_samples) * 1000 / silence->pkt->config.sample_rate;
        return silence;
      }
    }
    // (Hades: the chain takes in what it needs meanwhile)
    stream->m_rawSilenceWait = m_chain.Needs() == 0;
    return nullptr;
  }
  // Hades: a filter needs sound of after the one that comes out. It goes in first, and the start is
  // measured and placed with all of it at hand: what goes before it goes round the chain.
  if (m_chain.Needs() > 0)
    return nullptr;

  const std::optional<double> measured = StartError(stream);
  if (!measured)
  {
    giveUp("its sound has no time");
    return nullptr;
  }
  const double error = *measured;
  CSampleBuffer* buf = stream->m_processingBuffers->m_outputSamples.front();
  // (the error is media time: the clock runs by pauseMs while a frame of a pause plays, and a frame
  // of the stream covers frameMs of it)
  const double sampleMs = 1000.0 / buf->pkt->config.sample_rate;
  const double pauseMs = sampleMs * stream->GetSyncSpeed();
  const double frameMs = sampleMs * buf->mediaSpeed;
  if (fabs(error) < (error > 0 ? pauseMs : frameMs))
  {
    inPlace(error, false);
    return nullptr;
  }

  if (error > 0)
  {
    CSampleBuffer* silence = m_silenceBuffers ? m_silenceBuffers->GetFreeBuffer() : nullptr;
    if (!silence)
    {
      if (now - stream->m_rawAdjustSince > PCM_PLACE_WAIT_MAX)
        giveUp("no pause came back from the sink");
      else
      {
        m_stats.ReleaseSilence();
        stream->m_rawSilenceWait = true;
      }
      return nullptr;
    }
    // (the error is a sample or more: one frame at least)
    silence->pkt->nb_samples =
        std::min(silence->pkt->max_nb_samples, std::max(1, static_cast<int>(error / pauseMs)));
    silence->pkt->pause_burst_ms = 0;
    for (int i = 0; i < silence->pkt->planes; i++)
      memset(silence->pkt->data[i], 0, silence->pkt->linesize);
    stream->m_rawPauseMs += silence->pkt->nb_samples * sampleMs;
    return silence;
  }

  const auto component = CServiceBroker::GetSettingsComponent();
  const auto advanced = component ? component->GetAdvancedSettings() : nullptr;
  const double playerMoves = advanced ? advanced->m_maxPassthroughOffSyncDuration : 50.0;
  // (not at the resume of a stream that had run dry: the picture has shown what that sound went
  // with, and it does not go back for it)
  if (!stream->m_resampleMode && !stream->m_placeResume && -error > playerMoves &&
      -error <= MAX_LATE_START_MS)
  {
    inPlace(error, true);
    return nullptr;
  }

  // the frames that would be late are left out, before any of the stream sounds
  // (Hades: first those that a filter has)
  if (m_chain.Latency() > 0)
  {
    const double skipped = SkipChain(-error / frameMs * sampleMs) / sampleMs;
    stream->m_rawDropped += static_cast<int>(std::lround(skipped));
    if (m_chain.Needs() == 0)
      inPlace(error + skipped * frameMs, false);
    else
      m_stats.ReleaseSilence();
    return nullptr;
  }
  const int frames = static_cast<int>(std::lround(-error / frameMs));
  if (frames < buf->pkt->nb_samples)
  {
    ConsumeFrames(*buf, frames);
    stream->m_rawDropped += frames;
    // (what is left of it goes out now, measured)
    inPlace(error + frames * frameMs, false);
    return nullptr;
  }
  // A whole buffer is left out without going to the sink: an empty one makes it write a period of
  // its own silence (CActiveAESink, S_TOP_CONFIGURED_PLAY), which would put the sound later still.
  // The next one is measured as it comes.
  stream->m_rawDropped += buf->pkt->nb_samples;
  stream->m_processingBuffers->m_outputSamples.pop_front();
  buf->Return();
  if (stream->m_processingBuffers->m_outputSamples.empty())
  {
    m_stats.ReleaseSilence();
    stream->m_rawSilenceWait = true;
    return nullptr;
  }
  return PlacePcmStart(stream);
}

CActiveAE::SyncResult CActiveAE::SyncStream(CActiveAEStream* stream)
{
  SyncResult sync;
  stream->m_rawSilenceWait = false; // (Hades)
  bool placeNow{false}; // (Hades)

  if (!stream->m_pClock)
    return sync;

  // Follow a change of the clock's speed, eg. of the tempo, right away rather than at the next
  // error check, audio would play at the old speed until then
  if (stream->m_resampleMode && stream->m_syncState == CAESyncInfo::AESyncState::SYNC_INSYNC &&
      fabs(stream->GetForwardClockSpeed() / stream->m_clockSpeed - 1.0) > 0.01)
  {
    stream->m_resampleIntegral = 0;
    stream->m_processingBuffers->SetRR(stream->CalcResampleRatio(0.0), m_settings.atempoThreshold);
    stream->m_syncError.SetErrorInterval(100ms);
  }

  if (stream->m_syncState == CAESyncInfo::AESyncState::SYNC_START)
  {
    // No time in the queue yet. Pass this frame through and place the
    // first timed one when it arrives, even on a stream with sparse PTS.
    if (IsTrueHDPassthrough() &&
        !stream->m_processingBuffers->m_outputSamples.front()->timestamp)
      return {};

    stream->m_syncState = CAESyncInfo::AESyncState::SYNC_MUTE;
    stream->m_syncError.Flush(100ms);
    stream->m_resampleIntegral = 0;
    stream->m_processingBuffers->SetRR(
        stream->m_resampleMode ? stream->CalcResampleRatio(0.0) : 1.0, m_settings.atempoThreshold);
    stream->m_startHandedOver = false;
    stream->m_rawMuted = 0; // (Hades)
    stream->m_rawLandedAt.reset(); // (Hades)
    stream->m_placingPcm = false; // (Hades)
    stream->m_unheard = true; // (Hades)
    CLog::Log(LOGDEBUG,"ActiveAE - start sync of audio stream");
    placeNow = PlacesStart(stream); // (Hades: below)
    stream->m_placeResume &= placeNow; // (Hades)
    // Hades: decoded sound (PCM) placed at its start (PlacePcmStart())
    if (placeNow && m_mode == MODE_PCM)
    {
      placeNow = false;
      stream->m_placingPcm = true;
      stream->m_placingStartedOutput = false;
      stream->m_syncState = CAESyncInfo::AESyncState::SYNC_ADJUST;
      stream->m_rawAdjustSince = std::chrono::steady_clock::now();
      stream->m_rawPauseMs = 0;
      stream->m_rawDropped = 0;
    }
  }

  if (stream->m_placingPcm) // (Hades)
    return {PlacePcmStart(stream), false, true};

  double error;
  double threshold = 100;
  // The error measured at the start of a stream is adjusted whatever the clock speed is.
  double startThreshold = threshold;
  if (stream->m_resampleMode)
  {
    threshold *= 2;
    startThreshold = threshold;
    if (stream->m_pClock)
    {
      double clockspeed = stream->m_pClock->GetClockSpeed();
      if (clockspeed >= 1.05 || clockspeed <= 0.95)
        threshold *= 5;
    }
  }

  // Hades: the errors of TrueHD passthrough are measured scaled down (RunStages()), and the
  // thresholds of the decisions below are compared with them as they are. A correction is real
  // time: a pause is as long as the error unscaled, and each correction counts scaled down.
  const double scale{IsTrueHDPassthrough() ? TRUEHD_SYNC_ERROR_SCALE : 1.0};

  std::chrono::milliseconds timeout = (stream->m_syncState != CAESyncInfo::AESyncState::SYNC_INSYNC)
                                          ? 100ms
                                          : stream->GetErrorInterval();
  bool newerror = stream->m_syncError.Get(error, timeout);

  if (newerror && stream->m_startHandedOver)
  {
    // Mostly averaged before the player moved its clock to the audio, so neither acted upon nor
    // reported.
    stream->m_startHandedOver = false;
    stream->m_syncError.Flush(timeout);
    newerror = false;
    CLog::Log(LOGDEBUG, "ActiveAE::SyncStream - average error {:f} dropped", error);
  }

  // Without resampling, the player moves its clock to the audio once the error exceeds its own
  // limit, but not below it. Audio starting late is therefore left to the player, as skipping it
  // would lose the start of the audio. Not in passthrough, which is muted while the error is
  // measured anyway, so the error is adjusted here.
  const bool clockFollowsAudio{!stream->m_resampleMode && m_mode != MODE_RAW};
  const auto keepAudible = [&](double syncError)
  {
    return fabs(syncError) <= startThreshold ||
           (clockFollowsAudio && syncError < 0 && -syncError <= MAX_LATE_START_MS);
  };

  // Hades: where a correction of a passthrough stream lands (ActiveAESyncLanding.h): within a
  // millisecond of the video, ahead or behind: a pause is as long as the error, and behind, packets
  // are left out until the stream is no longer behind, the pause then taking what that left ahead
  // (RawLeaveOut()). Up to 1.2.3 it stopped at 30 ms either way, and the stream kept that offset,
  // different for each start, seek and resume, until the next correction (at 100 ms); the 1.2.3 test
  // builds kept up to half a packet behind (TrueHD 10 ms, E-AC-3 16 ms, DTS 5 ms) for the whole film.
  // Decoded sound stops at 30 ms as ever, or at one where a filter delays it: a start is further off
  // with one, and a pause is no longer than a buffer.
  const auto landed = [&](double e)
  {
    if (m_mode != MODE_RAW)
      return fabs(e) < (m_chain.Delays() ? 1 : 30 * scale);
    return AE::SYNC::RawLanded(e, scale);
  };

  // Hades: the first average of a passthrough stream that resumed in sync from a pause
  // (ResumeRawStream()) is said, and held to 10 ms (the noise of the average) rather than to the
  // threshold: a resume that the reckoning got wrong is put back once, late or ahead (the player's
  // clock does not follow passthrough sound, see clockFollowsAudio above).
  // Hades: the first average after a correction of a passthrough stream landed, measured, against
  // where its reckoning put it (the packets left out and the pauses counted): said once, so that
  // kodi.log shows where the sound really is (nothing is done for it here)
  if (newerror && stream->m_rawLandedAt &&
      stream->m_syncState == CAESyncInfo::AESyncState::SYNC_INSYNC)
  {
    // (and a PCM stream placed at its start, PlacePcmStart())
    CLog::Log(LOGINFO,
              "ActiveAE::SyncStream - the {} measured after its correction: {:+.{}f} ms against "
              "the video (reckoned at {:+.{}f} ms; positive: the sound ahead)",
              m_mode == MODE_RAW ? StringUtils::Format("passthrough stream ({})",
                                                       CAEUtil::StreamTypeToStr(
                                                           stream->m_format.m_streamInfo.m_type))
                                 : std::string("PCM stream"),
              error / scale, m_mode == MODE_RAW ? 1 : 3, *stream->m_rawLandedAt,
              m_mode == MODE_RAW ? 0 : 3);
    stream->m_rawLandedAt.reset();
  }

  // Hades: a passthrough stream placed at its start (always since 1.3.1: PlacesStart()). As Kodi
  // has it, the error is averaged first (100 ms and more) while every packet of
  // the stream goes out as a pause of its length, and then corrected: the sound of those packets
  // is lost (9 packets of AC-3, 288 ms, on the simulated device). Placed, the packet that is about
  // to go out is measured against the clock of the video as it goes, and the correction starts
  // from that: a pause as long as the error before it, or the packets that would be late left out,
  // and none of the rest is lost. It holds where the delay that the output tells is right, which
  // one measure, not an average, relies on: the log line "measured after its correction" says
  // where the sound landed. An error of more than twice the threshold is measured again as Kodi
  // has it (below, when it lands).
  if (placeNow)
  {
    stream->m_placeResume = false;
    if (const std::optional<double> start = StartError(stream))
    {
      // (scaled, as every error of TrueHD is compared here; a pause is as long as it unscaled)
      error = *start * scale;
      stream->m_syncState = CAESyncInfo::AESyncState::SYNC_ADJUST;
      stream->m_syncError.Flush(100ms);
      stream->m_syncError.Correction(error);
      stream->m_lastSyncError = error;
      stream->m_rawAdjusting = true;
      stream->m_rawAdjustSince = std::chrono::steady_clock::now();
      stream->m_rawPauseMs = 0;
      stream->m_rawDropped = 0;
      stream->m_rawSilenceWaits = 0;
      stream->m_rawSilenceWaitSince.reset();
      stream->m_rawSilenceGaveUp = false;
      CLog::Log(LOGINFO,
                "ActiveAE::SyncStream - the passthrough stream ({}) is placed at its start: "
                "{:+.2f} ms against the video as its first packet goes out (positive: the sound "
                "ahead), put right with {}",
                CAEUtil::StreamTypeToStr(stream->m_format.m_streamInfo.m_type), error / scale,
                landed(error) ? "nothing" : (error > 0 ? "a pause" : "packets left out"));
    }
  }

  bool resumeOff{false};
  if (newerror && stream->m_rawResumeCheck &&
      stream->m_syncState == CAESyncInfo::AESyncState::SYNC_INSYNC)
  {
    stream->m_rawResumeCheck = false;
    resumeOff = fabs(error) >= AE::SYNC::RAW_RESUME_CHECK_MS * scale;
    CLog::Log(LOGINFO,
              "ActiveAE::SyncStream - the passthrough stream ({}) that resumed from a pause is "
              "{:.0f} ms {} the video{}",
              CAEUtil::StreamTypeToStr(stream->m_format.m_streamInfo.m_type), fabs(error) / scale,
              error > 0 ? "ahead of" : "behind",
              resumeOff ? StringUtils::Format(", {:.0f} ms or more: it is put back",
                                              AE::SYNC::RAW_RESUME_CHECK_MS)
                        : std::string());
  }

  if (newerror && (fabs(error) > threshold || resumeOff) &&
      stream->m_syncState == CAESyncInfo::AESyncState::SYNC_INSYNC)
  {
    stream->m_syncState = CAESyncInfo::AESyncState::SYNC_ADJUST;
    stream->m_resampleIntegral = 0;
    stream->m_processingBuffers->SetRR(
        stream->m_resampleMode ? stream->CalcResampleRatio(0.0) : 1.0, m_settings.atempoThreshold);
    stream->m_lastSyncError = error;
    CLog::Log(LOGDEBUG, "ActiveAE::SyncStream - average error {:f} above threshold of {:f}", error,
              threshold);
    // Hades: a passthrough stream can only be put back in sync by pauses (silence) or by leaving
    // packets out: each one cuts out the sound, which is told without debug logging
    if (m_mode == MODE_RAW)
    {
      stream->m_rawAdjusting = true;
      stream->m_rawAdjustSince = std::chrono::steady_clock::now();
      stream->m_rawPauseMs = 0;
      stream->m_rawDropped = 0;
      stream->m_rawSilenceWaits = 0;
      stream->m_rawSilenceWaitSince.reset();
      stream->m_rawSilenceGaveUp = false;
      CLog::Log(LOGINFO,
                "ActiveAE::SyncStream - the passthrough stream ({}) is {:.0f} ms {} the video, "
                "more than the {:.0f} ms allowed: it is put back with {}, each a cut in the sound",
                CAEUtil::StreamTypeToStr(stream->m_format.m_streamInfo.m_type), fabs(error) / scale,
                error > 0 ? "ahead of" : "behind",
                (fabs(error) > threshold ? threshold : AE::SYNC::RAW_RESUME_CHECK_MS * scale) / scale,
                error > 0 ? "pauses" : "packets left out");
    }
  }
  else if (newerror && stream->m_syncState == CAESyncInfo::AESyncState::SYNC_MUTE)
  {
    // Hades: what the measure of a passthrough stream took of its sound (RunStages() holds TrueHD
    // to the water level meanwhile)
    if (m_mode == MODE_RAW)
      CLog::Log(LOGINFO,
                "ActiveAE::SyncStream - the sync of the passthrough stream ({}) is measured: {} of "
                "its packets ({:.0f} ms of its sound) went out as pauses meanwhile",
                CAEUtil::StreamTypeToStr(stream->m_format.m_streamInfo.m_type), stream->m_rawMuted,
                stream->m_rawMuted * stream->m_format.m_streamInfo.GetDuration());
    // An early stream can be inside the player's clock tolerance. Handing it over would
    // leave it ahead and discard the next measurement even when the clock never moved.
    // Keep the sample adjustment for those starts. A resampler can correct either sign.
    if (m_mode != MODE_RAW && (stream->m_resampleMode || error < 0) && keepAudible(error))
    {
      // The clock or the resampler can take over without interrupting audible samples.
      stream->m_syncState = CAESyncInfo::AESyncState::SYNC_INSYNC;
      stream->m_syncError.Flush(1000ms);
      stream->m_resampleIntegral = 0;
      if (clockFollowsAudio)
      {
        // Reports the error to the player right away
        stream->m_syncError.Correction(error);
        stream->m_startHandedOver = true;
      }
      CLog::Log(LOGDEBUG, "ActiveAE::SyncStream - average error of {:f}, left to the {}", error,
                clockFollowsAudio ? "player's clock" : "resampler");
    }
    else
    {
      stream->m_syncState = CAESyncInfo::AESyncState::SYNC_ADJUST;
      stream->m_lastSyncError = error;
      CLog::Log(LOGDEBUG, "ActiveAE::SyncStream - average error of {:f}, start adjusting", error);
      // Hades: a passthrough stream that starts (or starts again) out of the landing band of the
      // correction is told as above, and when it is in sync
      if (m_mode == MODE_RAW)
      {
        stream->m_rawAdjusting = !landed(error);
        stream->m_rawAdjustSince = std::chrono::steady_clock::now();
        stream->m_rawPauseMs = 0;
        stream->m_rawDropped = 0;
        stream->m_rawSilenceWaits = 0;
        stream->m_rawSilenceWaitSince.reset();
        stream->m_rawSilenceGaveUp = false;
        if (stream->m_rawAdjusting)
          CLog::Log(LOGINFO,
                    "ActiveAE::SyncStream - the passthrough stream ({}) starts {:.0f} ms {} the "
                    "video: it is put back with {}",
                    CAEUtil::StreamTypeToStr(stream->m_format.m_streamInfo.m_type),
                    fabs(error) / scale, error > 0 ? "ahead of" : "behind",
                    error > 0 ? "pauses" : "packets left out");
      }
    }
  }

  // While the error is averaged, samples that will not be skipped stay audible. Not in passthrough,
  // where the correction that follows interrupts the bitstream the receiver just locked on to.
  double errorSoFar{0.0};
  const bool audible{m_mode != MODE_RAW && stream->m_syncError.GetSoFar(errorSoFar) &&
                     keepAudible(errorSoFar)};
  if (stream->m_syncState == CAESyncInfo::AESyncState::SYNC_MUTE && !audible)
  {
    CSampleBuffer *buf = stream->m_processingBuffers->m_outputSamples.front();
    if (m_mode == MODE_RAW)
    {
      buf->pkt->nb_samples = 0;
      buf->pkt->pause_burst_ms = stream->m_processingBuffers->m_inputFormat.m_streamInfo.GetDuration();
      stream->m_rawMuted++; // (Hades)
    }
    else
    {
      sync.silence = true;
    }
  }
  else if (stream->m_syncState == CAESyncInfo::AESyncState::SYNC_ADJUST)
  {
    // The error is media time. Silence holds audio back while the clock moves on at its speed,
    // skipped samples cover media at the speed they were produced at.
    const double speed = stream->GetSyncSpeed();
    // Hades: nobody has heard anything of it yet, and a filter has its first sound. That one is
    // put right too, instead of what comes after it.
    if (AheadOfTheChain(stream))
    {
      sync.before = true;
      if (error < 0)
      {
        const double skipped = SkipChain(-error / speed) * speed;
        stream->m_syncError.Correction(skipped);
        stream->m_syncError.MoveReadings(skipped);
        error += skipped;
      }
    }
    if (error > 0)
    {
      auto*& ret = sync.replacement;
      ret = m_silenceBuffers->GetFreeBuffer();
      if (ret)
      {
        stream->m_rawSilenceWaitSince.reset(); // (Hades)
        ret->pkt->nb_samples = 0;
        ret->pkt->pause_burst_ms = 0;
        int framesToDelay = error / speed / 1000 * ret->pkt->config.sample_rate;
        if (framesToDelay > ret->pkt->max_nb_samples)
          framesToDelay = ret->pkt->max_nb_samples;
        if (m_mode == MODE_TRANSCODE)
        {
          if (framesToDelay > (int) (m_encoderFormat.m_frames / 2))
            framesToDelay = m_encoderFormat.m_frames;
          else
            framesToDelay = 0;
        }
        ret->pkt->nb_samples = framesToDelay;
        if (m_mode == MODE_RAW)
        {
          ret->pkt->nb_samples = 0;
          ret->pkt->pause_burst_ms = error / scale;
          if (error / scale > stream->m_format.m_streamInfo.GetDuration())
            ret->pkt->pause_burst_ms = stream->m_format.m_streamInfo.GetDuration();

          stream->m_syncError.Correction(-ret->pkt->pause_burst_ms * scale);
          // Hades: the readings summed so far for the next average, taken before this silence went
          // out, are moved by it. That average comes 100 ms into the correction: it stood for what
          // was left of it, had half of the silence that had gone out by then in it, and that much
          // went out again (E-AC-3 500 ms ahead: 548 ms of pauses).
          stream->m_syncError.MoveReadings(-ret->pkt->pause_burst_ms * scale);
          error -= ret->pkt->pause_burst_ms * scale;
          stream->m_rawPauseMs += ret->pkt->pause_burst_ms; // (Hades)
        }
        else
        {
          // (Hades: in whole ms, as ever, so that nothing changes at normal speed; to the frame
          // where it lands within one)
          const int rate = ret->pkt->config.sample_rate;
          const double delayed =
              (m_chain.Delays() ? framesToDelay * 1000.0 / rate : framesToDelay * 1000 / rate) *
              speed;
          stream->m_syncError.Correction(-delayed);
          stream->m_syncError.MoveReadings(-delayed); // (Hades: as above)
          error -= delayed;
          for(int i=0; i<ret->pkt->planes; i++)
          {
            memset(ret->pkt->data[i], 0, ret->pkt->linesize);
          }
        }

        if ((ret->pkt->nb_samples == 0) && (ret->pkt->pause_burst_ms == 0))
        {
          ret->Return();
          ret = nullptr;
        }
      }
      else if (m_mode == MODE_RAW)
      {
        // Hades: every pause of the silence pool is in the sink. The packet in hand is not put out
        // in the middle of the pauses, which would cut the sound once more when they go on: the
        // stream waits for the sink to give a pause back (RETURNSAMPLE wakes the engine), for at
        // most about the length of the pool, and then goes on as Kodi has it.
        const auto now = std::chrono::steady_clock::now();
        if (!stream->m_rawSilenceWaitSince)
        {
          stream->m_rawSilenceWaitSince = now;
          if (stream->m_rawSilenceWaits++ == 0)
            CLog::Log(LOGINFO, "ActiveAE::SyncStream - every pause of the engine is in the sink: the "
                               "passthrough stream waits for one to come back, so that its sound "
                               "is not put in the middle of the pauses");
        }
        if (now - *stream->m_rawSilenceWaitSince <= RAW_SILENCE_WAIT_MAX)
          stream->m_rawSilenceWait = true;
        else if (!stream->m_rawSilenceGaveUp)
        {
          stream->m_rawSilenceGaveUp = true;
          CLog::Log(LOGWARNING,
                    "ActiveAE::SyncStream - no pause came back from the sink in {} ms: the "
                    "passthrough stream goes on in the middle of the pauses",
                    RAW_SILENCE_WAIT_MAX.count());
        }
      }
    }
    else
    {
      CSampleBuffer* buf = stream->m_processingBuffers->m_outputSamples.front();
      int framesToSkip = -error / buf->mediaSpeed / 1000 * buf->pkt->config.sample_rate;
      if (framesToSkip > buf->pkt->nb_samples)
        framesToSkip = buf->pkt->nb_samples;
      if (m_mode == MODE_TRANSCODE)
      {
        if (framesToSkip > (int) (m_encoderFormat.m_frames / 2))
          framesToSkip = buf->pkt->nb_samples;
        else
          framesToSkip = 0;
      }
      if (m_mode == MODE_RAW)
      {
        // (Hades: until it is no longer behind; a pause then takes what this leaves ahead)
        if (AE::SYNC::RawLeaveOut(error, scale))
        {
          stream->m_syncError.Correction(stream->m_format.m_streamInfo.GetDuration() * scale);
          // Hades: the readings summed so far for the next average were taken before the packet was
          // left out, which moves the error by exactly its frame: they are moved too, or a run of
          // packets left out at once brings the error from before them back and goes past it.
          stream->m_syncError.MoveReadings(stream->m_format.m_streamInfo.GetDuration() * scale);
          error += stream->m_format.m_streamInfo.GetDuration() * scale;
          buf->pkt->nb_samples = 0;
          stream->m_rawDropped++; // (Hades)
        }
      }
      else
      {
        ConsumeFrames(*buf, framesToSkip);
        const double skipped =
            framesToSkip * 1000.0 / buf->pkt->config.sample_rate * buf->mediaSpeed;
        stream->m_syncError.Correction(skipped);
        stream->m_syncError.MoveReadings(skipped); // (Hades: as with packets left out)
        error += skipped;
      }
    }

    // (Hades: 30 ms of real time, scaled as the error is; a passthrough stream as close as its sound
    // can be put: landed above)
    if (landed(error))
    {
      // Hades: what the correction of a passthrough stream took
      if (stream->m_rawAdjusting)
      {
        stream->m_rawAdjusting = false;
        stream->m_rawLandedAt = error / scale;
        CLog::Log(LOGINFO,
                  "ActiveAE::SyncStream - the passthrough stream is in sync with the video again "
                  "after {} ms: {:.0f} ms of pauses, {} packets left out, {:+.0f} ms off{}",
                  std::chrono::duration_cast<std::chrono::milliseconds>(
                      std::chrono::steady_clock::now() - stream->m_rawAdjustSince)
                      .count(),
                  stream->m_rawPauseMs, stream->m_rawDropped, error / scale,
                  stream->m_rawSilenceWaits
                      ? StringUtils::Format(", {} wait(s) for a pause to come back from the sink",
                                            stream->m_rawSilenceWaits)
                      : std::string());
      }
      if (stream->m_lastSyncError > threshold * 2)
      {
        stream->m_syncState = CAESyncInfo::AESyncState::SYNC_MUTE;
        stream->m_syncError.Flush(100ms);
        stream->m_rawMuted = 0; // (Hades)
        CLog::Log(LOGDEBUG, "ActiveAE::SyncStream - average error {:f}, last average error: {:f}",
                  error, stream->m_lastSyncError);
        stream->m_lastSyncError = error;
      }
      else
      {
        stream->m_syncState = CAESyncInfo::AESyncState::SYNC_INSYNC;
        stream->m_syncError.Flush(1000ms);
        stream->m_resampleIntegral = 0;
        // Start out at the clock's speed, a tempo would fall behind by the next check otherwise
        stream->m_processingBuffers->SetRR(stream->m_resampleMode ? stream->CalcResampleRatio(0.0)
                                                                  : 1.0,
                                           m_settings.atempoThreshold);
        CLog::Log(LOGDEBUG, "ActiveAE::SyncStream - average error {:f} below threshold of {:f}",
                  error, 30.0);
      }
    }

    return sync;
  }

  if (!newerror || stream->m_syncState != CAESyncInfo::AESyncState::SYNC_INSYNC)
    return sync;

  if (stream->m_resampleMode)
  {
    if (stream->m_processingBuffers)
    {
      stream->m_processingBuffers->SetRR(stream->CalcResampleRatio(error),
                                         m_settings.atempoThreshold, true);
    }
  }
  else if (stream->m_processingBuffers)
  {
    stream->m_processingBuffers->SetRR(1.0, m_settings.atempoThreshold);
  }

  stream->m_syncError.SetErrorInterval(stream->GetErrorInterval());

  return sync;
}

void CActiveAE::PlayContentSound(CActiveAESound* sound)
{
  // (Never: no sound but that of the video itself)
  if (m_settings.guisoundmode == AE_SOUND_OFF)
    return;

  // Passthrough goes out as the disc has it: there is no sound here to mix another one into.
  // Decoding it for a click of a menu would open the output again, twice, with the silence that
  // receivers make at each change. A player does the same with its mixing of the sounds of the disc
  // turned off, which is how it gives the bitstream as it is.
  if (m_mode == MODE_RAW)
  {
    if (!m_contentSoundRawTold)
    {
      m_contentSoundRawTold = true;
      CLog::Log(LOGINFO, "ActiveAE - the sounds of the menu of the disc are not played: its audio "
                         "goes out in passthrough, which nothing can be mixed into");
    }
    return;
  }

  // One at a time, the last: the one before goes in some milliseconds, not in a step
  const int fade = static_cast<int>(m_internalFormat.m_sampleRate / 200);
  std::erase_if(m_sounds_playing, [](const SoundState& state)
                { return state.sound->IsContent() && state.samples_played == 0; });
  for (SoundState& state : m_sounds_playing)
  {
    if (state.sound->IsContent() && !state.fading)
      state.fading = fade;
  }
  m_sounds_playing.push_back({sound, 0});
  m_extTimeout = 0ms;
  m_state = AE_TOP_CONFIGURED_PLAY;
}

bool CActiveAE::SoundsGoOutAlone()
{
  if (m_sounds_playing.empty())
    return false;
  if (m_streams.empty())
    return true;

  // Hades: a sound of the menu of a disc does not wait for a stream that has nothing to give: the
  // audio of a menu that ended while its picture stays, or a pause. Once it began without the
  // stream, it goes on without it.
  if (std::any_of(m_streams.begin(), m_streams.end(),
                  [](const CActiveAEStream* stream)
                  {
                    return !stream->m_paused && stream->m_processingBuffers &&
                           !stream->m_processingBuffers->m_outputSamples.empty();
                  }))
    return false;

  bool alone = false;
  for (SoundState& state : m_sounds_playing)
  {
    if (!state.sound->IsContent())
      continue;
    if (!state.alone && state.sound->SinceAsked() >= CONTENT_SOUND_ALONE)
      state.alone = true;
    alone = alone || state.alone;
  }
  return alone;
}

void CActiveAE::MixSounds(CSoundPacket &dstSample)
{
  if (m_sounds_playing.empty())
    return;

  float volume;
  float *out;
  float *sample_buffer;
  int max_samples = dstSample.nb_samples;

  std::list<SoundState>::iterator it;
  for (it = m_sounds_playing.begin(); it != m_sounds_playing.end(); )
  {
    // Hades: (kept waiting, by an output that was opening for example)
    if (it->sound->IsContent() && it->samples_played == 0 &&
        it->sound->SinceAsked() > CONTENT_SOUND_LATE)
    {
      it = m_sounds_playing.erase(it);
      continue;
    }
    if (!it->sound->IsConverted())
      ResampleSound(it->sound);
    // Hades: a sound is mixed into a packet of the format that it was converted for. Mixed into
    // one of more planes or channels, the loop below takes pointers to planes that the sound does
    // not have and reads past its samples. Issue #4 had Kodi end on a SIGSEGV in SSEMulAddArray()
    // called from here, idle after a video, with the engine encoding to Dolby Digital; what led to
    // it is not known. Such a sound is converted again for the format of the engine; one that would
    // still be read past its samples is left out (one that would not is mixed as before), and the
    // log says it once.
    if (!SoundFitsPacket(it->sound->GetSound(false), dstSample))
    {
      const std::string before = SoundPacketText(it->sound->GetSound(false));
      it->sound->SetConverted(false);
      ResampleSound(it->sound);
      const bool fits = SoundFitsPacket(it->sound->GetSound(false), dstSample);
      const bool safe = SoundSafeInPacket(it->sound->GetSound(false), dstSample);
      if (!m_soundMismatchTold)
      {
        m_soundMismatchTold = true;
        CLog::Log(LOGWARNING,
                  "ActiveAE - a GUI sound converted for {} was to be mixed into a packet of {} "
                  "(mode {}, {} streams, the engine's format {} channels, {}): {}",
                  before, SoundPacketText(&dstSample), static_cast<int>(m_mode), m_streams.size(),
                  m_internalFormat.m_channelLayout.Count(),
                  CAEUtil::DataFormatToStr(m_internalFormat.m_dataFormat),
                  fits   ? "converted again for it"
                  : safe ? "converted again, and mixed as before though it does not fit"
                         : "it is not played");
      }
      if (!safe)
      {
        it = m_sounds_playing.erase(it);
        continue;
      }
    }
    int available_samples = it->sound->GetSound(false)->nb_samples - it->samples_played;
    int mix_samples = std::min(max_samples, available_samples);
    // Hades: another sound of the disc took the place of this one (PlayContentSound())
    if (it->fading)
      mix_samples = std::min(mix_samples, *it->fading);
    int start = it->samples_played *
                av_get_bytes_per_sample(it->sound->GetSound(false)->config.fmt) *
                it->sound->GetSound(false)->config.channels /
                it->sound->GetSound(false)->planes;

    for(int j=0; j<dstSample.planes; j++)
    {
      volume = it->sound->GetVolume();
      out = (float*)dstSample.data[j];
      sample_buffer = (float*)(it->sound->GetSound(false)->data[j]+start);
      int nb_floats = mix_samples * dstSample.config.channels / dstSample.planes;
      if (it->fading)
      {
        const int values = dstSample.config.channels / dstSample.planes;
        const float step = 200.0f / dstSample.config.sample_rate;
        for (int k = 0; k < nb_floats; ++k)
          out[k] += sample_buffer[k] * volume * std::min(1.0f, (*it->fading - k / values) * step);
        continue;
      }
#if defined(HAVE_SSE) && defined(__SSE__)
      CAEUtil::SSEMulAddArray(out, sample_buffer, volume, nb_floats);
#else
      for (int k = 0; k < nb_floats; ++k)
        *out++ += *sample_buffer++ * volume;
#endif
    }

    it->samples_played += mix_samples;
    if (it->fading)
      *it->fading -= mix_samples;

    // no more frames, so remove it from the list
    if (it->samples_played >= it->sound->GetSound(false)->nb_samples ||
        (it->fading && *it->fading <= 0))
    {
      it = m_sounds_playing.erase(it);
      continue;
    }
    ++it;
  }
}

void CActiveAE::Deamplify(CSoundPacket &dstSample)
{
  if (m_volumeScaled < 1.0f || m_muted)
  {
    int nb_floats = dstSample.nb_samples * dstSample.config.channels / dstSample.planes;
    float volume = m_muted ? 0.0f : m_volumeScaled;

    for(int j=0; j<dstSample.planes; j++)
    {
      float* buffer = reinterpret_cast<float*>(dstSample.data[j]);
#if defined(HAVE_SSE) && defined(__SSE__)
      CAEUtil::SSEMulArray(buffer, volume, nb_floats);
#else
      float *fbuffer = buffer;
      for (int i = 0; i < nb_floats; i++)
        *fbuffer++ *= volume;
#endif
    }
  }
}

//-----------------------------------------------------------------------------
// Configuration
//-----------------------------------------------------------------------------

void CActiveAE::ChooseOutputsForTheDisplay()
{
  const std::shared_ptr<CSettings> settings = CServiceBroker::GetSettingsComponent()->GetSettings();
  if (!settings)
    return;

  const KODI::UTILS::DisplayIdentity driven = KODI::UTILS::CDrivenDisplay::Get();
  for (const bool passthrough : {false, true})
  {
    const char* id = passthrough ? CSettings::SETTING_AUDIOOUTPUT_PASSTHROUGHDEVICE
                                 : CSettings::SETTING_AUDIOOUTPUT_AUDIODEVICE;
    const char* automaticId = passthrough ? CSettings::SETTING_AUDIOOUTPUT_HADESAUTOPASSTHROUGHDEVICE
                                          : CSettings::SETTING_AUDIOOUTPUT_HADESAUTODEVICE;
    const char* kind = passthrough ? "passthrough" : "audio";
    const std::string value = settings->GetString(id);
    std::string& told = m_displayOutputTold[passthrough ? 1 : 0];

    if (INTERNAL::ChosenByUser(value, settings->GetString(automaticId)))
    {
      if (told != "user " + value)
        CLog::Log(LOGINFO, "ActiveAE - the {} output '{}' was chosen in the settings: it is kept",
                  kind, value);
      told = "user " + value;
      continue;
    }

    INTERNAL::DisplayOutputFound found = INTERNAL::DisplayOutputFound::NONE;
    const std::string output = m_sink.OutputOfTheDisplay(passthrough, driven, found);
    const std::string state =
        std::to_string(static_cast<int>(found)) + ' ' + output + ' ' + driven.Describe();
    if (state != told)
    {
      const std::string display = driven.Known() ? "the display that Kodi uses, " + driven.Describe()
                                                 : "the only output with a display";
      switch (found)
      {
        case INTERNAL::DisplayOutputFound::ONE:
          if (output == value)
            CLog::Log(LOGINFO,
                      "ActiveAE - the {} output '{}' is the output of {}: it follows that display "
                      "while no output is chosen in the settings",
                      kind, value, display);
          else
            CLog::Log(LOGINFO,
                      "ActiveAE - no {} output has been chosen in the settings: using '{}', the "
                      "output of {}, in place of '{}' (an output chosen in Settings > System > "
                      "Audio is kept from then on)",
                      kind, output, display, value);
          break;
        case INTERNAL::DisplayOutputFound::NONE:
          CLog::Log(LOGINFO,
                    "ActiveAE - no {} output has been chosen in the settings, and no output has a "
                    "display with audio now: '{}' stays",
                    kind, value);
          break;
        case INTERNAL::DisplayOutputFound::SEVERAL:
          CLog::Log(LOGINFO,
                    "ActiveAE - no {} output has been chosen in the settings: several outputs have "
                    "a display, and none is known to be the one that Kodi uses ({}): '{}' stays",
                    kind, driven.Describe(), value);
          break;
        case INTERNAL::DisplayOutputFound::NOT_THIS_DISPLAY:
          CLog::Log(LOGINFO,
                    "ActiveAE - no {} output has been chosen in the settings: the display that "
                    "Kodi uses ({}) has no audio output of its own, and no other display's output "
                    "is taken for it: '{}' stays",
                    kind, driven.Describe(), value);
          break;
      }
      told = state;
    }

    if (!output.empty() && output != value)
      CActiveAESettings::SetAutomaticOutput(id, automaticId, output);
  }
}

void CActiveAE::RememberDisplays()
{
  const std::shared_ptr<CSettings> settings = CServiceBroker::GetSettingsComponent()->GetSettings();
  if (!settings)
    return;

  const std::vector<std::pair<std::string, CAEDeviceInfo>> listed = m_sink.ListedOutputs();
  for (const bool passthrough : {false, true})
  {
    const char* id = passthrough ? CSettings::SETTING_AUDIOOUTPUT_PASSTHROUGHDEVICE
                                 : CSettings::SETTING_AUDIOOUTPUT_AUDIODEVICE;
    const char* rememberedId = passthrough ? CSettings::SETTING_AUDIOOUTPUT_HADESPASSTHROUGHDISPLAY
                                           : CSettings::SETTING_AUDIOOUTPUT_HADESDEVICEDISPLAY;
    const AESinkDevice dev = CAESinkFactory::ParseDevice(settings->GetString(id));
    if (dev.driver.empty() || dev.name.empty())
      continue;
    const std::string key = dev.driver + ':' + dev.name;
    const std::optional<INTERNAL::RememberedDisplay> kept =
        INTERNAL::ParseRemembered(settings->GetString(rememberedId));
    if (kept && kept->device == key)
    {
      // Hades: a setting that the user chose, whose display went to an output of another card,
      // while the output chosen has a device of its own now (issue #24: the TV it was chosen with
      // on the NVIDIA card, the AV receiver on the Intel output that the setting names): the
      // device on the output that the user chose is the setting's from now on
      // (INTERNAL::RelearnedDisplay())
      const char* automaticId = passthrough
                                    ? CSettings::SETTING_AUDIOOUTPUT_HADESAUTOPASSTHROUGHDEVICE
                                    : CSettings::SETTING_AUDIOOUTPUT_HADESAUTODEVICE;
      if (!INTERNAL::ChosenByUser(settings->GetString(id), settings->GetString(automaticId)))
        continue;
      const std::optional<KODI::UTILS::DisplayIdentity> own =
          m_sink.OwnDeviceOfChosenPort(settings->GetString(id), kept->identity, passthrough);
      if (!own)
        continue;
      INTERNAL::RememberedDisplay relearned{key, *own};
      relearned.identity.output.clear();
      relearned.chosen = true;
      settings->SetString(rememberedId, INTERNAL::RememberedText(relearned));
      settings->Save();
      CLog::Log(
          LOGINFO,
          "ActiveAE - the {} output '{}' of the settings was chosen with the display {}, "
          "which is on an output of another card now, and this output has a device of its "
          "own, {}: the setting stays with this output, and is kept with that device from now "
          "on",
          passthrough ? "passthrough" : "audio", key, kept->identity.Describe(),
          relearned.identity.Describe());
      continue;
    }

    // (only an HDMI or DisplayPort output that names its display now: a setting that names a
    // number, from before this was kept, takes the display of that number the first time it has
    // one, and a setting the user changes takes the display of the output chosen)
    const auto info = std::ranges::find_if(listed, [&key](const auto& l) { return l.first == key; });
    if (info == listed.end() || info->second.m_display != CAEDeviceInfo::Display::PRESENT ||
        !info->second.m_displayIdentity.Known())
      continue;
    INTERNAL::RememberedDisplay remembered{key, info->second.m_displayIdentity};
    remembered.identity.output.clear();
    // Hades: the user changed the setting from an output kept before to this one: what the user
    // chose (a value from before this was kept, seen for the first time, may not be)
    const char* automaticId = passthrough
                                  ? CSettings::SETTING_AUDIOOUTPUT_HADESAUTOPASSTHROUGHDEVICE
                                  : CSettings::SETTING_AUDIOOUTPUT_HADESAUTODEVICE;
    remembered.chosen =
        kept && INTERNAL::ChosenByUser(settings->GetString(id), settings->GetString(automaticId));
    settings->SetString(rememberedId, INTERNAL::RememberedText(remembered));
    settings->Save();
    CLog::Log(LOGINFO,
              "ActiveAE - the {} output '{}' of the settings is kept with the display it has now, "
              "{}: from now on its sound goes to the output that has that display, whatever its "
              "number",
              passthrough ? "passthrough" : "audio", key, remembered.identity.Describe());
  }
}

INTERNAL::SoundDisplays CActiveAE::DisplaysFor(const std::string& device,
                                               bool passthrough,
                                               bool* tookOther) const
{
  if (tookOther)
    *tookOther = false;
  INTERNAL::SoundDisplays displays;
  displays.driven = KODI::UTILS::CDrivenDisplay::Get();
  const auto component = CServiceBroker::GetSettingsComponent();
  const auto settings = component ? component->GetSettings() : nullptr;
  if (!settings)
    return displays;
  displays.lightOthers = settings->GetBool(CSettings::SETTING_AUDIOOUTPUT_HADESLIGHTFORSOUND);
  const AESinkDevice dev = CAESinkFactory::ParseDevice(device);
  const std::optional<INTERNAL::RememberedDisplay> kept = INTERNAL::ParseRemembered(
      settings->GetString(passthrough ? CSettings::SETTING_AUDIOOUTPUT_HADESPASSTHROUGHDISPLAY
                                      : CSettings::SETTING_AUDIOOUTPUT_HADESDEVICEDISPLAY));
  if (kept && !dev.driver.empty() && kept->device == dev.driver + ':' + dev.name)
  {
    displays.remembered = kept->identity;
    displays.rememberedChosen = kept->chosen;
  }
  // Hades: the value of the setting, chosen by the user (issue #24: what the user chose wins while
  // its device is there, INTERNAL::OutputForDisplayInUse())
  const std::string value =
      settings->GetString(passthrough ? CSettings::SETTING_AUDIOOUTPUT_PASSTHROUGHDEVICE
                                      : CSettings::SETTING_AUDIOOUTPUT_AUDIODEVICE);
  displays.chosenByUser =
      value == device &&
      INTERNAL::ChosenByUser(
          value, settings->GetString(passthrough
                                         ? CSettings::SETTING_AUDIOOUTPUT_HADESAUTOPASSTHROUGHDEVICE
                                         : CSettings::SETTING_AUDIOOUTPUT_HADESAUTODEVICE));
  // Hades: the display that the user chose this output with in the other device setting, where
  // this setting's own is not the user's (issue #43)
  {
    const std::string otherValue =
        settings->GetString(passthrough ? CSettings::SETTING_AUDIOOUTPUT_AUDIODEVICE
                                        : CSettings::SETTING_AUDIOOUTPUT_PASSTHROUGHDEVICE);
    const AESinkDevice otherDev = CAESinkFactory::ParseDevice(otherValue);
    const bool otherNamesIt =
        !dev.driver.empty() && otherDev.driver == dev.driver && otherDev.name == dev.name;
    const bool otherChosen = INTERNAL::ChosenByUser(
        otherValue, settings->GetString(
                        passthrough ? CSettings::SETTING_AUDIOOUTPUT_HADESAUTODEVICE
                                    : CSettings::SETTING_AUDIOOUTPUT_HADESAUTOPASSTHROUGHDEVICE));
    const std::optional<INTERNAL::RememberedDisplay> other = INTERNAL::ParseRemembered(
        settings->GetString(passthrough ? CSettings::SETTING_AUDIOOUTPUT_HADESDEVICEDISPLAY
                                        : CSettings::SETTING_AUDIOOUTPUT_HADESPASSTHROUGHDISPLAY));
    const bool took = INTERNAL::TakeTheOtherSettingsChoice(displays, dev.driver + ':' + dev.name,
                                                           other, otherNamesIt, otherChosen);
    if (tookOther)
      *tookOther = took;
  }
  // Hades: an output that hades-keep-outputs keeps on is lit for its sound as with the setting on
  // (issue #24: its sound went to the display in use while the windowing system kept it on)
  if (!displays.lightOthers && KeptOnByUser(device, displays.remembered))
    displays.lightOthers = true;
  return displays;
}

namespace
{
// Hades: the outputs that the user keeps on (hades-keep-outputs, in the userdata folder), read once,
// as the windowing system reads them (CDRMUtils, KeptOutputs())
const KODI::WINDOWING::GBM::KEEP_OUTPUTS::CKeepOutputs& UserKeptOutputs()
{
  static const KODI::WINDOWING::GBM::KEEP_OUTPUTS::CKeepOutputs kept = []
  {
    KODI::WINDOWING::GBM::KEEP_OUTPUTS::CKeepOutputs list;
    std::ifstream in(CSpecialProtocol::TranslatePath("special://masterprofile/hades-keep-outputs"));
    if (in)
      list.Parse(in);
    return list;
  }();
  return kept;
}
} // unnamed namespace

bool CActiveAE::KeptOnByUser(const std::string& device,
                             const KODI::UTILS::DisplayIdentity& remembered) const
{
  const auto& file = UserKeptOutputs();
  const AESinkDevice dev = CAESinkFactory::ParseDevice(device);
  if (!file.Any() || dev.driver.empty() || dev.name.empty())
    return false;

  // The sound output as PublishSoundOutputs() says it to the windowing system: where its card is,
  // and its display (the one the setting was chosen with first, as OutputForDisplayInUse() takes
  // it; else the one it has now; else the last one it had in this run)
  KODI::UTILS::SoundOutput sound;
  sound.device = dev.driver + ':' + dev.name;
  const std::vector<std::pair<std::string, CAEDeviceInfo>> listed = m_sink.ListedOutputs();
  const auto info =
      std::ranges::find_if(listed, [&sound](const auto& l) { return l.first == sound.device; });
  const auto seen = m_soundSeen.find(sound.device);
  if (info != listed.end())
  {
    sound.card = info->second.m_cardDevice;
    sound.cardSuppliers = info->second.m_cardSuppliers;
    if (info->second.m_display == CAEDeviceInfo::Display::PRESENT)
      sound.identity = info->second.m_displayIdentity;
  }
  if (remembered.Known())
    sound.identity = remembered;
  if (seen != m_soundSeen.end())
  {
    if (!sound.identity.Known())
      sound.identity = seen->second.identity;
    if (sound.card.empty())
    {
      sound.card = seen->second.card;
      sound.cardSuppliers = seen->second.suppliers;
    }
  }

  const std::optional<ActiveAE::KEPT::KeptOutput> kept = ActiveAE::KEPT::KeptOutputOfSound(
      sound, ActiveAE::KEPT::KeptGraphicsOutputs(file, "/sys/class/drm"));

  // in the log when it changes
  const std::string told = kept ? kept->node + ' ' + kept->output : std::string("none");
  std::unique_lock lock(m_keptByUserLock);
  std::string& before = m_keptByUserTold[sound.device];
  if (before != told)
  {
    before = told;
    if (kept)
      CLog::Log(LOGINFO,
                "ActiveAE - hades-keep-outputs keeps {} {} on, which has the display of '{}' ({}): "
                "its sound stays on that output, as with \"Keep the display of the audio output "
                "on\"",
                kept->node, kept->output, sound.device, sound.identity.Describe());
    else
      CLog::Log(
          LOGINFO,
          "ActiveAE - hades-keep-outputs keeps outputs on ({}), and none of them is certain to "
          "carry the sound of '{}' ({}; its sound card {}): its sound follows the display in "
          "use, unless \"Keep the display of the audio output on\" is on",
          file.Describe(), sound.device, sound.identity.Describe(),
          sound.card.empty() ? std::string("not known") : sound.card);
  }
  return kept.has_value();
}

void CActiveAE::ApplyOutputSettings()
{
  LoadSettings();
  m_sink.m_controlPort.SendOutMessage(CSinkControlProtocol::SETNOISETYPE, &m_settings.streamNoise,
                                      sizeof(bool));
  m_sink.m_controlPort.SendOutMessage(CSinkControlProtocol::SETSILENCETIMEOUT,
                                      &m_settings.silenceTimeoutMinutes, sizeof(int));
  m_sink.m_controlPort.SendOutMessage(CSinkControlProtocol::SETWAKERECEIVER,
                                      &m_settings.wakeReceiver, sizeof(bool));
  ChangeResamplers();
}

void CActiveAE::LoadSettings()
{
  const std::shared_ptr<CSettings> settings = CServiceBroker::GetSettingsComponent()->GetSettings();

  // Hades: a device setting that the user has not chosen takes the output of the display first
  ChooseOutputsForTheDisplay();
  // Hades: ... and the display of each setting is kept (INTERNAL::OutputForDisplayInUse())
  RememberDisplays();

  m_settings.device =
      FollowDisplay(settings->GetString(CSettings::SETTING_AUDIOOUTPUT_AUDIODEVICE),
                    m_followedDevice, m_inPlaceOfDevice, false);
  m_settings.passthroughdevice =
      FollowDisplay(settings->GetString(CSettings::SETTING_AUDIOOUTPUT_PASSTHROUGHDEVICE),
                    m_followedPassthroughDevice, m_inPlaceOfPassthroughDevice, true);
  {
    std::unique_lock lock(m_passthroughInUseLock);
    m_passthroughInUse = m_settings.passthroughdevice;
  }

  m_settings.config = settings->GetInt(CSettings::SETTING_AUDIOOUTPUT_CONFIG);
  m_settings.channels = (m_sink.GetDeviceType(m_settings.device) == AE_DEVTYPE_IEC958) ? AE_CH_LAYOUT_2_0 : settings->GetInt(CSettings::SETTING_AUDIOOUTPUT_CHANNELS);
  LimitChannelsToDisplay();
  m_settings.samplerate = settings->GetInt(CSettings::SETTING_AUDIOOUTPUT_SAMPLERATE);
  m_settings.pcmDivide = settings->GetInt(CSettings::SETTING_AUDIOOUTPUT_HADESPCMDIVIDE);

  m_settings.stereoupmix = IsSettingVisible(CSettings::SETTING_AUDIOOUTPUT_STEREOUPMIX) ? settings->GetBool(CSettings::SETTING_AUDIOOUTPUT_STEREOUPMIX) : false;
  m_settings.normalizelevels = !settings->GetBool(CSettings::SETTING_AUDIOOUTPUT_MAINTAINORIGINALVOLUME);
  m_settings.guisoundmode = settings->GetInt(CSettings::SETTING_AUDIOOUTPUT_GUISOUNDMODE);

  m_settings.passthrough = m_settings.config == AE_CONFIG_FIXED ? false : settings->GetBool(CSettings::SETTING_AUDIOOUTPUT_PASSTHROUGH);
  if (!m_sink.HasPassthroughDevice())
    m_settings.passthrough = false;
  m_settings.ac3passthrough = settings->GetBool(CSettings::SETTING_AUDIOOUTPUT_AC3PASSTHROUGH);
  // Hades: only where the user's own "Number of channels" is 2.0, as in Kodi (see
  // AE::PCM::KodiTranscodeCounts()); above, "Surround as Dolby when the display takes only stereo
  // PCM" decides
  m_settings.ac3transcode = AE::PCM::KodiTranscodeCounts(
      m_channelsSetting, settings->GetBool(CSettings::SETTING_AUDIOOUTPUT_AC3TRANSCODE));
  m_settings.eac3passthrough = settings->GetBool(CSettings::SETTING_AUDIOOUTPUT_EAC3PASSTHROUGH);
  m_settings.truehdpassthrough = settings->GetBool(CSettings::SETTING_AUDIOOUTPUT_TRUEHDPASSTHROUGH);
  m_settings.dtspassthrough = settings->GetBool(CSettings::SETTING_AUDIOOUTPUT_DTSPASSTHROUGH);
  m_settings.dtshdpassthrough = settings->GetBool(CSettings::SETTING_AUDIOOUTPUT_DTSHDPASSTHROUGH);
  m_settings.usesdtscorefallback =
      settings->GetBool(CSettings::SETTING_AUDIOOUTPUT_DTSHDCOREFALLBACK);

  m_settings.resampleQuality = static_cast<AEQuality>(settings->GetInt(CSettings::SETTING_AUDIOOUTPUT_PROCESSQUALITY));
  m_settings.atempoThreshold = settings->GetInt(CSettings::SETTING_AUDIOOUTPUT_ATEMPOTHRESHOLD) / 100.0;
  m_settings.streamNoise = settings->GetBool(CSettings::SETTING_AUDIOOUTPUT_STREAMNOISE);
  m_settings.silenceTimeoutMinutes = settings->GetInt(CSettings::SETTING_AUDIOOUTPUT_STREAMSILENCE);
  m_settings.mixSubLevel = settings->GetInt(CSettings::SETTING_AUDIOOUTPUT_MIXSUBLEVEL) / 100.0;
  m_settings.lowLatencyMode = settings->GetBool(CSettings::SETTING_AUDIOOUTPUT_LOWLATENCY);
  m_settings.dolbyForDisplay = DolbyForDisplay();

  // Hades: what the windowing system keeps on for the sound
  PublishSoundOutputs();
  // Hades: AC-3, E-AC-3, DTS and TrueHD passed through placed at their start (SyncStream())
  m_settings.placeStart = settings->GetBool(CSettings::SETTING_AUDIOOUTPUT_HADESPLACESTART);
  // Hades: pause bursts, not zeros, before the first frame of passthrough on an output just opened
  m_settings.wakeReceiver = settings->GetBool(CSettings::SETTING_AUDIOOUTPUT_HADESWAKERECEIVER);
}

// Hades: the outputs whose sound the engine uses, for the windowing system, which keeps on the
// graphics output that carries it (KODI::UTILS::CSoundOutputsInUse, KEEP_OUTPUTS::OutputsForSound()):
// the outputs of the two settings, the ones used for them (FollowDisplay(), in place of one that
// is not there), and the one that the sink opened. Of each: whether a graphics output carries it,
// who its display is (its ELD, or, while it has none, the last one read of it in this run: the
// windowing system may have turned its output off, and an output that is off has no ELD), and
// where its sound card is. Runs on the engine's thread, with the outputs as listed last.
void CActiveAE::PublishSoundOutputs()
{
  using KODI::UTILS::SoundOutput;
  const std::vector<std::pair<std::string, CAEDeviceInfo>> listed = m_sink.ListedOutputs();

  // (an output that has a display now: what is known of it is kept for when it has none)
  for (const auto& [key, info] : listed)
  {
    if (info.m_display == CAEDeviceInfo::Display::PRESENT && info.m_displayIdentity.Known())
      m_soundSeen[key] = {info.m_displayIdentity, info.m_cardDevice, info.m_cardSuppliers,
                          info.m_eld};
  }

  const auto component = CServiceBroker::GetSettingsComponent();
  const auto settings = component ? component->GetSettings() : nullptr;
  std::vector<std::pair<std::string, std::string>> asks; // (device, role)
  if (settings)
    asks.emplace_back(settings->GetString(CSettings::SETTING_AUDIOOUTPUT_AUDIODEVICE),
                      "the audio output of the settings");
  asks.emplace_back(m_settings.device, "the audio output in use");
  if (m_settings.passthrough)
  {
    if (settings)
      asks.emplace_back(settings->GetString(CSettings::SETTING_AUDIOOUTPUT_PASSTHROUGHDEVICE),
                        "the passthrough output of the settings");
    asks.emplace_back(m_settings.passthroughdevice, "the passthrough output in use");
  }
  if (!m_openedDriver.empty() && !m_openedDevice.empty())
    asks.emplace_back(m_openedDriver + ':' + m_openedDevice, "the output that the sink opened");

  // Hades: the devices of the settings that the user chose (the display each was chosen with, or
  // the one its output has now): their graphics outputs stay lit for their sound (issue #24,
  // SoundOutput::keepLit)
  std::vector<KODI::UTILS::DisplayIdentity> usersDevices;
  if (settings)
  {
    for (const bool passthrough : {false, true})
    {
      const std::string value =
          settings->GetString(passthrough ? CSettings::SETTING_AUDIOOUTPUT_PASSTHROUGHDEVICE
                                          : CSettings::SETTING_AUDIOOUTPUT_AUDIODEVICE);
      if (passthrough && !m_settings.passthrough)
        continue;
      // (only a device kept as the user chose it: a display kept for a setting from before may be
      // another display than the user's, which would be lit for nothing)
      const INTERNAL::SoundDisplays displays = DisplaysFor(value, passthrough);
      if (displays.chosenByUser && displays.rememberedChosen && displays.remembered.Known())
        usersDevices.push_back(displays.remembered);
    }
  }
  const auto usersDevice = [&usersDevices](const KODI::UTILS::DisplayIdentity& identity)
  {
    return identity.Known() &&
           std::ranges::any_of(usersDevices, [&identity](const auto& d)
                               { return KODI::UTILS::SameDisplay(d, identity); });
  };

  std::vector<SoundOutput> outputs;
  for (const auto& [asked, role] : asks)
  {
    AESinkDevice dev = CAESinkFactory::ParseDevice(asked);
    // (a value that names no driver, Kodi's "Default": the sink opens the first output for it,
    // CActiveAESink::OpenSink())
    if (dev.driver.empty() || dev.name.empty())
    {
      const bool passthrough = role.find("passthrough") != std::string::npos;
      dev = CAESinkFactory::ParseDevice(m_sink.FallbackOutput(passthrough));
      if (dev.driver.empty() || dev.name.empty())
        continue;
    }
    const std::string key = dev.driver + ':' + dev.name;
    auto same =
        std::ranges::find_if(outputs, [&key](const SoundOutput& o) { return o.device == key; });
    if (same != outputs.end())
    {
      if (same->role.find(role) == std::string::npos)
        same->role += ", " + role;
      continue;
    }

    SoundOutput out;
    out.device = key;
    out.role = role;
    const auto info =
        std::ranges::find_if(listed, [&key](const auto& l) { return l.first == key; });
    const auto seen = m_soundSeen.find(key);
    if (info == listed.end())
    {
      // (an output that is not there in this start plays nothing; one seen before is what was seen)
      if (seen == m_soundSeen.end())
        continue;
      out.kind = SoundOutput::Kind::DISPLAY;
      out.identity = seen->second.identity;
      out.fromBefore = true;
      out.card = seen->second.card;
      out.cardSuppliers = seen->second.suppliers;
      out.eld = seen->second.eld;
      out.why = "it is not listed now";
      out.keepLit = usersDevice(out.identity);
      outputs.push_back(std::move(out));
      continue;
    }

    const CAEDeviceInfo& d = info->second;
    out.card = d.m_cardDevice;
    out.cardSuppliers = d.m_cardSuppliers;
    out.usbCard = d.m_cardOnUsb;
    out.cardName = d.m_displayName;
    if (d.m_deviceType == AE_DEVTYPE_HDMI || d.m_deviceType == AE_DEVTYPE_DP ||
        d.m_displayPcm == CAEDeviceInfo::DisplayPcm::YES)
      out.kind = SoundOutput::Kind::DISPLAY;
    else if (d.m_displayPcm == CAEDeviceInfo::DisplayPcm::NO)
    {
      out.kind = SoundOutput::Kind::OTHER;
      out.why = "ALSA gives its PCM no ELD: it is no HDMI or DisplayPort output";
    }
    else if (dev.driver != "ALSA")
    {
      out.kind = SoundOutput::Kind::OTHER;
      out.why = "its sink gives it the type " + CAEDeviceInfo::DeviceTypeToString(d.m_deviceType);
    }
    else
    {
      out.kind = SoundOutput::Kind::UNKNOWN;
      out.why = "ALSA does not say which sound card it plays to";
    }

    if (out.kind == SoundOutput::Kind::DISPLAY)
    {
      if (d.m_display == CAEDeviceInfo::Display::PRESENT && d.m_displayIdentity.Known())
      {
        out.identity = d.m_displayIdentity;
        out.eld = d.m_eld;
      }
      else if (seen != m_soundSeen.end())
      {
        out.identity = seen->second.identity;
        out.eld = seen->second.eld;
        out.fromBefore = true;
        if (out.card.empty())
        {
          out.card = seen->second.card;
          out.cardSuppliers = seen->second.suppliers;
        }
      }
      else
        out.why = d.m_display == CAEDeviceInfo::Display::ABSENT
                      ? "its ELD names no display now, nor did it since Kodi started"
                      : "ALSA gives it no ELD that names its display";

      // Hades: the output of a setting is the display it was chosen with (RememberDisplays()),
      // which its number may not have today (INTERNAL::OutputForDisplayInUse())
      if (role.ends_with("of the settings"))
      {
        const KODI::UTILS::DisplayIdentity remembered =
            DisplaysFor(asked, role.find("passthrough") != std::string::npos).remembered;
        if (remembered.Known() && !KODI::UTILS::SameDisplay(remembered, out.identity))
        {
          out.identity = remembered;
          out.fromBefore = true;
          out.why.clear();
        }
      }
      out.keepLit = usersDevice(out.identity);
    }
    outputs.push_back(std::move(out));
  }

  // Hades: ... and which of them the sink has open, for the lip sync with the sound on another
  // output (KODI::UTILS::ChooseLipSync())
  if (!m_openedDriver.empty() && !m_openedDevice.empty())
  {
    const std::string opened = m_openedDriver + ':' + m_openedDevice;
    for (SoundOutput& o : outputs)
      o.open = o.device == opened;
  }

  if (KODI::UTILS::CSoundOutputsInUse::Set(outputs))
  {
    for (const SoundOutput& o : outputs)
      CLog::Log(LOGDEBUG, "ActiveAE - for the windowing system: '{}' ({}): {}{}, card {}{}{}",
                o.device, o.role,
                o.kind == SoundOutput::Kind::DISPLAY ? "an HDMI or DisplayPort output, "
                : o.kind == SoundOutput::Kind::OTHER ? "no graphics output"
                                                     : "not known",
                o.kind == SoundOutput::Kind::DISPLAY
                    ? o.identity.Describe() + (o.fromBefore ? " (seen before)" : "")
                    : std::string(),
                o.card.empty() ? "not known" : o.card, o.why.empty() ? "" : " (" + o.why + ")",
                o.keepLit ? ", the device of an output that the user chose: kept lit" : "");
  }
}

// Hades: decoded multichannel sound for a display that takes stereo PCM only but Dolby in more
// channels (AE::PCM::DolbyForStereoDisplay()): encoded to Dolby Digital Plus 5.1, else Dolby
// Digital 5.1, and passed through (ApplySettingsToFormat()), rather than mixed down to stereo.
// "Surround as Dolby when the display takes only stereo PCM" (audiooutput.hadessurroundtodolby,
// System > Audio, on by default) turns it off. The log says once what it does, and why.
CAEStreamInfo::DataType CActiveAE::DolbyForDisplay()
{
  const auto component = CServiceBroker::GetSettingsComponent();
  const auto settings = component ? component->GetSettings() : nullptr;

  AE::PCM::StereoDisplayCase c;
  c.enabled = !settings || settings->GetBool(CSettings::SETTING_AUDIOOUTPUT_HADESSURROUNDTODOLBY);
  c.setting = m_channelsSetting;
  c.limited = m_settings.channels;
  c.passthrough = m_settings.passthrough;
  c.ac3Passthrough = m_settings.ac3passthrough;
  c.eac3Passthrough = m_settings.eac3passthrough;
  c.display = DisplayAudioOf(m_settings.passthroughdevice);
  // what the output takes, as the transcode sends it (ApplySettingsToFormat() asks the same of
  // E-AC-3 for Kodi's own transcode): an HDMI output whose rates the driver limits to those of the
  // display may not take E-AC-3, packed at 192 kHz, and would not open
  AEAudioFormat sent;
  sent.m_dataFormat = AE_FMT_RAW;
  sent.m_sampleRate = 48000;
  sent.m_channelLayout = AE_CH_LAYOUT_2_0;
  sent.m_streamInfo.m_channels = 2;
  sent.m_streamInfo.m_sampleRate = 48000;
  sent.m_streamInfo.m_type = CAEStreamInfo::STREAM_TYPE_EAC3;
  c.eac3OutputTakes = m_sink.SupportsFormat(m_settings.passthroughdevice, sent);
  sent.m_streamInfo.m_type = CAEStreamInfo::STREAM_TYPE_AC3;
  c.ac3OutputTakes = m_sink.SupportsFormat(m_settings.passthroughdevice, sent);

  // the encoders are tried only where one would be used
  bool eac3Opens = true;
  AE::PCM::DolbyChoice choice = AE::PCM::DolbyForStereoDisplay(c, true, true);
  if (choice.encode == AE::PCM::DolbyEncode::EAC3 && !EncoderOpens(CAEStreamInfo::STREAM_TYPE_EAC3))
  {
    eac3Opens = false;
    choice = AE::PCM::DolbyForStereoDisplay(c, false, true);
  }
  if (choice.encode == AE::PCM::DolbyEncode::AC3 && !EncoderOpens(CAEStreamInfo::STREAM_TYPE_AC3))
    choice = AE::PCM::DolbyForStereoDisplay(c, eac3Opens, false);

  const CAEStreamInfo::DataType type =
      choice.encode == AE::PCM::DolbyEncode::EAC3  ? CAEStreamInfo::STREAM_TYPE_EAC3
      : choice.encode == AE::PCM::DolbyEncode::AC3 ? CAEStreamInfo::STREAM_TYPE_AC3
                                                   : CAEStreamInfo::STREAM_TYPE_NULL;

  // in the log when it changes
  const std::string told =
      choice.why == AE::PCM::DolbyWhy::NOT_THE_CASE
          ? std::string()
          : m_settings.passthroughdevice + '|' + std::to_string(static_cast<int>(choice.why)) + '|' +
                std::to_string(static_cast<int>(type)) + '|' + std::to_string(c.display.ac3) + '|' +
                std::to_string(c.display.eac3) + '|' + std::to_string(c.eac3OutputTakes) +
                std::to_string(c.ac3OutputTakes);
  if (told != m_dolbyForDisplayTold)
  {
    m_dolbyForDisplayTold = told;
    const char* stereo = "multichannel tracks that Kodi decodes are mixed down to stereo PCM";
    switch (choice.why)
    {
      case AE::PCM::DolbyWhy::ENCODED:
        CLog::Log(LOGINFO,
                  "ActiveAE - the display of '{}' takes stereo PCM, Dolby Digital in {} channels "
                  "and Dolby Digital Plus in {}: multichannel tracks that Kodi decodes go out "
                  "encoded to {} 5.1 and passed through, not mixed down to stereo{}",
                  m_settings.passthroughdevice, c.display.ac3, c.display.eac3,
                  type == CAEStreamInfo::STREAM_TYPE_EAC3 ? "Dolby Digital Plus" : "Dolby Digital",
                  type == CAEStreamInfo::STREAM_TYPE_AC3 && c.display.eac3 > 2 &&
                          m_settings.eac3passthrough && !c.eac3OutputTakes
                      ? " (the output does not take Dolby Digital Plus, packed at 192 kHz)"
                      : "");
        break;
      case AE::PCM::DolbyWhy::NO_OUTPUT:
        CLog::Log(LOGINFO,
                  "ActiveAE - the display of '{}' takes stereo PCM and Dolby in more channels, but "
                  "its output takes neither Dolby Digital nor Dolby Digital Plus as they go out: {}",
                  m_settings.passthroughdevice, stereo);
        break;
      case AE::PCM::DolbyWhy::SETTING_OFF:
        CLog::Log(LOGINFO,
                  "ActiveAE - the display of '{}' takes stereo PCM: {} (\"Surround as Dolby when "
                  "the display takes only stereo PCM\" is off)",
                  m_settings.passthroughdevice, stereo);
        break;
      case AE::PCM::DolbyWhy::NO_PASSTHROUGH:
        CLog::Log(LOGINFO,
                  "ActiveAE - the display of '{}' takes stereo PCM: {} (passthrough or Dolby "
                  "Digital passthrough is off)",
                  m_settings.passthroughdevice, stereo);
        break;
      case AE::PCM::DolbyWhy::NO_DOLBY:
        CLog::Log(LOGINFO,
                  "ActiveAE - the display of '{}' takes stereo PCM and declares no Dolby Digital in "
                  "more than 2 channels: {}",
                  m_settings.passthroughdevice, stereo);
        break;
      case AE::PCM::DolbyWhy::NO_ENCODER:
        CLog::Log(LOGWARNING,
                  "ActiveAE - the display of '{}' takes stereo PCM and Dolby in more channels, but "
                  "no encoder of what it takes opens: {}",
                  m_settings.passthroughdevice, stereo);
        break;
      case AE::PCM::DolbyWhy::NOT_THE_CASE:
        break;
    }
  }
  return type;
}

bool CActiveAE::EncoderOpens(CAEStreamInfo::DataType type)
{
  const auto it = m_encoderOpens.find(type);
  if (it != m_encoderOpens.end())
    return it->second;

  // what Configure() asks of it for a transcode (MODE_TRANSCODE)
  AEAudioFormat format;
  format.m_dataFormat = AE_FMT_FLOATP;
  format.m_sampleRate = 48000;
  format.m_channelLayout = AE_CH_LAYOUT_5_1;
  format.m_streamInfo.m_type = type;
  CAEEncoderFFmpeg encoder;
  // (an encoder of E-AC-3 that is not there falls back to AC-3 in Initialize(): not this one)
  const bool opens = encoder.Initialize(format, true) && format.m_streamInfo.m_type == type;
  if (!opens)
    CLog::Log(LOGWARNING, "ActiveAE - the encoder of {} does not open",
              CAEUtil::StreamTypeToStr(type));
  m_encoderOpens[type] = opens;
  return opens;
}

// Hades: the channels of PCM are limited to what the display of the output takes, as its audio data
// say (AEPcmChannels.h): a display that takes 2 channels of PCM gets 2, the same as with the
// "Number of channels" setting at 2.0, and so does what Kodi does then: a multichannel track is
// downmixed to stereo, or, where passthrough and "Enable Dolby Digital transcoding" are on,
// encoded to Dolby Digital (Dolby Digital Plus where that passes through) and passed through
// (ApplySettingsToFormat()). The setting is not changed: when the display takes more again (its
// audio data change, which is a device change, and the settings are loaded again), the setting
// holds as it was. "Limit PCM to what the display declares" (audiooutput.hadespcmlimit,
// System > Audio, expert level, on by default) turns it off, for a display that takes more than it
// says; so does <audio><pcmchannelsfromeld>false</pcmchannelsfromeld></audio> in
// advancedsettings.xml, which came first.
void CActiveAE::LimitChannelsToDisplay()
{
  const auto component = CServiceBroker::GetSettingsComponent();
  const auto advanced = component ? component->GetAdvancedSettings() : nullptr;
  const auto settings = component ? component->GetSettings() : nullptr;
  const bool fromDisplay = (!advanced || advanced->m_audioPcmChannelsFromEld) &&
                           (!settings || settings->GetBool(CSettings::SETTING_AUDIOOUTPUT_HADESPCMLIMIT));
  m_channelsSetting = m_settings.channels;
  // Hades: not for the output that "Multichannel PCM whatever the display declares" is on for
  // (ChannelsBeyondDisplay())
  const bool beyond = ChannelsBeyondDisplay();
  // One snapshot for all limits, including while a mode change hides the ELD.
  // The device alone can also offer the rates of compressed formats (#39).
  bool kept = false;
  const auto audio =
      fromDisplay ? DisplayAudioOf(m_settings.device, &kept) : AE::PCM::DisplayAudio{};
  m_settings.pcmOutput.rates = audio.pcmRates;
  m_settings.pcmProfiles = audio.pcmProfiles;
  LimitBitsToDisplay(audio.pcmBits, kept);
  const unsigned int most = beyond ? 0 : audio.pcm;
  const int limited = AE::PCM::LimitLayout(m_settings.channels, most);
  // in the log when it changes
  const std::string told = limited != m_settings.channels
                               ? m_settings.device + '|' + std::to_string(m_settings.channels) +
                                     '|' + std::to_string(most) + (kept ? "|kept" : "")
                               : std::string();
  if (told != m_channelsLimitTold)
  {
    m_channelsLimitTold = told;
    if (!told.empty())
      CLog::Log(LOGINFO,
                "ActiveAE - the display of '{}' takes PCM in {} channels at most ({}): PCM goes "
                "out in up to {} channels ({}), not {} (the setting is not changed)",
                m_settings.device, most,
                kept ? "the audio data it had last: it has none at this moment, as during a "
                       "change of display mode"
                     : "its audio data",
                AE::PCM::ChannelsOfLayout(limited),
                CAEUtil::GetStdChLayoutName(static_cast<AEStdChLayout>(limited)),
                AE::PCM::ChannelsOfLayout(m_settings.channels));
  }
  m_settings.channels = limited;

  // Hades: and the kernel is asked to open the output for them (AE::PCM::CChannelsBeyondEld; 0, as
  // its display says)
  const AESinkDevice dev = CAESinkFactory::ParseDevice(m_settings.device);
  AE::PCM::CChannelsBeyondEld::Clear();
  if (beyond)
    AE::PCM::CChannelsBeyondEld::Set(
        dev.name, AE::PCM::BeyondEldValue(AE::PCM::ChannelsOfLayout(m_settings.channels)));
}

// Hades: "Multichannel PCM whatever the display declares" (audiooutput.hadesbeyondeld, System >
// Audio, expert level, off by default; issue #41: an adaptor whose EDID declares LPCM 2.0 in front
// of a 5.1 receiver). Turned on, it is kept for the audio output in use then and the display that
// output has (INTERNAL::BeyondEldOutput, in audiooutput.hadesbeyondeldoutput), and applies only
// there: PCM goes out in the channels of "Number of channels" whatever the display declares
// (LimitChannelsToDisplay()), and the ALSA sink asks the kernel for them ("Playback Channels Beyond
// ELD", linux-9871; CAESinkALSA::Initialize()). Turned off, the output kept is forgotten. Its help
// warns that a chain that does not take those channels is silent or mixed wrong; the log says so
// whenever it applies, and why it does not where it is on for another output or display.
bool CActiveAE::ChannelsBeyondDisplay()
{
  const auto component = CServiceBroker::GetSettingsComponent();
  const auto settings = component ? component->GetSettings() : nullptr;
  if (!settings)
    return false;

  const AESinkDevice dev = CAESinkFactory::ParseDevice(m_settings.device);
  const std::string key = dev.driver + ':' + dev.name;
  KODI::UTILS::DisplayIdentity now;
  for (const auto& [listed, info] : m_sink.ListedOutputs())
  {
    if (listed == key && info.m_display == CAEDeviceInfo::Display::PRESENT)
      now = info.m_displayIdentity;
  }
  now.output.clear();

  const std::string text = settings->GetString(CSettings::SETTING_AUDIOOUTPUT_HADESBEYONDELDOUTPUT);
  INTERNAL::BeyondEldWhy why = INTERNAL::BeyondEldWhy::OFF;
  std::optional<INTERNAL::BeyondEldOutput> kept;
  if (!settings->GetBool(CSettings::SETTING_AUDIOOUTPUT_HADESBEYONDELD))
  {
    if (!text.empty())
    {
      settings->SetString(CSettings::SETTING_AUDIOOUTPUT_HADESBEYONDELDOUTPUT, "");
      settings->Save();
    }
  }
  else
  {
    kept = INTERNAL::ParseBeyondEld(text);
    if (!kept &&
        INTERNAL::BeyondEldApplies({key, now}, key, now) == INTERNAL::BeyondEldWhy::APPLIES)
    {
      // (turned on now: for the output in use, and its display)
      kept = INTERNAL::BeyondEldOutput{key, now};
      settings->SetString(CSettings::SETTING_AUDIOOUTPUT_HADESBEYONDELDOUTPUT,
                          INTERNAL::BeyondEldText(*kept));
      settings->Save();
    }
    why = kept ? INTERNAL::BeyondEldApplies(*kept, key, now) : INTERNAL::BeyondEldWhy::NO_OUTPUT;
  }

  // in the log when it changes
  const std::string told =
      why == INTERNAL::BeyondEldWhy::OFF
          ? std::string()
          : key + '|' + std::to_string(static_cast<int>(why)) + '|' + text + '|' + now.Describe();
  if (told != m_beyondEldTold)
  {
    m_beyondEldTold = told;
    const std::string keptFor =
        kept ? "'" + kept->device + "' (" +
                   (kept->identity.Known() ? kept->identity.Describe()
                                           : std::string("no display named")) +
                   ")"
             : std::string("no output");
    switch (why)
    {
      case INTERNAL::BeyondEldWhy::APPLIES:
        CLog::Log(LOGWARNING,
                  "ActiveAE - \"Multichannel PCM whatever the display declares\" is on for '{}' "
                  "({}): PCM goes out in the channels of \"Number of channels\", whatever its "
                  "display declares, and the kernel is asked to open the output for them; if the "
                  "display, adaptor or receiver does not take them, the sound is silent or mixed "
                  "wrong",
                  key, now.Known() ? now.Describe() : std::string("no display named now"));
        break;
      case INTERNAL::BeyondEldWhy::OTHER_OUTPUT:
      case INTERNAL::BeyondEldWhy::OTHER_DISPLAY:
        CLog::Log(LOGINFO,
                  "ActiveAE - \"Multichannel PCM whatever the display declares\" is on for {}, "
                  "not for the audio output in use, '{}' ({}): its PCM keeps the channels its "
                  "display declares (turn the setting off and on again to keep it for this output)",
                  keptFor, key, now.Known() ? now.Describe() : std::string("no display named now"));
        break;
      case INTERNAL::BeyondEldWhy::NO_OUTPUT:
        CLog::Log(LOGINFO,
                  "ActiveAE - \"Multichannel PCM whatever the display declares\" is on, and no "
                  "audio output is in use to keep it for");
        break;
      case INTERNAL::BeyondEldWhy::OFF:
        break;
    }
  }
  return why == INTERNAL::BeyondEldWhy::APPLIES;
}

// Hades: PCM goes out in 16 bits to a display that declares PCM of fewer than 24 bits
// (AE::PCM::PcmIn16Bits(): a TV that declares 16 and 20 bits stayed silent with the 32-bit format,
// in which the HDA HDMI codec sends it 20). A display that declares 20 bits gets 16, the most that
// every display with audio takes. By the same audio data as the channels (DisplayAudioOf(): kept
// through a change of display mode), and turned off by the same "Limit PCM to what the display
// declares" (audiooutput.hadespcmlimit), for a display that takes more than it says.
void CActiveAE::LimitBitsToDisplay(unsigned int bits, bool kept)
{
  m_settings.pcmOutput.in16Bits = AE::PCM::PcmIn16Bits(bits);
  // in the log when it changes
  const std::string told =
      m_settings.pcmOutput.in16Bits
          ? m_settings.device + '|' + std::to_string(bits) + (kept ? "|kept" : "")
          : std::string();
  if (told != m_bitsLimitTold)
  {
    m_bitsLimitTold = told;
    if (!told.empty())
      CLog::Log(LOGINFO,
                "ActiveAE - the display of '{}' takes PCM of {} bits at most ({}): PCM goes out in "
                "16 bits, which every display with audio takes, not in the 32-bit format of the "
                "output (a display that declares 20 bits gets 16; \"Limit PCM to what the display "
                "declares\" off sends what the output offers)",
                m_settings.device, bits,
                kept ? "the audio data it had last: it has none at this moment, as during a "
                       "change of display mode"
                     : "its audio data");
  }
}

AE::PCM::DisplayAudio CActiveAE::DisplayAudioOf(const std::string& device, bool* kept)
{
  if (kept)
    *kept = false;
  AE::PCM::DisplayAudio read;
  bool displayThere = false;
  if (!m_sink.GetDisplayAudio(device, read, displayThere))
    return {};

  const AESinkDevice dev = CAESinkFactory::ParseDevice(device);
  const AE::PCM::DisplayAudio used =
      AE::PCM::KeepWhileAway(read, displayThere, m_keptDisplayAudio[dev.driver + ':' + dev.name]);
  if (kept)
    *kept = !displayThere && !(used == AE::PCM::DisplayAudio{});
  return used;
}

std::string CActiveAE::ResolveOutput(const std::string& device,
                                     const std::string& followedBefore,
                                     bool passthrough,
                                     std::string* followedOut,
                                     bool* missingOut,
                                     bool* familyListedOut,
                                     INTERNAL::DisplayInUseChoice* choiceOut) const
{
  bool missing = false;
  bool familyListed = false;
  // Hades: decided by the displays first (INTERNAL::OutputForDisplayInUse())
  const INTERNAL::SoundDisplays displays = DisplaysFor(device, passthrough);
  INTERNAL::DisplayInUseChoice choice = INTERNAL::DisplayInUseChoice::NONE;
  const std::string followed = m_sink.FollowDisplay(device, followedBefore, passthrough, &missing,
                                                    &familyListed, &displays, &choice);
  if (choiceOut)
    *choiceOut = choice;

  // Hades: a configured output that is not there, and that is not followed away from: the output
  // in its place is chosen before the formats are asked (INTERNAL::OutputForSetting()), unless the
  // other outputs of its family are there
  std::string fallback;
  if (followed == device && missing && !familyListed)
    fallback = m_sink.FallbackOutput(passthrough);
  std::string used =
      INTERNAL::OutputForSetting(device, followed, missing, familyListed, fallback);

  if (followedOut)
    *followedOut = followed;
  if (missingOut)
    *missingOut = missing;
  if (familyListedOut)
    *familyListedOut = familyListed;
  return used;
}

std::string CActiveAE::FollowDisplay(const std::string& device,
                                     std::string& followedBefore,
                                     std::string& inPlaceBefore,
                                     bool passthrough) const
{
  std::string followed;
  bool missing = false;
  bool familyListed = false;
  INTERNAL::DisplayInUseChoice choice = INTERNAL::DisplayInUseChoice::NONE;
  const std::string used = ResolveOutput(device, followedBefore, passthrough, &followed, &missing,
                                         &familyListed, &choice);
  if (followed != device && followed != followedBefore)
  {
    const char* kind = passthrough ? "passthrough" : "audio";
    const INTERNAL::SoundDisplays displays = DisplaysFor(device, passthrough);
    switch (choice)
    {
      case INTERNAL::DisplayInUseChoice::REMEMBERED:
        CLog::Log(LOGINFO,
                  "ActiveAE - the configured {} output '{}' was chosen with the display {}, which "
                  "is on '{}' now: using that output (the setting is not changed)",
                  kind, device, displays.remembered.Describe(), followed);
        break;
      case INTERNAL::DisplayInUseChoice::DISPLAY_IN_USE:
        if (displays.chosenByUser && !displays.rememberedChosen)
          CLog::Log(LOGINFO,
                    "ActiveAE - the configured {} output '{}' is not the output of the display in "
                    "use, {}: using '{}', the output of that display, because only the display in "
                    "use is lit; the display it is kept with, {}, was the one its number had when "
                    "it was first seen, which may not be the one chosen (the setting is not "
                    "changed; choose the output again in System > Audio to keep its sound on it)",
                    kind, device, displays.driven.Describe(), followed,
                    displays.remembered.Known() ? displays.remembered.Describe()
                                                : std::string("none"));
        else if (displays.chosenByUser)
          CLog::Log(LOGINFO,
                    "ActiveAE - the configured {} output '{}' was chosen in the settings, and its "
                    "device ({}) is on no output now: using '{}', the output of the display in "
                    "use, {}, until it is there again (the setting is not changed; the Expert "
                    "setting \"Keep the display of the audio output on\" in System > Audio keeps "
                    "the chosen output meanwhile)",
                    kind, device,
                    displays.remembered.Known() ? displays.remembered.Describe()
                                                : std::string("no display known"),
                    followed, displays.driven.Describe());
        else
          CLog::Log(LOGINFO,
                    "ActiveAE - the configured {} output '{}' is not the output of the display in "
                    "use, {}: using '{}', the output of that display, because only the display in "
                    "use is lit (the setting is not changed; the Expert setting \"Keep the display "
                    "of the audio output on\" in System > Audio keeps another one on for its "
                    "sound)",
                    kind, device, displays.driven.Describe(), followed);
        break;
      case INTERNAL::DisplayInUseChoice::USER_OUTPUT:
      case INTERNAL::DisplayInUseChoice::KEPT_WHILE_AWAY:
      case INTERNAL::DisplayInUseChoice::NONE:
        CLog::Log(LOGINFO,
                  "ActiveAE - the configured {} output '{}' {}: using '{}', the only output with "
                  "a display (the setting is not changed)",
                  kind, device, missing ? "is not there in this start" : "has no display attached",
                  followed);
        break;
    }
  }

  // Hades: how the setting is decided, when it changes (issue #43: the passthrough output went to
  // another output than the audio output, both settings on the same output, and the log did not
  // say what each setting was kept with)
  {
    bool tookOther = false;
    const INTERNAL::SoundDisplays displays = DisplaysFor(device, passthrough, &tookOther);
    const std::string state =
        device + '|' + used + '|' + displays.remembered.Describe() + '|' +
        std::to_string(displays.rememberedChosen) + std::to_string(displays.chosenByUser) +
        std::to_string(displays.lightOthers) + std::to_string(tookOther) + '|' +
        std::to_string(static_cast<int>(choice)) + '|' + displays.driven.Describe();
    std::string& told = m_followTold[passthrough ? 1 : 0];
    if (state != told)
    {
      told = state;
      CLog::Log(LOGINFO,
                "ActiveAE - the {} output of the settings, '{}', is {}, kept with {}{}; the "
                "display in use is {}; \"Keep the display of the audio output on\" is {}: its "
                "sound goes to '{}'{}",
                passthrough ? "passthrough" : "audio", device,
                displays.chosenByUser ? "the user's choice"
                                      : "not known to be the user's choice (put there by Hades, "
                                        "or chosen before the displays were kept)",
                displays.remembered.Known() ? displays.remembered.Describe()
                                            : std::string("no display"),
                !displays.remembered.Known() ? ""
                : tookOther ? " (as the user chose it in the other device setting, which names the "
                              "same output)"
                : displays.rememberedChosen ? " (as the user chose it)"
                                            : " (the display it had when it was first seen)",
                displays.driven.Describe(), displays.lightOthers ? "on" : "off", used,
                choice == INTERNAL::DisplayInUseChoice::KEPT_WHILE_AWAY
                    ? " (its display is away at this moment; it stays the output, chosen and kept "
                      "on for its sound)"
                    : "");
    }
  }

  // Hades: the user's output kept for its own device, which is not the display in use (issue #24);
  // said once for each output and device
  {
    std::string& told = m_userOutputTold[passthrough ? 1 : 0];
    if (choice == INTERNAL::DisplayInUseChoice::USER_OUTPUT)
    {
      const INTERNAL::SoundDisplays displays = DisplaysFor(device, passthrough);
      const std::string now = device + ' ' + displays.remembered.Describe();
      if (now != told)
        CLog::Log(LOGINFO,
                  "ActiveAE - the configured {} output '{}' was chosen in the settings and has its "
                  "own device, {}, which is not the display in use ({}): it keeps the sound, and "
                  "its graphics output is kept on, black, for it",
                  passthrough ? "passthrough" : "audio", device,
                  displays.remembered.Known() ? displays.remembered.Describe()
                                              : std::string("a display not known"),
                  displays.driven.Describe());
      told = now;
    }
    else
      told.clear();
  }

  // What a setting follows is kept apart from the device in use, which can also be the configured
  // output, or what ValidateOutputDevices() took for a device that is not there: neither may be
  // kept against a change of the setting while no output has a display.
  followedBefore = followed != device ? followed : std::string();

  // What was logged of a configured output that is not there: the output in its place, or the
  // configured output itself while the other outputs of its family are there
  const std::string told = used != followed                                   ? used
                           : missing && familyListed && followed == device ? device
                                                                             : std::string();
  if (told != inPlaceBefore && !told.empty())
  {
    if (used != followed)
      CLog::Log(LOGINFO,
                "ActiveAE - the configured {} output '{}' is not there in this start, nor any "
                "output of its kind on its card: using '{}' in its place, the first output (the "
                "setting is not changed)",
                passthrough ? "passthrough" : "audio", device, used);
    else
      CLog::Log(LOGINFO,
                "ActiveAE - the configured {} output '{}' was not listed with the other outputs "
                "of its card (it could not be opened then): it stays the output, and no other "
                "output of that card is taken for it",
                passthrough ? "passthrough" : "audio", device);
  }
  inPlaceBefore = told;
  return used;
}

void CActiveAE::ValidateOutputDevices(bool saveChanges)
{
  // Hades: an output that is not listed while the other outputs of its kind on its card are (one
  // that could not be opened when they were listed) is not validated to another output of that
  // card, which Kodi took for the same device by the name of the card, nor saved so: that is
  // another display. FollowDisplay() keeps it, and the sink tries it.
  std::string device = m_sink.IsMissingBesideItsFamily(m_settings.device)
                           ? std::string()
                           : m_sink.ValidateOuputDevice(m_settings.device, false);

  if (!device.empty() && device != m_settings.device)
  {
    CLog::LogF(LOGWARNING, "audio output device setting has been updated from '{}' to '{}'",
               m_settings.device, device);

    const AESinkDevice oldDevice = CAESinkFactory::ParseDevice(m_settings.device);
    const AESinkDevice newDevice = CAESinkFactory::ParseDevice(device);

    m_settings.device = device;

    if (saveChanges && newDevice.IsSameDeviceAs(oldDevice))
    {
      const auto settings = CServiceBroker::GetSettingsComponent()->GetSettings();
      if (settings)
      {
        // Hades: the same output under its name now, still put there without the user when it
        // was (INTERNAL::ChosenByUser())
        if (!INTERNAL::ChosenByUser(
                settings->GetString(CSettings::SETTING_AUDIOOUTPUT_AUDIODEVICE),
                settings->GetString(CSettings::SETTING_AUDIOOUTPUT_HADESAUTODEVICE)))
          CActiveAESettings::SetAutomaticOutput(CSettings::SETTING_AUDIOOUTPUT_AUDIODEVICE,
                                                CSettings::SETTING_AUDIOOUTPUT_HADESAUTODEVICE,
                                                m_settings.device);
        else
          settings->SetString(CSettings::SETTING_AUDIOOUTPUT_AUDIODEVICE, m_settings.device);
        settings->Save();
        CLog::LogF(LOGDEBUG, "the change of the audio output device setting has been saved");
      }
    }
  }

  device = m_sink.IsMissingBesideItsFamily(m_settings.passthroughdevice)
               ? std::string()
               : m_sink.ValidateOuputDevice(m_settings.passthroughdevice, true);

  if (!device.empty() && device != m_settings.passthroughdevice)
  {
    CLog::LogF(LOGWARNING, "passthrough output device setting has been updated from '{}' to '{}'",
               m_settings.passthroughdevice, device);

    const AESinkDevice oldDevice = CAESinkFactory::ParseDevice(m_settings.passthroughdevice);
    const AESinkDevice newDevice = CAESinkFactory::ParseDevice(device);

    m_settings.passthroughdevice = device;

    if (saveChanges && newDevice.IsSameDeviceAs(oldDevice))
    {
      const auto settings = CServiceBroker::GetSettingsComponent()->GetSettings();
      if (settings)
      {
        if (!INTERNAL::ChosenByUser(
                settings->GetString(CSettings::SETTING_AUDIOOUTPUT_PASSTHROUGHDEVICE),
                settings->GetString(CSettings::SETTING_AUDIOOUTPUT_HADESAUTOPASSTHROUGHDEVICE)))
          CActiveAESettings::SetAutomaticOutput(
              CSettings::SETTING_AUDIOOUTPUT_PASSTHROUGHDEVICE,
              CSettings::SETTING_AUDIOOUTPUT_HADESAUTOPASSTHROUGHDEVICE,
              m_settings.passthroughdevice);
        else
          settings->SetString(CSettings::SETTING_AUDIOOUTPUT_PASSTHROUGHDEVICE,
                              m_settings.passthroughdevice);
        settings->Save();
        CLog::LogF(LOGDEBUG, "the change of the passthrough output device setting has been saved");
      }
    }
  }
}

void CActiveAE::HandleDeviceCountChange(const std::string& driver, bool defaultDeviceChanged)
{
  if (defaultDeviceChanged)
    CLog::LogF(LOGDEBUG, "default device change event");
  else
    CLog::LogF(LOGDEBUG, "device count change event from driver: {}",
               driver.empty() ? "all drivers" : driver);

  const std::string currentDriver = m_openedDriver;
  const std::string currentDevice = m_openedDevice;

  m_sink.EnumerateSinkList(true, driver);
  // Hades: a setting that the user has not chosen takes the output of the display first (a TV
  // turned on after Kodi started: its output appears with a display now)
  ChooseOutputsForTheDisplay();
  // Hades: ... and the display of a setting is kept once its output has one (RememberDisplays())
  RememberDisplays();
  // Hades: ... and what is known of the outputs now, also where the sink stays as it is (below):
  // an output that was not listed, or had no display, when the audio engine last said its outputs
  // (an HDMI output whose ELD came after the sink opened) has them now, for the windowing system
  // and for the speakers that the player information shows (SpeakerPlan.h)
  PublishSoundOutputs();

  const bool passthrough = m_mode == MODE_RAW;
  // Hades: decided with the output that the settings give with the outputs listed again (the
  // configured one, the one it follows to, or the one in its place while it is not there:
  // ResolveOutput()), not with the device that the last LoadSettings() chose with the outputs as
  // they were: a configured output that comes back (Bluetooth headphones turned on) is the
  // preferred one again, and an output in its place that stays is not reopened.
  const auto settings = CServiceBroker::GetSettingsComponent()->GetSettings();
  const std::string configuredDevice = ResolveOutput(
      settings->GetString(passthrough ? CSettings::SETTING_AUDIOOUTPUT_PASSTHROUGHDEVICE
                                      : CSettings::SETTING_AUDIOOUTPUT_AUDIODEVICE),
      passthrough ? m_followedPassthroughDevice : m_followedDevice, passthrough);
  const AESinkDevice configured = CAESinkFactory::ParseDevice(configuredDevice);
  const std::string validatedDevice = m_sink.ValidateOuputDevice(configuredDevice, passthrough);
  const AESinkDevice validated = CAESinkFactory::ParseDevice(validatedDevice);

  const INTERNAL::DeviceChangeDecision decision{
      m_sink.DeviceExist(currentDriver, currentDevice),
      defaultDeviceChanged,
      m_currentDeviceFollowsDefault,
      IsDefaultDevice(configured),
      !validatedDevice.empty() && IsPreferredDeviceAvailable(configured, validated),
      IsSameDevice(currentDriver, currentDevice, validated)};

  if (!INTERNAL::ShouldReconfigure(decision))
  {
    // Hades: the output stays open, and its display can be known only now or be another one
    m_chain.Move(EqualizerPlace());
    SayEqualizer();
    return;
  }

  UnconfigureSink();
  LoadSettings();
  ValidateOutputDevices(false);
  m_extErrorRetries = 0;
  m_extError = false;
  Configure();
  if (!m_extError)
  {
    m_state = AE_TOP_CONFIGURED_PLAY;
    m_extTimeout = 0ms;
  }
  else
  {
    m_state = AE_TOP_ERROR;
    m_extTimeout = 500ms;
  }
}

void CActiveAE::Start()
{
  Create();
  Message *reply;
  if (m_controlPort.SendOutMessageSync(CActiveAEControlProtocol::INIT, &reply, 10s))
  {
    bool success = reply->signal == CActiveAEControlProtocol::ACC;
    reply->Release();
    if (!success)
    {
      CLog::Log(LOGERROR, "ActiveAE::{} - returned error", __FUNCTION__);
    }
  }
  else
  {
    CLog::Log(LOGERROR, "ActiveAE::{} - failed to init", __FUNCTION__);
  }

  m_inMsgEvent.Reset();
}

void CActiveAE::EnumerateOutputDevices(AEDeviceList &devices, bool passthrough)
{
  m_sink.EnumerateOutputDevices(devices, passthrough);
}

std::string CActiveAE::OutputOfTheDisplay(bool passthrough)
{
  INTERNAL::DisplayOutputFound found = INTERNAL::DisplayOutputFound::NONE;
  return m_sink.OutputOfTheDisplay(passthrough, KODI::UTILS::CDrivenDisplay::Get(), found);
}

void CActiveAE::OnSettingsChange()
{
  m_controlPort.SendOutMessage(CActiveAEControlProtocol::RECONFIGURE);
}

bool CActiveAE::SupportsRaw(AEAudioFormat &format)
{
  // Hades: the settings as they are now, not as the engine last loaded them (m_settings, written
  // by the engine's thread): a player that asks right after a change during playback (it learns of
  // it from AudioSettingsWatch.h) gets the new answer, whichever thread runs first
  const std::shared_ptr<CSettings> settings = CServiceBroker::GetSettingsComponent()->GetSettings();

  // check if passthrough is enabled
  if (!settings->GetBool(CSettings::SETTING_AUDIOOUTPUT_PASSTHROUGH))
    return false;

  // fixed config disabled passthrough
  if (settings->GetInt(CSettings::SETTING_AUDIOOUTPUT_CONFIG) == AE_CONFIG_FIXED)
    return false;

  // check if the format is enabled in settings
  const bool ac3 = settings->GetBool(CSettings::SETTING_AUDIOOUTPUT_AC3PASSTHROUGH);
  const bool dts = settings->GetBool(CSettings::SETTING_AUDIOOUTPUT_DTSPASSTHROUGH);
  const bool eac3 = settings->GetBool(CSettings::SETTING_AUDIOOUTPUT_EAC3PASSTHROUGH);
  const bool truehd = settings->GetBool(CSettings::SETTING_AUDIOOUTPUT_TRUEHDPASSTHROUGH);
  const bool dtshd = settings->GetBool(CSettings::SETTING_AUDIOOUTPUT_DTSHDPASSTHROUGH);
  if (format.m_streamInfo.m_type == CAEStreamInfo::STREAM_TYPE_AC3 && !ac3)
    return false;
  if (format.m_streamInfo.m_type == CAEStreamInfo::STREAM_TYPE_DTS_512 && !dts)
    return false;
  if (format.m_streamInfo.m_type == CAEStreamInfo::STREAM_TYPE_DTS_1024 && !dts)
    return false;
  if (format.m_streamInfo.m_type == CAEStreamInfo::STREAM_TYPE_DTS_2048 && !dts)
    return false;
  if (format.m_streamInfo.m_type == CAEStreamInfo::STREAM_TYPE_DTSHD_CORE && !dts)
    return false;
  if (format.m_streamInfo.m_type == CAEStreamInfo::STREAM_TYPE_EAC3 && !eac3)
    return false;
  if (format.m_streamInfo.m_type == CAEStreamInfo::STREAM_TYPE_TRUEHD && !truehd)
    return false;
  if (format.m_streamInfo.m_type == CAEStreamInfo::STREAM_TYPE_DTSHD && !dtshd)
    return false;
  if (format.m_streamInfo.m_type == CAEStreamInfo::STREAM_TYPE_DTSHD_MA && !dtshd)
    return false;

  // (of the passthrough device that the engine took from the settings, see FollowDisplay();
  // before it has loaded them, of the configured one)
  std::string device;
  {
    std::unique_lock lock(m_passthroughInUseLock);
    device = m_passthroughInUse;
  }
  if (device.empty())
    device = CServiceBroker::GetSettingsComponent()->GetSettings()->GetString(
        CSettings::SETTING_AUDIOOUTPUT_PASSTHROUGHDEVICE);
  if (!m_sink.SupportsFormat(device, format))
    return false;

  return true;
}

bool CActiveAE::UsesDtsCoreFallback()
{
  // Hades: as it is now, as in SupportsRaw()
  return CServiceBroker::GetSettingsComponent()->GetSettings()->GetBool(
      CSettings::SETTING_AUDIOOUTPUT_DTSHDCOREFALLBACK);
}

bool CActiveAE::SupportsSilenceTimeout()
{
  return true;
}

bool CActiveAE::HasStereoAudioChannelCount()
{
  const std::shared_ptr<CSettings> settings = CServiceBroker::GetSettingsComponent()->GetSettings();
  const std::string device = settings->GetString(CSettings::SETTING_AUDIOOUTPUT_AUDIODEVICE);
  int numChannels = (m_sink.GetDeviceType(device) == AE_DEVTYPE_IEC958) ? AE_CH_LAYOUT_2_0 : settings->GetInt(CSettings::SETTING_AUDIOOUTPUT_CHANNELS);
  bool passthrough = settings->GetInt(CSettings::SETTING_AUDIOOUTPUT_CONFIG) == AE_CONFIG_FIXED ? false : settings->GetBool(CSettings::SETTING_AUDIOOUTPUT_PASSTHROUGH);
  return numChannels == AE_CH_LAYOUT_2_0 && !passthrough;
}

bool CActiveAE::HasHDAudioChannelCount()
{
  const std::shared_ptr<CSettings> settings = CServiceBroker::GetSettingsComponent()->GetSettings();
  const std::string device = settings->GetString(CSettings::SETTING_AUDIOOUTPUT_AUDIODEVICE);
  int numChannels = (m_sink.GetDeviceType(device) == AE_DEVTYPE_IEC958) ? AE_CH_LAYOUT_2_0 : settings->GetInt(CSettings::SETTING_AUDIOOUTPUT_CHANNELS);
  return numChannels > AE_CH_LAYOUT_5_1;
}

bool CActiveAE::SupportsQualityLevel(enum AEQuality level)
{
  if (level == AE_QUALITY_LOW || level == AE_QUALITY_MID || level == AE_QUALITY_HIGH)
    return true;

  return false;
}

bool CActiveAE::IsSettingVisible(const std::string &settingId)
{
  if (settingId == CSettings::SETTING_AUDIOOUTPUT_SAMPLERATE)
  {
    const std::shared_ptr<CSettings> settings = CServiceBroker::GetSettingsComponent()->GetSettings();
    if (m_sink.GetDeviceType(settings->GetString(CSettings::SETTING_AUDIOOUTPUT_AUDIODEVICE)) == AE_DEVTYPE_IEC958)
      return true;
    if (settings->GetInt(CSettings::SETTING_AUDIOOUTPUT_CONFIG) == AE_CONFIG_FIXED)
      return true;
  }
  else if (settingId == CSettings::SETTING_AUDIOOUTPUT_HADESPCMDIVIDE)
  {
    const auto settings = CServiceBroker::GetSettingsComponent()->GetSettings();
    const auto type =
        m_sink.GetDeviceType(settings->GetString(CSettings::SETTING_AUDIOOUTPUT_AUDIODEVICE));
    return type == AE_DEVTYPE_HDMI || type == AE_DEVTYPE_DP;
  }
  else if (settingId == CSettings::SETTING_AUDIOOUTPUT_CHANNELS)
  {
    if (m_sink.GetDeviceType(CServiceBroker::GetSettingsComponent()->GetSettings()->GetString(CSettings::SETTING_AUDIOOUTPUT_AUDIODEVICE)) != AE_DEVTYPE_IEC958)
      return true;
  }
  else if (settingId == CSettings::SETTING_AUDIOOUTPUT_PASSTHROUGH)
  {
    if (m_sink.HasPassthroughDevice() && CServiceBroker::GetSettingsComponent()->GetSettings()->GetInt(CSettings::SETTING_AUDIOOUTPUT_CONFIG) != AE_CONFIG_FIXED)
      return true;
  }
  else if (settingId == CSettings::SETTING_AUDIOOUTPUT_DTSPASSTHROUGH)
  {
    AEAudioFormat format;
    format.m_dataFormat = AE_FMT_RAW;
    format.m_streamInfo.m_type = CAEStreamInfo::STREAM_TYPE_DTS_512;
    format.m_sampleRate = 48000;
    const std::shared_ptr<CSettings> settings = CServiceBroker::GetSettingsComponent()->GetSettings();
    if (m_sink.SupportsFormat(settings->GetString(CSettings::SETTING_AUDIOOUTPUT_PASSTHROUGHDEVICE), format) &&
        settings->GetInt(CSettings::SETTING_AUDIOOUTPUT_CONFIG) != AE_CONFIG_FIXED)
      return true;
  }
  else if (settingId == CSettings::SETTING_AUDIOOUTPUT_TRUEHDPASSTHROUGH)
  {
    AEAudioFormat format;
    format.m_dataFormat = AE_FMT_RAW;
    format.m_streamInfo.m_type = CAEStreamInfo::STREAM_TYPE_TRUEHD;
    format.m_streamInfo.m_sampleRate = 192000;
    const std::shared_ptr<CSettings> settings = CServiceBroker::GetSettingsComponent()->GetSettings();
    if (m_sink.SupportsFormat(settings->GetString(CSettings::SETTING_AUDIOOUTPUT_PASSTHROUGHDEVICE), format) &&
        settings->GetInt(CSettings::SETTING_AUDIOOUTPUT_CONFIG) != AE_CONFIG_FIXED)
      return true;
  }
  else if (settingId == CSettings::SETTING_AUDIOOUTPUT_DTSHDPASSTHROUGH)
  {
    AEAudioFormat format;
    format.m_dataFormat = AE_FMT_RAW;
    format.m_streamInfo.m_type = CAEStreamInfo::STREAM_TYPE_DTSHD;
    const std::shared_ptr<CSettings> settings = CServiceBroker::GetSettingsComponent()->GetSettings();
    if (m_sink.SupportsFormat(settings->GetString(CSettings::SETTING_AUDIOOUTPUT_PASSTHROUGHDEVICE), format) &&
        settings->GetInt(CSettings::SETTING_AUDIOOUTPUT_CONFIG) != AE_CONFIG_FIXED)
      return true;
  }
  else if (settingId == CSettings::SETTING_AUDIOOUTPUT_EAC3PASSTHROUGH)
  {
    AEAudioFormat format;
    format.m_dataFormat = AE_FMT_RAW;
    format.m_streamInfo.m_type = CAEStreamInfo::STREAM_TYPE_EAC3;
    const std::shared_ptr<CSettings> settings = CServiceBroker::GetSettingsComponent()->GetSettings();
    if (m_sink.SupportsFormat(settings->GetString(CSettings::SETTING_AUDIOOUTPUT_PASSTHROUGHDEVICE), format) &&
        settings->GetInt(CSettings::SETTING_AUDIOOUTPUT_CONFIG) != AE_CONFIG_FIXED)
      return true;
  }
  else if (settingId == CSettings::SETTING_AUDIOOUTPUT_STEREOUPMIX)
  {
    if (m_sink.HasPassthroughDevice() ||
        CServiceBroker::GetSettingsComponent()->GetSettings()->GetInt(CSettings::SETTING_AUDIOOUTPUT_CHANNELS) > AE_CH_LAYOUT_2_0)
    return true;
  }
  // Hades: shown where "Number of channels" asks for more than 2.0 (for 2.0 and S/PDIF, "Enable Dolby
  // Digital transcoding" is the setting)
  else if (settingId == CSettings::SETTING_AUDIOOUTPUT_HADESSURROUNDTODOLBY)
  {
    const std::shared_ptr<CSettings> settings = CServiceBroker::GetSettingsComponent()->GetSettings();
    if (m_sink.HasPassthroughDevice() &&
        settings->GetInt(CSettings::SETTING_AUDIOOUTPUT_CONFIG) != AE_CONFIG_FIXED &&
        settings->GetInt(CSettings::SETTING_AUDIOOUTPUT_CHANNELS) > AE_CH_LAYOUT_2_0 &&
        m_sink.GetDeviceType(settings->GetString(CSettings::SETTING_AUDIOOUTPUT_AUDIODEVICE)) !=
            AE_DEVTYPE_IEC958)
      return true;
  }
  else if (settingId == CSettings::SETTING_AUDIOOUTPUT_AC3TRANSCODE)
  {
    const std::shared_ptr<CSettings> settings = CServiceBroker::GetSettingsComponent()->GetSettings();
    if (m_sink.HasPassthroughDevice() &&
        settings->GetBool(CSettings::SETTING_AUDIOOUTPUT_AC3PASSTHROUGH) &&
        settings->GetInt(CSettings::SETTING_AUDIOOUTPUT_CONFIG) != AE_CONFIG_FIXED &&
        (settings->GetInt(CSettings::SETTING_AUDIOOUTPUT_CHANNELS) <= AE_CH_LAYOUT_2_0 || m_sink.GetDeviceType(settings->GetString(CSettings::SETTING_AUDIOOUTPUT_AUDIODEVICE)) == AE_DEVTYPE_IEC958))
      return true;
  }
  return false;
}

void CActiveAE::Shutdown()
{
  Dispose();
}

bool CActiveAE::Suspend()
{
  return m_controlPort.SendOutMessage(CActiveAEControlProtocol::SUSPEND);
}

bool CActiveAE::Resume()
{
  Message *reply;
  if (m_controlPort.SendOutMessageSync(CActiveAEControlProtocol::INIT, &reply, 5s))
  {
    bool success = reply->signal == CActiveAEControlProtocol::ACC;
    reply->Release();
    if (!success)
    {
      CLog::Log(LOGERROR, "ActiveAE::{} - returned error", __FUNCTION__);
      return false;
    }
  }
  else
  {
    CLog::Log(LOGERROR, "ActiveAE::{} - failed to init", __FUNCTION__);
    return false;
  }

  m_inMsgEvent.Reset();
  return true;
}

bool CActiveAE::IsSuspended()
{
  return m_stats.IsSuspended();
}

bool CActiveAE::YieldDevice()
{
  return SendYieldDevice(true);
}

bool CActiveAE::ReclaimDevice()
{
  return SendYieldDevice(false);
}

bool CActiveAE::SendYieldDevice(bool yield)
{
  Message* reply = nullptr;
  if (!m_controlPort.SendOutMessageSync(CActiveAEControlProtocol::YIELDDEVICE, &reply, 2s, &yield,
                                        sizeof(bool)))
  {
    CLog::LogF(LOGERROR, "timed out");
    return false;
  }

  const bool success = reply->signal == CActiveAEControlProtocol::ACC;
  reply->Release();
  return success;
}

float CActiveAE::GetVolume()
{
  return m_aeVolume;
}

void CActiveAE::SetVolume(const float volume)
{
  m_aeVolume = std::max( 0.0f, std::min(1.0f, volume));
  m_controlPort.SendOutMessage(CActiveAEControlProtocol::VOLUME, &m_aeVolume, sizeof(float));
}

void CActiveAE::SetMute(const bool enabled)
{
  m_aeMuted = enabled;
  m_controlPort.SendOutMessage(CActiveAEControlProtocol::MUTE, &m_aeMuted, sizeof(bool));
}

bool CActiveAE::IsMuted()
{
  return m_aeMuted;
}

void CActiveAE::KeepConfiguration(unsigned int millis)
{
  unsigned int timeMs = millis;
  m_controlPort.SendOutMessage(CActiveAEControlProtocol::KEEPCONFIG, &timeMs, sizeof(unsigned int));
}

void CActiveAE::DeviceChange()
{
  m_controlPort.SendOutMessage(CActiveAEControlProtocol::DEVICECHANGE);
}

void CActiveAE::EldChange(bool asListed, bool away)
{
  // (Hades: on the thread of ALSA's control events: a message, as DeviceChange() sends, marked; where
  // the engine is neither suspended for a lost display nor configured it is any device change event)
  const uint8_t mark = asListed ? DEVICE_CHANGE_ELD_AS_LISTED
                       : away   ? DEVICE_CHANGE_ELD_AWAY
                                : DEVICE_CHANGE_ELD_CHANGED;
  m_controlPort.SendOutMessage(CActiveAEControlProtocol::DEVICECHANGE, &mark, sizeof(mark));
}

void CActiveAE::DeviceChangeWakeUp()
{
  // (on the thread of the timer: a message, as DeviceChange() sends)
  m_controlPort.SendOutMessage(CActiveAEControlProtocol::DEVICECHANGE, &DEVICE_CHANGE_WAKE_UP,
                               sizeof(DEVICE_CHANGE_WAKE_UP));
}

void CActiveAE::EldAwayWakeUp()
{
  // (on the thread of the timer)
  m_controlPort.SendOutMessage(CActiveAEControlProtocol::DEVICECHANGE, &DEVICE_CHANGE_ELD_WAIT_OVER,
                               sizeof(DEVICE_CHANGE_ELD_WAIT_OVER));
}

INTERNAL::CEldAway::Then CActiveAE::EldThen(const Message& msg,
                                            std::chrono::steady_clock::time_point now)
{
  using Event = INTERNAL::CEldAway::Event;
  using Then = INTERNAL::CEldAway::Then;
  Event event = Event::OTHER;
  switch (msg.data ? msg.data[0] : 0)
  {
    case DEVICE_CHANGE_ELD_AS_LISTED:
      event = Event::AS_LISTED;
      break;
    case DEVICE_CHANGE_ELD_AWAY:
      event = Event::AWAY;
      break;
    case DEVICE_CHANGE_ELD_WAIT_OVER:
      event = Event::OVER;
      break;
    default:
      break;
  }
  Then then = m_extEldAway.Take(event, now);
  if (then == Then::WAIT_FROM_NOW)
  {
    // (one wake-up at a time: one set for a wait that ended before its time goes)
    m_extEldAwayTimer.Stop(true);
    if (m_extEldAwayTimer.Start(INTERNAL::CEldAway::WAIT))
      CLog::Log(LOGINFO,
                "CActiveAE - an ELD went away and no display was lost: it is waited for up to {} ms, "
                "with the output as it is",
                INTERNAL::CEldAway::WAIT.count());
    else
    {
      m_extEldAway.End();
      then = Then::LIST_AGAIN;
    }
  }
  return then;
}

void CActiveAE::KeepDeviceChangeWhileReconfiguring(int signal, const Message* msg)
{
  bool kept = false;
  const char* what = "a device change event";
  switch (signal)
  {
    case CActiveAEControlProtocol::DEVICECHANGE:
      kept = m_extReconfigureDeviceChanges.Device();
      break;
    case CActiveAEControlProtocol::DEFAULTDEVICECHANGE:
      kept = m_extReconfigureDeviceChanges.DefaultDevice();
      what = "a change of the default device";
      break;
    case CActiveAEControlProtocol::DEVICECOUNTCHANGE:
      kept = m_extReconfigureDeviceChanges.CountOf(
          msg && msg->data ? reinterpret_cast<const char*>(msg->data) : "");
      what = "a change of the devices of a driver";
      break;
    default:
      return;
  }
  if (kept)
    CLog::Log(LOGINFO,
              "CActiveAE - {} while the engine reconfigures: kept, and acted on once that is "
              "done",
              what);
}

void CActiveAE::SendKeptDeviceChanges()
{
  if (m_extReconfigureDeviceChanges.Empty())
    return;
  const auto kept = m_extReconfigureDeviceChanges.Take();
  CLog::Log(LOGINFO, "CActiveAE - the device change events kept while the engine reconfigured "
                     "are acted on now");
  if (kept.device)
    DeviceChange();
  if (kept.defaultDevice)
    DefaultDeviceChange();
  for (const std::string& driver : kept.drivers)
    DeviceCountChange(driver);
}

bool CActiveAE::KeepDeviceChangeForLater(std::chrono::steady_clock::time_point now)
{
  const auto wait =
      INTERNAL::CDeviceChangePace::Wait(m_extDeviceChangePace.Due().value_or(now), now);
  // (one wake-up at a time: one set before, for events that a listing covered since, goes)
  m_extDeviceChangeTimer.Stop(true);
  if (!m_extDeviceChangeTimer.Start(wait))
  {
    CLog::Log(LOGERROR, "CActiveAE - a device change event over the bound of a second: no "
                        "wake-up could be set for it, so it is acted on now");
    m_extDeviceChangePace.Covered();
    return false;
  }
  CLog::Log(LOGINFO,
            "CActiveAE - a device change event after {} listings of the outputs within a "
            "second: kept, and the outputs are listed again in {} ms, once for every event "
            "until then",
            INTERNAL::CDeviceChangePace::MOST, wait.count());
  return true;
}

void CActiveAE::DefaultDeviceChange()
{
  m_controlPort.SendOutMessage(CActiveAEControlProtocol::DEFAULTDEVICECHANGE);
}

void CActiveAE::DeviceCountChange(const std::string& driver)
{
  const char* name = driver.c_str();
  m_controlPort.SendOutMessage(CActiveAEControlProtocol::DEVICECOUNTCHANGE, name,
                               driver.length() + 1);
}

bool CActiveAE::GetCurrentSinkFormat(AEAudioFormat &SinkFormat)
{
  SinkFormat = m_stats.GetCurrentSinkFormat();
  return true;
}

// Hades: a GUI sound is mixed into the next packet of the engine, behind what is queued
// (MixSounds()): of the program that plays, or the silence that the device is kept open with
double CActiveAE::GetSoundDelay()
{
  if (m_stats.IsSuspended())
    return 0.0;
  AEDelayStatus status;
  m_stats.GetDelay(status);
  return std::max(status.GetDelay(), 0.0);
}

void CActiveAE::OnLostDisplay()
{
  Message *reply;
  if (m_controlPort.SendOutMessageSync(CActiveAEControlProtocol::DISPLAYLOST, &reply, 5s))
  {
    bool success = reply->signal == CActiveAEControlProtocol::ACC;
    reply->Release();
    if (!success)
    {
      CLog::Log(LOGERROR, "ActiveAE::{} - returned error", __FUNCTION__);
    }
  }
  else
  {
    CLog::Log(LOGERROR, "ActiveAE::{} - timed out", __FUNCTION__);
  }
}

void CActiveAE::OnResetDisplay()
{
  m_controlPort.SendOutMessage(CActiveAEControlProtocol::DISPLAYRESET);
}

void CActiveAE::OnAppFocusChange(bool focus)
{
  m_controlPort.SendOutMessage(CActiveAEControlProtocol::APPFOCUSED, &focus, sizeof(focus));
}

//-----------------------------------------------------------------------------
// Utils
//-----------------------------------------------------------------------------

uint8_t **CActiveAE::AllocSoundSample(SampleConfig &config, int &samples, int &bytes_per_sample, int &planes, int &linesize)
{
  uint8_t **buffer;
  planes = av_sample_fmt_is_planar(config.fmt) ? config.channels : 1;
  // (Hades: null until they are allocated)
  buffer = new uint8_t*[std::max(planes, 1)]();

  // align buffer to 16 in order to be compatible with sse in CAEConvert
  if (av_samples_alloc(buffer, &linesize, config.channels, samples, config.fmt, 16) < 0)
  {
    samples = 0;
    linesize = 0;
  }
  bytes_per_sample = av_get_bytes_per_sample(config.fmt);
  return buffer;
}

void CActiveAE::FreeSoundSample(uint8_t **data)
{
  av_freep(data);
  delete [] data;
}

bool CActiveAE::CompareFormat(const AEAudioFormat& lhs, const AEAudioFormat& rhs)
{
  if (lhs.m_channelLayout != rhs.m_channelLayout ||
      lhs.m_dataFormat != rhs.m_dataFormat ||
      lhs.m_sampleRate != rhs.m_sampleRate)
    return false;
  else if (lhs.m_dataFormat == AE_FMT_RAW && rhs.m_dataFormat == AE_FMT_RAW &&
           lhs.m_streamInfo.m_type != rhs.m_streamInfo.m_type)
    return false;
  // Hades: and the DTS repetition period, which the sink packs a burst with (see
  // CAudioSinkAE::IsValidFormat())
  else if (lhs.m_dataFormat == AE_FMT_RAW && rhs.m_dataFormat == AE_FMT_RAW &&
           lhs.m_streamInfo.m_dtsPeriod != rhs.m_streamInfo.m_dtsPeriod)
    return false;
  else
    return true;
}

//-----------------------------------------------------------------------------
// GUI Sounds
//-----------------------------------------------------------------------------

namespace
{
//! Hades: the mask of a layout, for as many channels as it has, or 0 (only a layout of FFmpeg's
//! order has one; any other gets the default one for its channels)
uint64_t SoundLayoutMask(const AVChannelLayout& channels)
{
  if (const uint64_t mask = CAEUtil::GetAVLayoutMask(channels))
    return mask;

  AVChannelLayout layout = {};
  av_channel_layout_default(&layout, channels.nb_channels);
  const uint64_t mask = CAEUtil::GetAVLayoutMask(layout);
  av_channel_layout_uninit(&layout);
  return mask;
}
} // unnamed namespace

/**
 * load sound from an audio file and store original format
 * register the sound in ActiveAE
 * later when the engine is idle it will convert the sound to sink format
 */

IAE::SoundPtr CActiveAE::MakeSound(const std::string& file)
{
  AVFormatContext *fmt_ctx = nullptr;
  AVCodecContext *dec_ctx = nullptr;
  AVIOContext *io_ctx;
  const AVInputFormat* io_fmt = nullptr;
  const AVCodec* dec = nullptr;
  SampleConfig config{};

  // No custom deleter until sound is registered
  auto sound = std::make_unique<CActiveAESound>(file, this);
  if (!sound->Prepare())
  {
    return nullptr;
  }
  int fileSize = sound->GetFileSize();

  int bufferSize = 4096;
  int blockSize = sound->GetChunkSize();
  if (blockSize > 1)
    bufferSize = blockSize;

  fmt_ctx = avformat_alloc_context();
  unsigned char* buffer = (unsigned char*)av_malloc(bufferSize);
  io_ctx = avio_alloc_context(buffer, bufferSize, 0, sound.get(), CActiveAESound::Read, NULL,
                              CActiveAESound::Seek);

  io_ctx->max_packet_size = bufferSize;

  if (!sound->IsSeekPossible())
  {
    io_ctx->seekable = 0;
    io_ctx->max_packet_size = 0;
  }

  fmt_ctx->pb = io_ctx;

  av_probe_input_buffer(io_ctx, &io_fmt, file.c_str(), nullptr, 0, 0);
  if (!io_fmt)
  {
    avformat_close_input(&fmt_ctx);
    if (io_ctx)
    {
      av_freep(&io_ctx->buffer);
      av_freep(&io_ctx);
    }
    return nullptr;
  }

  // find decoder
  if (avformat_open_input(&fmt_ctx, file.c_str(), nullptr, nullptr) == 0)
  {
    fmt_ctx->flags |= AVFMT_FLAG_NOPARSE;
    if (avformat_find_stream_info(fmt_ctx, nullptr) >= 0)
    {
      AVCodecID codecId = fmt_ctx->streams[0]->codecpar->codec_id;
      dec = avcodec_find_decoder(codecId);
      config.sample_rate = fmt_ctx->streams[0]->codecpar->sample_rate;
      config.channels = fmt_ctx->streams[0]->codecpar->ch_layout.nb_channels;
      config.channel_layout = SoundLayoutMask(fmt_ctx->streams[0]->codecpar->ch_layout);
    }
  }
  if (dec == nullptr)
  {
    avformat_close_input(&fmt_ctx);
    if (io_ctx)
    {
      av_freep(&io_ctx->buffer);
      av_freep(&io_ctx);
    }
    return nullptr;
  }

  dec_ctx = avcodec_alloc_context3(dec);
  dec_ctx->sample_rate = config.sample_rate;
  AVChannelLayout layout = {};
  if (!config.channel_layout)
    av_channel_layout_default(&layout, config.channels);
  else
    av_channel_layout_from_mask(&layout, config.channel_layout);
  av_channel_layout_copy(&dec_ctx->ch_layout, &layout);
  av_channel_layout_uninit(&layout);

  AVPacket* avpkt = av_packet_alloc();
  if (!avpkt)
    CLog::Log(LOGERROR, "CActiveAE::{} - av_packet_alloc failed: {}", __FUNCTION__,
              strerror(errno));

  AVFrame* decoded_frame = av_frame_alloc();
  if (!decoded_frame)
    CLog::Log(LOGERROR, "CActiveAE::{} - av_frame_alloc failed: {}", __FUNCTION__, strerror(errno));

  bool error = false;

  if (avpkt && decoded_frame && avcodec_open2(dec_ctx, dec, nullptr) >= 0)
  {
    bool init = false;

    // Hades: the sound has the format of its decoded frames, and each frame is checked
    const auto store = [&](const AVFrame& frame)
    {
      if (!init)
      {
        config.fmt = static_cast<AVSampleFormat>(frame.format);
        config.channels = frame.ch_layout.nb_channels;
        config.channel_layout = SoundLayoutMask(frame.ch_layout);
        config.bits_per_sample = dec_ctx->bits_per_coded_sample;
        const int frameSize = av_get_bytes_per_sample(config.fmt) * config.channels;
        if (frameSize <= 0)
          return false;
        sound->InitSound(true, config, fileSize / frameSize);
        init = true;
      }
      if (frame.format != config.fmt || frame.ch_layout.nb_channels != config.channels)
        return false;
      sound->StoreSound(true, frame.extended_data, frame.nb_samples, frame.linesize[0]);
      return true;
    };

    // decode until eof
    int ret;
    while (av_read_frame(fmt_ctx, avpkt) >= 0 && !error)
    {
      ret = avcodec_send_packet(dec_ctx, avpkt);
      if (ret < 0)
      {
        error = true;
        break;
      }

      while ((ret = avcodec_receive_frame(dec_ctx, decoded_frame)) == 0)
      {
        if (!store(*decoded_frame))
        {
          ret = AVERROR_INVALIDDATA;
          break;
        }
      }
      av_packet_unref(avpkt);

      if (ret < 0 && ret != AVERROR(EAGAIN))
      {
        error = true;
        break;
      }
    }
    ret = avcodec_send_packet(dec_ctx, nullptr);
    while ((ret = avcodec_receive_frame(dec_ctx, decoded_frame)) != AVERROR_EOF)
    {
      if (ret != 0 || !store(*decoded_frame))
      {
        error = true;
        break;
      }
    }
  }

  av_packet_free(&avpkt);
  av_frame_free(&decoded_frame);
  av_channel_layout_uninit(&dec_ctx->ch_layout);
  avcodec_free_context(&dec_ctx);
  avformat_close_input(&fmt_ctx);
  if (io_ctx)
  {
    av_freep(&io_ctx->buffer);
    av_freep(&io_ctx);
  }

  if (error)
  {
    return nullptr;
  }

  sound->Finish();

  // register sound
  auto* registered = sound.get();
  m_dataPort.SendOutMessage(CActiveAEDataProtocol::NEWSOUND, &registered, sizeof(registered));

  // transfer ownership to std::unique_ptr that unregisters the sound
  return {sound.release(), IAESoundDeleter(*this)};
}

IAE::SoundPtr CActiveAE::MakeContentSound(std::span<const int16_t> samples,
                                          unsigned int channels,
                                          unsigned int sampleRate)
{
  if (channels < 1 || channels > 2 || sampleRate == 0 || samples.size() < channels ||
      samples.size() / channels > CONTENT_SOUND_MAX_S * sampleRate)
    return nullptr;

  SampleConfig config{};
  config.fmt = AV_SAMPLE_FMT_S16;
  config.channels = static_cast<int>(channels);
  config.sample_rate = static_cast<int>(sampleRate);
  config.channel_layout = channels == 1 ? AV_CH_LAYOUT_MONO : AV_CH_LAYOUT_STEREO;
  config.bits_per_sample = 16;

  const int frames = static_cast<int>(samples.size() / channels);
  auto sound = std::make_unique<CActiveAESound>("", this);
  sound->SetContent();
  // (StoreSound() copies them: it does not write to what it is given)
  uint8_t* planes[1] = {reinterpret_cast<uint8_t*>(const_cast<int16_t*>(samples.data()))};
  if (!sound->InitSound(true, config, frames) || !sound->StoreSound(true, planes, frames, 0))
    return nullptr;

  auto* registered = sound.get();
  m_dataPort.SendOutMessage(CActiveAEDataProtocol::NEWSOUND, &registered, sizeof(registered));
  return {sound.release(), IAESoundDeleter(*this)};
}

void CActiveAE::FreeSound(IAESound *sound)
{
  auto* released = static_cast<CActiveAESound*>(sound);
  m_dataPort.SendOutMessage(CActiveAEDataProtocol::FREESOUND, &released, sizeof(released));
}

void CActiveAE::PlaySound(CActiveAESound *sound)
{
  m_dataPort.SendOutMessage(CActiveAEDataProtocol::PLAYSOUND, &sound, sizeof(CActiveAESound*));
}

void CActiveAE::StopSound(CActiveAESound *sound)
{
  m_controlPort.SendOutMessage(CActiveAEControlProtocol::STOPSOUND, &sound, sizeof(CActiveAESound*));
}

/**
 * resample sounds to destination format for mixing
 * destination format is either format of stream or
 * default sink format when no stream is playing
 */
void CActiveAE::ResampleSounds()
{
  if (m_settings.guisoundmode == AE_SOUND_OFF && !m_aeGUISoundForce)
    return;

  // Hades: while a stream runs and the sounds of the interface wait for it to end, only those of
  // what plays (PlayContentSound())
  const bool contentOnly =
      m_settings.guisoundmode == AE_SOUND_IDLE && !m_streams.empty() && !m_aeGUISoundForce;

  std::vector<CActiveAESound*>::iterator it;
  for (it = m_sounds.begin(); it != m_sounds.end(); ++it)
  {
    if (!(*it)->IsConverted() && (!contentOnly || (*it)->IsContent()))
    {
      ResampleSound(*it);
      // only do one sound, then yield to main loop
      break;
    }
  }
}

bool CActiveAE::ResampleSound(CActiveAESound *sound)
{
  SampleConfig orig_config, dst_config;
  uint8_t **dst_buffer;
  int dst_samples;

  if (m_mode == MODE_RAW || m_internalFormat.m_dataFormat == AE_FMT_INVALID)
    return false;

  if (!sound->GetSound(true))
    return false;

  orig_config = sound->GetSound(true)->config;

  dst_config.channel_layout = CAEUtil::GetAVChannelLayout(m_internalFormat.m_channelLayout);
  dst_config.channels = m_internalFormat.m_channelLayout.Count();
  dst_config.sample_rate = m_internalFormat.m_sampleRate;
  dst_config.fmt = CAEUtil::GetAVSampleFormat(m_internalFormat.m_dataFormat);
  dst_config.bits_per_sample = CAEUtil::DataFormatToUsedBits(m_internalFormat.m_dataFormat);
  dst_config.dither_bits = CAEUtil::DataFormatToDitherBits(m_internalFormat.m_dataFormat);

  AEChannel testChannel = sound->GetChannel();
  CAEChannelInfo outChannels;
  if (sound->GetSound(true)->config.channels == 1 && testChannel != AE_CH_NULL)
  {
    for (unsigned int out=0; out < m_internalFormat.m_channelLayout.Count(); out++)
    {
      if (m_internalFormat.m_channelLayout[out] == AE_CH_FC && testChannel != AE_CH_FC) /// To become center clear on position test ??????
        outChannels += AE_CH_FL;
      else if (m_internalFormat.m_channelLayout[out] == testChannel)
        outChannels += AE_CH_FC;
      else
        outChannels += m_internalFormat.m_channelLayout[out];
    }
  }

  std::unique_ptr<IAEResample> resampler =
      CAEResampleFactory::Create(AERESAMPLEFACTORY_QUICK_RESAMPLE);

  // Hades: a sound whose resampler does not open is converted to no samples: it stays silent,
  // once, instead of being mixed with a count of -1 (and converted again at each mix)
  const bool opened = resampler->Init(dst_config, orig_config, false, true, M_SQRT1_2, M_SQRT1_2,
                                      outChannels.Count() > 0 ? &outChannels : nullptr,
                                      m_settings.resampleQuality, false, 0.0f);
  if (!opened)
    CLog::Log(LOGERROR, "CActiveAE::{} - the resampler of a GUI sound did not open: it stays silent",
              __FUNCTION__);

  dst_samples = resampler->CalcDstSampleCount(sound->GetSound(true)->nb_samples,
                                              m_internalFormat.m_sampleRate,
                                              orig_config.sample_rate);

  dst_buffer = sound->InitSound(false, dst_config, dst_samples);
  if (!dst_buffer)
    return false;

  int samples = opened ? resampler->Resample(dst_buffer, dst_samples,
                                             sound->GetSound(true)->data,
                                             sound->GetSound(true)->nb_samples, 1.0)
                       : 0;

  sound->GetSound(false)->nb_samples = std::max(samples, 0);

  sound->SetConverted(true);
  return true;
}

//-----------------------------------------------------------------------------
// Streams
//-----------------------------------------------------------------------------

IAE::StreamPtr CActiveAE::MakeStream(AEAudioFormat& audioFormat,
                                     unsigned int options,
                                     IAEClockCallback* clock)
{
  if (audioFormat.m_dataFormat <= AE_FMT_INVALID || audioFormat.m_dataFormat >= AE_FMT_MAX)
  {
    return nullptr;
  }

  if (IsSuspended())
    return NULL;

  //! @todo pass number of samples in audio packet

  AEAudioFormat format = audioFormat;
  format.m_frames = format.m_sampleRate / 10;
  if (!CActiveAEBufferPool::HasPeriod(format))
  {
    CLog::Log(LOGERROR, "ActiveAE - cannot open a stream without a valid audio period");
    return nullptr;
  }

  if (format.m_dataFormat != AE_FMT_RAW)
  {
    format.m_frameSize = format.m_channelLayout.Count() *
                         (CAEUtil::DataFormatToBits(format.m_dataFormat) >> 3);
  }
  else
    format.m_frameSize = 1;

  MsgStreamNew msg;
  msg.format = format;
  msg.options = options;
  msg.clock = clock;

  Message *reply;
  if (m_dataPort.SendOutMessageSync(CActiveAEDataProtocol::NEWSTREAM, &reply, 10s, &msg,
                                    sizeof(MsgStreamNew)))
  {
    bool success = reply->signal == CActiveAEControlProtocol::ACC;
    if (success)
    {
      IAE::StreamPtr stream(*reinterpret_cast<CActiveAEStream**>(reply->data),
                            IAEStreamDeleter(*this));
      reply->Release();
      return stream;
    }
    reply->Release();
  }

  CLog::Log(LOGERROR, "ActiveAE::{} - could not create stream", __FUNCTION__);
  return NULL;
}

bool CActiveAE::FreeStream(IAEStream *stream, bool finish)
{
  // Hades: the stream is freed when the engine reads this, which may be after the return; the
  // player that gave its clock may be gone by then (CActiveAEStreamClock)
  if (const auto* aeStream = static_cast<CActiveAEStream*>(stream); aeStream && aeStream->m_pClock)
    aeStream->m_pClock->Release();

  MsgStreamFree msg;
  msg.stream = static_cast<CActiveAEStream*>(stream);
  msg.finish = finish;

  // Hades: a suspended engine (the display being reset, or the output yielded) reads no message of
  // its streams until it is back (m_extDeferData), and the caller waited the whole second for an
  // answer that could not come: the interface, when it closes a video while the display is reset.
  // The stream is freed when the engine is back, in its order after its packets, as it was after
  // that second.
  if (m_stats.IsSuspended())
  {
    m_dataPort.SendOutMessage(CActiveAEDataProtocol::FREESTREAM, &msg, sizeof(MsgStreamFree));
    CLog::Log(LOGINFO, "CActiveAE::FreeStream - the engine is suspended: the stream is freed "
                       "when it is back");
    return true;
  }

  Message *reply;
  if (m_dataPort.SendOutMessageSync(CActiveAEDataProtocol::FREESTREAM, &reply, 1s, &msg,
                                    sizeof(MsgStreamFree)))
  {
    bool success = reply->signal == CActiveAEControlProtocol::ACC;
    reply->Release();
    if (success)
    {
      return true;
    }
  }
  CLog::Log(LOGERROR, "CActiveAE::FreeStream - failed");
  return false;
}

bool CActiveAE::FlushStream(CActiveAEStream* stream, bool again)
{
  MsgStreamFlush msg;
  msg.stream = stream;
  msg.request = stream->m_flushRequest.Make();
  msg.again = again;

  Message *reply;
  if (m_controlPort.SendOutMessageSync(CActiveAEControlProtocol::FLUSHSTREAM, &reply, 1s, &msg,
                                       sizeof(MsgStreamFlush)))
  {
    const bool success = reply->signal == CActiveAEControlProtocol::ACC;
    reply->Release();
    if (!success)
    {
      CLog::Log(LOGERROR, "CActiveAE::FlushStream - failed");
    }
    return success;
  }

  // Hades: not answered in time (see CFlushRequest)
  if (stream->m_flushRequest.TakeBack())
  {
    if (!again)
      CLog::Log(LOGINFO,
                "CActiveAE::FlushStream - the engine is busy (it opens its output, or "
                "lists the devices): the stream is flushed before anything is added to it");
    return false;
  }
  while (!stream->m_flushRequest.WaitFinished(100ms))
  {
    if (m_bStop)
      return false;
  }
  return true;
}

void CActiveAE::PauseStream(CActiveAEStream *stream, bool pause)
{
  //! @todo pause sink, needs api change
  if (pause)
    m_controlPort.SendOutMessage(CActiveAEControlProtocol::PAUSESTREAM,
                                   &stream, sizeof(CActiveAEStream*));
  else
    m_controlPort.SendOutMessage(CActiveAEControlProtocol::RESUMESTREAM,
                                   &stream, sizeof(CActiveAEStream*));
}

void CActiveAE::SetStreamAmplification(CActiveAEStream *stream, float amplify)
{
  MsgStreamParameter msg;
  msg.stream = stream;
  msg.parameter.float_par = amplify;
  m_controlPort.SendOutMessage(CActiveAEControlProtocol::STREAMAMP,
                                     &msg, sizeof(MsgStreamParameter));
}

void CActiveAE::SetStreamReplaygain(CActiveAEStream *stream, float rgain)
{
  MsgStreamParameter msg;
  msg.stream = stream;
  msg.parameter.float_par = rgain;
  m_controlPort.SendOutMessage(CActiveAEControlProtocol::STREAMRGAIN,
                                     &msg, sizeof(MsgStreamParameter));
}

void CActiveAE::SetStreamVolume(CActiveAEStream *stream, float volume)
{
  MsgStreamParameter msg;
  msg.stream = stream;
  msg.parameter.float_par = volume;
  m_controlPort.SendOutMessage(CActiveAEControlProtocol::STREAMVOLUME,
                                     &msg, sizeof(MsgStreamParameter));
}

void CActiveAE::SetStreamResampleRatio(CActiveAEStream *stream, double ratio)
{
  MsgStreamParameter msg;
  msg.stream = stream;
  msg.parameter.double_par = ratio;
  m_controlPort.SendOutMessage(CActiveAEControlProtocol::STREAMRESAMPLERATIO,
                                     &msg, sizeof(MsgStreamParameter));
}

void CActiveAE::SetStreamResampleMode(CActiveAEStream *stream, int mode)
{
  MsgStreamParameter msg;
  msg.stream = stream;
  msg.parameter.int_par = mode;
  m_controlPort.SendOutMessage(CActiveAEControlProtocol::STREAMRESAMPLEMODE,
                               &msg, sizeof(MsgStreamParameter));
}

void CActiveAE::SetStreamFFmpegInfo(CActiveAEStream *stream, int profile, enum AVMatrixEncoding matrix_encoding, enum AVAudioServiceType audio_service_type)
{
  MsgStreamFFmpegInfo msg;
  msg.stream = stream;
  msg.profile = profile;
  msg.matrix_encoding = matrix_encoding;
  msg.audio_service_type = audio_service_type;

  m_controlPort.SendOutMessage(CActiveAEControlProtocol::STREAMFFMPEGINFO, &msg, sizeof(MsgStreamFFmpegInfo));
}

void CActiveAE::SetStreamFade(CActiveAEStream* stream,
                              float from,
                              float target,
                              unsigned int millis,
                              bool pause)
{
  MsgStreamFade msg;
  msg.stream = stream;
  msg.from = from;
  msg.target = target;
  msg.millis = millis;
  msg.pause = pause;
  m_controlPort.SendOutMessage(CActiveAEControlProtocol::STREAMFADE,
                                     &msg, sizeof(MsgStreamFade));
}

void CActiveAE::RegisterAudioCallback(IAudioCallback* pCallback)
{
  std::unique_lock lock(m_vizLock);
  m_audioCallback.push_back(pCallback);
  m_vizInitialized = false;
}

void CActiveAE::UnregisterAudioCallback(IAudioCallback* pCallback)
{
  std::unique_lock lock(m_vizLock);
  auto it = std::ranges::find(m_audioCallback, pCallback);
  if (it != m_audioCallback.end())
    m_audioCallback.erase(it);
}
