/*
 *  Copyright (C) 2010-2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "cores/AudioEngine/AESinkFactory.h"
#include "cores/AudioEngine/Engines/ActiveAE/ActiveAEBuffer.h"
#include "cores/AudioEngine/Engines/ActiveAE/ActiveAEFollowDisplay.h"
#include "cores/AudioEngine/Engines/ActiveAE/ActiveAESinkSound.h"
#include "cores/AudioEngine/Interfaces/AE.h"
#include "cores/AudioEngine/Interfaces/AESink.h"
#include "cores/AudioEngine/Utils/AEPcmChannels.h"
#include "cores/AudioEngine/Utils/GpuClockHold.h"
#include "cores/AudioEngine/Utils/PcmPause.h"
#include "threads/Event.h"
#include "threads/SystemClock.h"
#include "threads/Thread.h"
#include "utils/ActorProtocol.h"

#include <atomic>
#include <chrono>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

class CAEBitstreamPacker;

namespace ActiveAE
{
using namespace Actor;

class CEngineStats;

struct SinkConfig
{
  AEAudioFormat format;
  CEngineStats *stats;
  const std::string *device;
};

struct SinkReply
{
  AEAudioFormat format;
  const std::string* device;
  float cacheTotal;
  float latency;
  bool hasVolume;
};

//! Hades: a passthrough stream held at its pause resumes (CActiveAE::ResumeRawStream(), RESUMEGAP):
//! what the device played after the picture stopped, less what the picture moved before the engine
//! heard of the resume, ms, and when it did. The sink puts what is left of it, less what the device
//! holds, as a pause before the next packet it writes (PassthroughPause.h, GapMs()).
struct SinkResumeGap
{
  double aheadMs{0};
  std::chrono::steady_clock::time_point at;
};

//! Hades: a PCM stream is paused with its sound kept (HOLDPCM, PcmPause.h): the answer of the sink,
//! followed by `frames` frames of `frameSize` bytes in the format of the sink, in their order: those
//! that the device gave back, then what was left of a packet whose write the pause stopped
struct SinkHeldPcm
{
  AEDelayStatus device; //!< what the device holds after it gave them back (it plays out)
  std::chrono::steady_clock::time_point at; //!< when it gave them back
  unsigned int frames{0};
  unsigned int frameSize{0};
  unsigned int tookBack{0}; //!< the frames that the device gave back, its own silence among them
  bool canTakeBack{false}; //!< whether it can give back (IAESink::TakeBack()); else it plays out
};

// A synchronous HOLDPCM request may time out. Keep the destination alive
// until both ends have released it. No raw pointer to a pool crosses threads.
struct SinkPcmReplay
{
  const std::shared_ptr<PcmHistory> history;
  std::vector<uint8_t> bytes;
};
using SinkPcmRequest = CPayloadWrap<std::shared_ptr<SinkPcmReplay>>;

//! One successful PCM opening. Neither device name proves the physical identity of a display
//! or a sound card. Check that separately before binding a saved choice to this generation.
class SinkPcmOpening
{
public:
  SinkPcmOpening(uint64_t id,
                 const std::string& listed,
                 const std::string& opened,
                 const AEAudioFormat& format,
                 unsigned int rewind = 0)
    : generation(id),
      rewindFrames(rewind),
      sampleRate(format.m_sampleRate),
      channels(format.m_channelLayout),
      m_listed(listed),
      m_opened(opened)
  {
  }

  bool MatchesRoute(std::string_view listed, std::string_view opened) const
  {
    return listed == m_listed && opened == m_opened;
  }

  const uint64_t generation;
  const unsigned int rewindFrames;
  const unsigned int sampleRate;
  const CAEChannelInfo channels;

private:
  const std::string m_listed;
  const std::string m_opened;
};

class CSinkControlProtocol : public Protocol
{
public:
  CSinkControlProtocol(std::string name, CEvent* inEvent, CEvent* outEvent)
    : Protocol(std::move(name), inEvent, outEvent)
  {
  }
  enum OutSignal
  {
    CONFIGURE,
    UNCONFIGURE,
    STREAMING,
    STREAMPAUSED, //!< Hades: the only stream is paused, not stopped (m_extPaused)
    APPFOCUSED,
    RESERVE,
    VOLUME,
    FLUSH,
    TIMEOUT,
    SETSILENCETIMEOUT,
    SETNOISETYPE,
    //! Hades: a passthrough stream is paused with its sound kept (CActiveAE::HoldRawStream()):
    //! the packets not written go back unwritten (RETURNUNWRITTEN), in order; the answer is what
    //! the device holds (AEDelayStatus), and the silence of the pause goes out as pause bursts
    HOLD,
    //! Hades: it resumes: a pause goes before the next packet written (SinkResumeGap)
    RESUMEGAP,
    //! Hades: what the engine kept at the pause was let go (a seek, a stop, the output opened
    //! again): the silence goes out as after a pause that keeps nothing
    HOLDDROPPED,
    //! Hades: a PCM stream is paused with its sound kept (CActiveAE::HoldPcmStream()): the device
    //! gives back what it has not played, the packets not written go back unwritten
    //! (RETURNUNWRITTEN), in order; the answer is SinkHeldPcm and the frames given back
    HOLDPCM,
    //! Hades: a passthrough stream waits for its new place after a seek
    //! (CActiveAE::PauseWithOutput()): until a stream streams again, the silence that keeps the
    //! device alive goes out as pause bursts
    PLACEWAIT,
    //! Hades: whether the silence before the first frame packed on an output just opened goes out
    //! as pause bursts (audiooutput.hadeswakereceiver; PassthroughPause.h, AsBursts())
    SETWAKERECEIVER,
  };
  enum InSignal
  {
    ACC,
    ERR,
    STATS,
  };
};

class CSinkDataProtocol : public Protocol
{
public:
  CSinkDataProtocol(std::string name, CEvent* inEvent, CEvent* outEvent)
    : Protocol(std::move(name), inEvent, outEvent)
  {
  }
  enum OutSignal
  {
    SAMPLE = 0,
    DRAIN,
  };
  enum InSignal
  {
    RETURNSAMPLE,
    ACC,
    //! Hades: a packet given back without having been written, at a pause that keeps them (HOLD)
    RETURNUNWRITTEN,
    //! Hades: the output was closed, and did not open again for a packet
    OPENFAILED,
  };
};

class CActiveAESink : private CThread
{
public:
  explicit CActiveAESink(CEvent *inMsgEvent);
  ~CActiveAESink();

  void EnumerateSinkList(bool force, std::string driver);
  void EnumerateOutputDevices(AEDeviceList &devices, bool passthrough);
  std::string ValidateOuputDevice(const std::string& device, bool passthrough) const;
  /*!
   * \brief The device to use for a configured one: itself, or the only HDMI output with a display
   * when it is an HDMI output without one or an HDMI output that is not there, or the one that was
   * followed to while no output has a display (see the definition).
   * \param followed the output that this setting was following before, empty when none
   * \param missing set, when not null, to whether the outputs listed in this start do not include
   *        the configured one (its driver lists no such output, or none)
   * \param familyListed set, when not null, to whether, the configured output not being listed,
   *        other outputs of its family are (INTERNAL::OutputFamily(): of its kind, on its card)
   * \param displays Hades: when not null, the output is first decided by the displays
   *        (INTERNAL::OutputForDisplayInUse(): the display the setting was chosen with, the
   *        display in use)
   * \param choice set, when not null, to what was decided so
   */
  std::string FollowDisplay(const std::string& device,
                            const std::string& followed,
                            bool passthrough,
                            bool* missing = nullptr,
                            bool* familyListed = nullptr,
                            const INTERNAL::SoundDisplays* displays = nullptr,
                            INTERNAL::DisplayInUseChoice* choice = nullptr) const;
  //! Hades: the device is not listed in this start, but other outputs of its family are: a port
  //! that could not be opened when the outputs were listed (see FollowDisplay())
  bool IsMissingBesideItsFamily(const std::string& device) const;
  //! Hades: the display of a configured output that a setting is kept with from now on, in place
  //! of the one it was chosen with, which went to an output of another card
  //! (INTERNAL::RelearnedDisplay(), issue #24); none where that is not the case
  std::optional<KODI::UTILS::DisplayIdentity> OwnDeviceOfChosenPort(
      const std::string& device,
      const KODI::UTILS::DisplayIdentity& remembered,
      bool passthrough) const;
  //! Hades: the output that OpenSink() opens when the one asked for cannot be opened: the first
  //! output of the list, or the output with the display in its place; empty when none
  std::string FallbackOutput(bool passthrough) const;
  //! Hades: the output of the display that Kodi uses, among the outputs of every driver as the
  //! settings list them (INTERNAL::OutputOfTheDisplay()); empty when there is none
  std::string OutputOfTheDisplay(bool passthrough,
                                 const KODI::UTILS::DisplayIdentity& driven,
                                 INTERNAL::DisplayOutputFound& found) const;
  //! Hades: the outputs of every driver as the last enumeration listed them, each as
  //! ("driver:name", its info), for CActiveAE::PublishSoundOutputs()
  std::vector<std::pair<std::string, CAEDeviceInfo>> ListedOutputs() const;
  void Start();
  void Dispose();
  AEDeviceType GetDeviceType(const std::string &device);
  //! Hades: what the display of an output takes by its audio data (CAEDeviceInfo::m_maxPcmChannels,
  //! m_maxAc3Channels, m_maxEac3Channels), as the last listing of the outputs read them
  //! \param displayThere set to whether the driver said that a display was there (a valid ELD)
  //! \return false when the output is not in the list
  bool GetDisplayAudio(const std::string& device,
                       AE::PCM::DisplayAudio& audio,
                       bool& displayThere) const;
  //! Hades: the speakers that an output declares (CAEDeviceInfo::m_channels: those of its ELD that
  //! the channel maps of the driver can carry), as the last listing of the outputs read them; none
  //! when the output is not in the list
  CAEChannelInfo GetDeviceChannels(const std::string& device) const;
  bool HasPassthroughDevice();
  bool SupportsFormat(const std::string &device, AEAudioFormat &format);
  bool DeviceExist(std::string driver, const std::string& device);
  bool NeedIecPack() const { return m_needIecPack; }
  //! For setup only. An autonomous reopen does not send another SinkReply.
  std::shared_ptr<const SinkPcmOpening> PcmOpening() const
  {
    auto current = m_pcmOpening.load(std::memory_order_acquire);
    if (!current || !MatchesPcmOpening(current->generation))
      return {};
    return current;
  }
  //! Check again on the sink thread before using queued audio prepared for this opening.
  bool MatchesPcmOpening(uint64_t generation) const
  {
    return generation != 0 && generation == m_pcmGeneration.load(std::memory_order_acquire);
  }
  //! Hades: the engine is about to pause a PCM stream with its sound kept (HOLDPCM): the sink stops
  //! waiting for room in the device, and writes nothing more of the engine's until then (any
  //! thread; PcmPause.h)
  void WantHold();
  //! Hades: the engine is about to give an order (RESUMEGAP): the sink stops waiting for room to
  //! write its own silence (any thread)
  void WakeForOrder();
  CSinkControlProtocol m_controlPort;
  CSinkDataProtocol m_dataPort;

protected:
  void OnStartup() override;
  void Process() override;
  void OnExit() override;
  void StateMachine(int signal, Protocol* port, Message* msg);
  void PrintSinks(std::string& driver);
  void GetDeviceFriendlyName(const std::string& device);
  void OpenSink(bool drain = true);
  void PrimePendingSample();
  void RetryPendingSample();
  void NoOutputForSample();
  void CloseSink(bool drain = true);
  //! \param unwritten (Hades) given back as RETURNUNWRITTEN, for a pause that keeps them (HOLD)
  void ReturnBuffers(bool unwritten = false);
  //! Hades: how long a packet would take to play
  std::chrono::milliseconds PacketDuration(const CSoundPacket& packet) const;
  //! Hades: m_extStreaming, which ends a pause that keeps its packets (m_extHeldPause), and
  //! m_extPaused (STREAMPAUSED: not streaming, and paused)
  void SetStreaming(bool streaming, bool paused = false);
  //! Hades: the pause that goes before the first packet after a resume (m_resumeGap)
  void OutputResumeGap();
  //! Hades: tells the engine, as the state changes, when the output stops and what the sink puts
  //! before the next packet that it takes (CEngineStats::SinkStops())
  void CountPriming();
  //! Hades: while a pause keeps the sound, how long the silence that keeps the device alive waits
  //! before its next frame (PassthroughPause.h, HeldSilenceWaitMs()); nullopt: now
  std::optional<std::chrono::milliseconds> HeldSilenceWait();
  //! Hades: HOLDPCM (PcmPause.h)
  void HoldPcm(Message* msg);
  //! Hades: the silence before the first frame of a PCM stream that resumed from a pause that kept
  //! its sound, or the silence of the device taken back (m_resumeGap, PcmPause.h)
  void OutputResumeGapPcm();
  //! Hades: waits for room in the device to write frames more; false when an order stopped the
  //! wait: a pause (WantHold()), or any order while the sink writes its own silence
  bool WaitForRoom(unsigned int frames, bool own);
  //! Hades: what a pause of PCM kept in the sink is let go
  void LetHeldPcmGo();
  //! Hades: while a placed start waits for its packet, how long the period of the sink's own
  //! silence waits (CEngineStats::SinkSilenceMayStart()); nullopt: now, counted
  std::optional<std::chrono::milliseconds> PlacedStartWait();
  void SetSilenceTimer();
  bool NeedIECPacking();

  unsigned int OutputSamples(CSampleBuffer* samples);
  void SwapInit(CSampleBuffer* samples);

  void GenerateNoise();

  CEvent m_outMsgEvent;
  CEvent *m_inMsgEvent;
  int m_state;
  //! Hades: the state that CountPriming() last saw
  int m_primingState{-1};
  bool m_bStateMachineSelfTrigger;
  std::chrono::milliseconds m_extTimeout;
  std::chrono::minutes m_silenceTimeOut{std::chrono::minutes::zero()};
  bool m_extError;
  std::chrono::milliseconds m_extSilenceTimeout;
  bool m_extAppFocused;
  bool m_extStreaming;
  //! Hades: the only stream is paused, not stopped (STREAMPAUSED): the silence keeps the output open
  //! for as long as the pause lasts, unless "Keep audio device alive" is off (SetSilenceTimer()), so
  //! that a receiver does not have to find the stream again when it resumes
  bool m_extPaused{false};
  //! Hades: a passthrough stream is paused with its packets kept (HOLD): the silence that keeps the
  //! device alive goes out as pause bursts, which keep the receiver on the stream, until it streams
  //! again (PassthroughPause.h, AsBursts())
  bool m_extHeldPause{false};
  //! Hades: a passthrough stream waits for its new place after a seek (PLACEWAIT): its silence goes
  //! out as pause bursts, as at a pause that kept its packets, until a stream streams again
  bool m_extPlaceWait{false};
  //! Hades: the silence before the first frame packed on an output just opened goes out as pause
  //! bursts, not zeros (audiooutput.hadeswakereceiver, off by default; SETWAKERECEIVER)
  bool m_wakeReceiver{false};
  //! Hades: it resumed: the pause to put before the next packet written (RESUMEGAP)
  std::optional<SinkResumeGap> m_resumeGap;
  //! Hades: of the gap before a resumed stream, what is left to write after the piece being
  //! written (s, OutputResumeGap(); CEngineStats::SinkWrites())
  double m_ownAfter{0.0};
  //! Hades: a pause of PCM that keeps its sound (PcmPause.h): the newest frames written, for what
  //! the device gives back; whether the device can give back (IAESink::TakeBack()); what is left of
  //! a packet whose write a pause stopped; what the device held of sound when it could not give it
  //! back, which played out (ms)
  AE::PCMPAUSE::CWrittenTail m_written;
  bool m_canTakeBack{false};
  std::vector<uint8_t> m_unwrittenHead;
  std::shared_ptr<PcmHistory> m_pcmHistory;
  std::optional<double> m_heldPcmMs;
  //! Hades: set by the engine (WantHold(), WakeForOrder())
  std::atomic<bool> m_holdWanted{false};
  CEvent m_orderWake;
  bool m_extReserved{false};
  std::chrono::duration<double> m_reservedCacheTotal{};
  std::chrono::duration<double> m_reservedLatency{};
  XbmcThreads::EndTime<> m_extSilenceTimer;

  CSampleBuffer m_sampleOfSilence;
  //! Hades: whether what the output holds may be part of a sound, or is only m_sampleOfSilence:
  //! the silence is let go of at once when the output is closed (CloseSink(), CSinkSound)
  CSinkSound m_sound;
  enum
  {
    CHECK_SWAP,
    NEED_CONVERT,
    NEED_BYTESWAP,
    SKIP_SWAP,
  } m_swapState;

  std::string m_deviceFriendlyName;
  std::string m_device;
  //! Hades: the outputs of every driver as the last enumeration found them (EnumerateSinkList()),
  //! published whole and never changed after it: a reader takes the list of the moment
  //! (SinkInfo()) and reads it with no lock held, while an enumeration makes the next one apart.
  //! The list used to be made again in place (cleared, then filled by the drivers, which may take
  //! seconds and try again) while other threads read it: the settings and JSON-RPC
  //! (EnumerateOutputDevices(), the settings that ask what an output takes), the thread of the
  //! sink (OpenSink()), and the output of the display that is looked for when a display comes or
  //! goes (OutputOfTheDisplay()), which is when the engine enumerates again.
  using SinkInfoList = std::vector<AE::AESinkInfo>;
  std::atomic<std::shared_ptr<const SinkInfoList>> m_sinkInfo{
      std::make_shared<const SinkInfoList>()};
  std::shared_ptr<const SinkInfoList> SinkInfo() const;
  std::unique_ptr<IAESink> m_sink;
  std::atomic<std::shared_ptr<const SinkPcmOpening>> m_pcmOpening;
  std::atomic<uint64_t> m_pcmGeneration{0};
  void PublishPcmOpening(const std::string& opened);
  //! Hades: the clocks of an NVIDIA card held while HD audio plays through it (GpuClockHold.h);
  //! made when the setting is first on, on the thread of the sink, or by Start() before that thread
  //! is made, where a crash left a lock to let go
  std::unique_ptr<AE::GPUHOLD::CAsyncHold> m_gpuHold;
  AE::GPUHOLD::CAsyncHold& GpuHold();
  //! OpenSink() is closing the sink to open it again: the clocks stay as they are meanwhile
  bool m_reopening{false};
  //! Hades: asks for the clocks held, or let go, for the stream that the sink just opened
  void UpdateGpuHold(bool passthrough);
  void ReleaseGpuHold();
  AEAudioFormat m_sinkFormat, m_requestedFormat;
  CEngineStats *m_stats;
  float m_volume;
  int m_sinkLatency;
  std::unique_ptr<CAEBitstreamPacker> m_packer;
  bool m_needIecPack{false};
  bool m_streamNoise;
};

}
