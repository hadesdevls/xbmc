/*
 *  Copyright (C) 2010-2018 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "ActiveAEDeviceChangePace.h"
#include "ActiveAESink.h"
#include "ActiveAESuspendedChanges.h"
#include "cores/AudioEngine/Engines/ActiveAE/ActiveAEBuffer.h"
#include "cores/AudioEngine/Interfaces/AESound.h"
#include "cores/AudioEngine/Interfaces/AEStream.h"
#include "cores/AudioEngine/Utils/AEBackCentre.h"
#include "cores/AudioEngine/Utils/AEPcmChain.h"
#include "guilib/DispResource.h"
#include "threads/SystemClock.h"
#include "threads/Thread.h"
#include "threads/Timer.h"

#include <atomic>
#include <deque>
#include <list>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <queue>
#include <span>
#include <string>
#include <utility>
#include <vector>

// ffmpeg
extern "C" {
#include <libavformat/avformat.h>
#include <libavcodec/avcodec.h>
#include <libavutil/avutil.h>
}

class IAESink;
class IAEEncoder;

namespace ActiveAE
{

class CActiveAESound;
class CActiveAEStream;
class CActiveAESettings;

struct AudioSettings
{
  std::string device;
  std::string driver;
  std::string passthroughdevice;
  int channels;
  bool ac3passthrough;
  bool ac3transcode;
  bool eac3passthrough;
  bool dtspassthrough;
  bool truehdpassthrough;
  bool dtshdpassthrough;
  bool usesdtscorefallback;
  bool stereoupmix;
  bool normalizelevels;
  bool passthrough;
  int config;
  int guisoundmode;
  unsigned int samplerate;
  AEQuality resampleQuality;
  double atempoThreshold;
  bool streamNoise;
  int silenceTimeoutMinutes;
  float mixSubLevel;
  bool lowLatencyMode;
  //! Hades: decoded sound (PCM) is placed at its start, measured as it goes out, without averaging
  //! it first (audiooutput.hadesplacestart, off by default); passthrough (AC-3, E-AC-3, DTS,
  //! TrueHD) always is (CActiveAE::PlacesStart())
  bool placeStart{false};
  //! Hades: the silence before the first frame of passthrough on an output just opened goes out as
  //! pause bursts, not zeros (audiooutput.hadeswakereceiver, off by default; AsBursts())
  bool wakeReceiver{false};
  //! Hades: what decoded multichannel sound is encoded to for a display of stereo PCM
  //! (CActiveAE::DolbyForDisplay()); STREAM_TYPE_NULL, none
  CAEStreamInfo::DataType dolbyForDisplay{CAEStreamInfo::STREAM_TYPE_NULL};
  //! The aggregate limits also cover devices without individual LPCM descriptors.
  AE::PCM::PcmOutput pcmOutput{};
  AE::PCM::PcmProfiles pcmProfiles{};
  int pcmDivide{0};
};

class CActiveAEControlProtocol : public Protocol
{
public:
  CActiveAEControlProtocol(std::string name, CEvent* inEvent, CEvent* outEvent)
    : Protocol(std::move(name), inEvent, outEvent)
  {
  }
  enum OutSignal
  {
    INIT = 0,
    RECONFIGURE,
    SUSPEND,
    DEVICECHANGE,
    DEFAULTDEVICECHANGE,
    DEVICECOUNTCHANGE,
    MUTE,
    VOLUME,
    PAUSESTREAM,
    RESUMESTREAM,
    FLUSHSTREAM,
    STREAMRGAIN,
    STREAMVOLUME,
    STREAMAMP,
    STREAMRESAMPLERATIO,
    STREAMRESAMPLEMODE,
    STREAMFADE,
    STREAMFFMPEGINFO,
    STOPSOUND,
    GETSTATE,
    DISPLAYLOST,
    DISPLAYRESET,
    APPFOCUSED,
    KEEPCONFIG,
    YIELDDEVICE,
    TIMEOUT,
  };
  enum InSignal
  {
    ACC,
    ERR,
    STATS,
  };
};

class CActiveAEDataProtocol : public Protocol
{
public:
  CActiveAEDataProtocol(std::string name, CEvent* inEvent, CEvent* outEvent)
    : Protocol(std::move(name), inEvent, outEvent)
  {
  }
  enum OutSignal
  {
    NEWSOUND = 0,
    PLAYSOUND,
    FREESOUND,
    NEWSTREAM,
    FREESTREAM,
    STREAMSAMPLE,
    DRAINSTREAM,
  };
  enum InSignal
  {
    ACC,
    ERR,
    STREAMBUFFER,
    STREAMDRAINED,
  };
};

struct MsgStreamNew
{
  AEAudioFormat format;
  unsigned int options;
  IAEClockCallback *clock;
};

struct MsgStreamFree
{
  CActiveAEStream *stream;
  bool finish; // if true switch back to gui sound mode
};

struct MsgStreamSample
{
  CSampleBuffer *buffer;
  CActiveAEStream *stream;
};

struct MsgStreamParameter
{
  CActiveAEStream *stream;
  union
  {
    float float_par;
    double double_par;
    int int_par;
  } parameter;
};

struct MsgStreamFlush
{
  CActiveAEStream* stream;
  unsigned int request; //!< Hades: its number (CFlushRequest)
  bool again; //!< Hades: one that was taken back and is asked again: the pause stays as it is
};

struct MsgStreamFade
{
  CActiveAEStream *stream;
  float from;
  float target;
  unsigned int millis;
  bool pause;
};

struct MsgStreamFFmpegInfo
{
  CActiveAEStream *stream;
  int profile;
  enum AVMatrixEncoding matrix_encoding;
  enum AVAudioServiceType audio_service_type;
};

class CEngineStats
{
public:
  //! Hades: sinkAnswered: after a flush that the sink answered. What the device holds is then as the
  //! sink told it, nothing where it discarded that (SinkFlushed()), and is kept
  void Reset(unsigned int sampleRate, bool pcm, bool sinkAnswered = false);
  void UpdateSinkDelay(const AEDelayStatus& status, int samples, double ownPending = 0.0);
  //! Hades: the sink is writing this much (s) of its own sound (m_sinkOwnPending)
  void SinkWrites(double ownPending);
  //! The device delay and the gap yet to write. Measuring the gap does not start a stopped device.
  //! Hades: lateBy: how much later (s) than reckoned what comes after the gap plays, where the device
  //! did not give back enough of the silence that it held
  void SinkGap(const AEDelayStatus& status, double ownPending, double lateBy = 0.0);
  //! A failed write stops the output. Retire only the engine samples that will not be retried.
  void SinkFailed(int samples);
  //! Hades: the output stopped (idle) or closed (suspended, not configured): the sink puts this
  //! much (s) of its own silence before the next packet that it takes (m_sinkPrimes), and the
  //! output starts again when the sink writes (CActiveAESink::CountPriming())
  void SinkStops(double primes);
  //! Hades: what the sink now puts before its next packet, while the output is still stopped
  //! (SinkStops())
  void SinkPrimes(double primes);
  //! Hades: the sink discarded what the device held (a flush): the output counts as stopped until
  //! the device takes the next write
  void SinkFlushed();
  //! Hades: whether the output runs, and when it last started after it stopped (SinkStops())
  bool SinkRunning(std::chrono::steady_clock::time_point& startedAt);
  //! \param shortBy Hades: how much less than a packet (s) each of them lasts (RawBuffered())
  //! \param chainDelay Hades: SetChainDelay(), once these samples have come out of it
  void AddSamples(int samples,
                  const std::list<CActiveAEStream*>& streams,
                  double shortBy = 0.0,
                  std::optional<double> chainDelay = {});
  void GetDelay(AEDelayStatus& status);
  //! Hades: how long (s) decoded sound takes to go through what the user does to it. It is in every
  //! delay that the players are told, and in no level of a buffer.
  void SetChainDelay(double delay);
  //! Hades: GetDelay() for the start of a placed stream (CActiveAE::StartError()). From then until
  //! the sink takes the packet that was measured (SinkTakes()), the sink holds the silence of its
  //! own that it would put before that packet (SinkSilenceMayStart()), which this delay has not got.
  //! \return whether silence went out since the measure before this one, or it was held no more: what
  //!         was measured then does not count
  bool GetDelayHoldingSilence(AEDelayStatus& status);
  //! Hades: the packet measured with GetDelayHoldingSilence() does not go out now
  void ReleaseSilence();
  //! Hades: whether the sink may start a period of its own silence, this much (s), which is
  //! counted at once (as SinkWrites()); false, and nothing counted, while a placed start holds it
  bool SinkSilenceMayStart(double ownPending);
  //! Hades: the device ran low before the measured packet came, and the sink starts a period of its
  //! own silence, this much (s): the packet is late by it until the sink makes up for it
  void SinkSilenceSlips(double ownPending);
  //! Hades: an order stopped the write of the sink's own silence with this much (s) not written
  void SinkSilenceStopped(double unwritten);
  //! Hades: the sink takes a packet of the engine that lasts some time
  //! \param sound false: a pause of passthrough, which goes before the packet that was measured
  //! \return how late (s) it is by the silence that slipped in before it (SinkSilenceSlips());
  //!         negative: what was left out for that was more than that much
  double SinkTakes(bool sound);
  //! Hades: the sink made up for this much (s) of what SinkTakes() said, the device now as status says
  void SinkMadeUp(double seconds, const AEDelayStatus& status);
  void AddStream(unsigned int streamid);
  void RemoveStream(unsigned int streamid);
  void UpdateStream(CActiveAEStream *stream);
  void GetDelay(AEDelayStatus& status, CActiveAEStream *stream);
  //! Hades: the stream is resampled to its clock (CActiveAEStream::SetResampleMode())
  void SetFollowsClock(unsigned int streamid, bool follows);
  //! Hades: how far the clock of the stream moves on until the next sound added to it is heard (s):
  //! its time, which a clock at a tempo runs through at another speed than time
  //! \param speed what the clock runs at
  //! \param holdSilence for a clock that starts now: from this reading until the first packet of the
  //!        stream, the sink holds its silence, as with GetDelayHoldingSilence()
  double GetClockDelay(CActiveAEStream* stream, double speed, bool holdSilence = false);
  void GetSyncInfo(CAESyncInfo& info, CActiveAEStream *stream);
  float GetCacheTime(CActiveAEStream *stream);
  float GetCacheTotal();
  float GetMaxDelay() const;
  float GetWaterLevel();
  void SetSuspended(bool state);
  void SetCurrentSinkFormat(const AEAudioFormat& SinkFormat);
  // (Hades: under the lock: the threads of the streams ask for both, GetSyncInfo(), GetMaxDelay())
  void SetSinkCacheTotal(float time)
  {
    std::unique_lock lock(m_lock);
    m_sinkCacheTotal = time;
  }
  void SetSinkLatency(float time)
  {
    std::unique_lock lock(m_lock);
    m_sinkLatency = time;
  }
  void SetSinkNeedIec(bool needIEC) { m_sinkNeedIecPack = needIEC; }
  //! Hades: the sink packs passthrough into IEC 61937 itself (set and read on the engine's thread)
  bool SinkNeedsIecPack() const { return m_sinkNeedIecPack; }
  bool IsSuspended();
  AEAudioFormat GetCurrentSinkFormat();
protected:
  float m_sinkCacheTotal;
  float m_sinkLatency;
  int m_bufferedSamples;
  //! Hades: what the packets of passthrough that the sink has not taken last (s): each counts as a
  //! frame of the stream, but for a pause that is shorter, in the order in which the sink takes them
  double RawBuffered() const;
  void RetireSamples(int samples);
  std::deque<double> m_rawShort;
  unsigned int m_sinkSampleRate;
  AEDelayStatus m_sinkDelay;
  //! Hades: what the sink writes, or has still to write, of its own sound (its silence, the gap
  //! before a resumed stream), s: no other count has it until the device holds it
  double m_sinkOwnPending{0.0};
  //! Hades: SinkStops(), SinkFlushed(), SinkRunning(); a write that the device took starts the
  //! output (UpdateSinkDelay(), SinkStarts())
  void SinkStarts();
  double m_sinkPrimes{0.0};
  bool m_sinkStopped{false};
  std::chrono::steady_clock::time_point m_sinkStartedAt{};
  //! Hades: GetDelayHoldingSilence(), with m_lock held
  void HoldSilence();
  void GetDelayLocked(AEDelayStatus& status);
  double m_chainDelay{0.0}; //!< SetChainDelay()
  bool m_silenceHeld{false};
  std::chrono::steady_clock::time_point m_silenceHeldAt{};
  //! Hades: what the sink had not taken yet of what goes before the packet that was measured (samples)
  int m_beforeMeasured{0};
  //! Hades: SinkSilenceSlips(), less what the sink made up for (s): it is taken back from the device
  //! or left out of the packets that are counted, and in no delay
  double m_sinkSlipped{0.0};
  //! whether the engine is suspended (AE_TOP_CONFIGURED_SUSPEND: it reads no message of its streams
  //! until it is back). Hades: set and cleared by the engine as it suspends and as it is configured
  //! again, not by Reset(), see there
  bool m_suspended{false};
  AEAudioFormat m_sinkFormat;
  bool m_pcmOutput;
  bool m_sinkNeedIecPack{false};
  mutable CCriticalSection m_lock;
  struct StreamStats
  {
    unsigned int m_streamId;
    double m_bufferedTime;
    double m_resampleRatio;
    double m_syncError;
    unsigned int m_errorTime;
    CAESyncInfo::AESyncState m_syncState;
    bool m_followsClock{false}; //!< Hades: SetFollowsClock()
  };
  std::vector<StreamStats> m_streamStats;
};

class CActiveAE : public IAE, public IDispResource, private CThread
{
protected:
  friend class CActiveAESound;
  friend class CActiveAEStream;
  friend class CSoundPacket;
  friend class CActiveAEBufferPoolResample;

public:
  CActiveAE();
  ~CActiveAE() override;
  void Start() override;
  void Shutdown() override;
  bool Suspend() override;
  bool Resume() override;
  bool IsSuspended() override;
  bool HasNoSink() override { return m_noSink; }
  bool YieldDevice() override;
  bool ReclaimDevice() override;
  void OnSettingsChange();
  AE::PEQ::Control& Equalizer() { return m_chain.Equalizer(); }
  AE::ROOM::Control& Room() { return m_chain.Room(); }
  AE::SPEAKERS::Control& Speakers() { return m_chain.Speakers(); }
  //! Hades: who hears that the computer cannot keep up with a room correction
  void OnChainTrouble(AE::SOUND::Chain::Tell tell) { m_chain.OnTrouble(tell); }

  float GetVolume() override;
  void SetVolume(const float volume) override;
  void SetMute(const bool enabled) override;
  bool IsMuted() override;

  /* returns a new stream for data in the specified format */
  IAE::StreamPtr MakeStream(AEAudioFormat& audioFormat,
                            unsigned int options = 0,
                            IAEClockCallback* clock = NULL) override;

  /* returns a new sound object */
  IAE::SoundPtr MakeSound(const std::string& file) override;
  IAE::SoundPtr MakeContentSound(std::span<const int16_t> samples,
                                 unsigned int channels,
                                 unsigned int sampleRate) override;

  void EnumerateOutputDevices(AEDeviceList &devices, bool passthrough) override;
  //! Hades: the output of the display that Kodi uses (INTERNAL::OutputOfTheDisplay()), for the
  //! list of the settings; empty when there is none
  std::string OutputOfTheDisplay(bool passthrough);
  bool SupportsRaw(AEAudioFormat &format) override;
  bool SupportsSilenceTimeout() override;
  bool UsesDtsCoreFallback() override;
  bool HasStereoAudioChannelCount() override;
  bool HasHDAudioChannelCount() override;
  bool SupportsQualityLevel(enum AEQuality level) override;
  bool IsSettingVisible(const std::string &settingId) override;
  void KeepConfiguration(unsigned int millis) override;
  void DeviceChange() override;
  void EldChange(bool asListed, bool away) override;
  void DefaultDeviceChange() override;
  void DeviceCountChange(const std::string& driver) override;
  bool GetCurrentSinkFormat(AEAudioFormat &SinkFormat) override;
  double GetSoundDelay() override;

  void RegisterAudioCallback(IAudioCallback* pCallback) override;
  void UnregisterAudioCallback(IAudioCallback* pCallback) override;

  void OnLostDisplay() override;
  void OnResetDisplay() override;
  void OnAppFocusChange(bool focus) override;

private:
  bool FreeStream(IAEStream* stream, bool finish) override;
  void FreeSound(IAESound* sound) override;

protected:
  void PlaySound(CActiveAESound *sound);
  static uint8_t **AllocSoundSample(SampleConfig &config, int &samples, int &bytes_per_sample, int &planes, int &linesize);
  static void FreeSoundSample(uint8_t **data);
  void GetDelay(AEDelayStatus& status, CActiveAEStream *stream) { m_stats.GetDelay(status, stream); }
  double GetClockDelay(CActiveAEStream* stream, double speed, bool holdSilence = false) // (Hades)
  {
    return m_stats.GetClockDelay(stream, speed, holdSilence);
  }
  void GetSyncInfo(CAESyncInfo& info, CActiveAEStream *stream) { m_stats.GetSyncInfo(info, stream); }
  float GetCacheTime(CActiveAEStream *stream) { return m_stats.GetCacheTime(stream); }
  float GetCacheTotal() { return m_stats.GetCacheTotal(); }
  float GetMaxDelay() { return m_stats.GetMaxDelay(); }
  //! \return Hades: false if the stream was not flushed, and will not be: it has to be asked
  //! again before anything is added to it
  bool FlushStream(CActiveAEStream* stream, bool again);
  void PauseStream(CActiveAEStream *stream, bool pause);
  void StopSound(CActiveAESound *sound);
  void SetStreamAmplification(CActiveAEStream *stream, float amplify);
  void SetStreamReplaygain(CActiveAEStream *stream, float rgain);
  void SetStreamVolume(CActiveAEStream *stream, float volume);
  void SetStreamResampleRatio(CActiveAEStream *stream, double ratio);
  void SetStreamResampleMode(CActiveAEStream *stream, int mode);
  void SetStreamFFmpegInfo(CActiveAEStream *stream, int profile, enum AVMatrixEncoding matrix_encoding, enum AVAudioServiceType audio_service_type);
  void SetStreamFade(CActiveAEStream* stream, float from, float target, unsigned int millis,
                     bool pause);

protected:
  void Process() override;
  void StateMachine(int signal, Protocol *port, Message *msg);
  bool InitSink();
  //! Hades: a resampler of the sink or of a stream did not open (CActiveAEBufferPoolResample::
  //! ResamplerFailed()): the engine is set to open its output again, as after a sink that did not
  //! open (m_sinkInitFailed, m_extError), which makes every resampler anew
  bool ResamplerFailed();
  bool SendYieldDevice(bool yield);
  void DrainSink();
  void UnconfigureSink();
  void Dispose();
  void LoadSettings();
  void ApplyOutputSettings();
  //! Hades: for each device setting that the user has not chosen (INTERNAL::ChosenByUser()), the
  //! output of the display that Kodi uses, put in the setting when there is one; logged when what
  //! is found changes
  void ChooseOutputsForTheDisplay();
  //! Hades: for each device setting that names an HDMI or DisplayPort output, the display that it
  //! was chosen with (INTERNAL::RememberedDisplay), kept in a setting of its own the first time the
  //! output has a display (again after the user chooses another output); logged when kept
  void RememberDisplays();
  //! Hades: the displays that the output of a device setting is decided by
  //! (INTERNAL::OutputForDisplayInUse()): the one remembered for that value of the setting, the
  //! one Kodi shows its picture on, and the expert setting that lights another one for its sound
  //! \param tookOther set, when not null, to whether this setting takes the display of the other
  //!        device setting, which names the same output (INTERNAL::TakeTheOtherSettingsChoice())
  INTERNAL::SoundDisplays DisplaysFor(const std::string& device,
                                      bool passthrough,
                                      bool* tookOther = nullptr) const;
  //! Hades: whether hades-keep-outputs keeps on the graphics output that carries the sound of a
  //! device setting (ActiveAEKeptOutputs.h): it is lit then as with "Keep the display of the audio
  //! output on" (DisplaysFor())
  //! \param remembered the display that the setting was chosen with (SoundDisplays::remembered)
  bool KeptOnByUser(const std::string& device,
                    const KODI::UTILS::DisplayIdentity& remembered) const;
  //! Hades: says the outputs whose sound is used to the windowing system
  //! (KODI::UTILS::CSoundOutputsInUse), which keeps on the graphics output that carries it
  void PublishSoundOutputs();
  //! \brief The device to use for a configured one (CActiveAESink::FollowDisplay(), and
  //! INTERNAL::OutputForSetting() for one that is not there), logged when it changes.
  //! \param followedBefore the output that this setting was following, empty when none; set to
  //!        what it follows now
  //! \param inPlaceBefore the output used in place of this setting's one that is not there, empty
  //!        when none; set to the one used now
  std::string FollowDisplay(const std::string& device,
                            std::string& followedBefore,
                            std::string& inPlaceBefore,
                            bool passthrough) const;
  //! \brief What FollowDisplay() gives for a configured device with the outputs listed now,
  //! without logging or keeping anything
  //! \param followedOut set, when not null, to what CActiveAESink::FollowDisplay() gave
  //! \param missingOut set, when not null, to whether the configured output is not listed
  //! \param familyListedOut set, when not null, to whether other outputs of its kind on its card
  //!        are listed while it is not (it is then kept)
  //! \param choiceOut set, when not null, to what was decided by the displays (DisplaysFor())
  std::string ResolveOutput(const std::string& device,
                            const std::string& followedBefore,
                            bool passthrough,
                            std::string* followedOut = nullptr,
                            bool* missingOut = nullptr,
                            bool* familyListedOut = nullptr,
                            INTERNAL::DisplayInUseChoice* choiceOut = nullptr) const;
  void ValidateOutputDevices(bool saveChanges);
  //! Limit the layout and keep the matching LPCM formats from the same listing.
  void LimitChannelsToDisplay();
  //! Hades: whether "Multichannel PCM whatever the display declares" applies to the audio output in
  //! use (see the definition)
  bool ChannelsBeyondDisplay();
  void LimitBitsToDisplay(unsigned int bits, bool kept);
  //! Hades: the audio data of the display of an output (AE::PCM::KeepWhileAway()): those of the
  //! last listing of the outputs, or, while its display is away (a change of display mode), the
  //! last ones read from it in this run
  //! \param kept set, when not null, to whether they are the kept ones
  AE::PCM::DisplayAudio DisplayAudioOf(const std::string& device, bool* kept = nullptr);
  //! Hades: what decoded multichannel sound is encoded to for a display of stereo PCM that takes
  //! Dolby in more channels (AE::PCM::DolbyForStereoDisplay()); STREAM_TYPE_NULL, none
  CAEStreamInfo::DataType DolbyForDisplay();
  //! Hades: whether the encoder of this format opens for 5.1 at 48 kHz (once for each format)
  bool EncoderOpens(CAEStreamInfo::DataType type);
  void HandleDeviceCountChange(const std::string& driver, bool defaultDeviceChanged);
  //! Hades: a device change event over the bound of a second is kept: a wake-up for the time
  //! when the outputs are listed again for it (CDeviceChangePace); false where none could be set
  //! (it is acted on now then)
  bool KeepDeviceChangeForLater(std::chrono::steady_clock::time_point now);
  //! Hades: the wake-up of the device change events kept: a device change event of its own
  void DeviceChangeWakeUp();
  //! Hades: a device change event while configured: whether it is acted on now, and whether by a
  //! listing of the outputs or by opening the output again alone (CEldAway)
  INTERNAL::CEldAway::Then EldThen(const Message& msg, std::chrono::steady_clock::time_point now);
  //! Hades: the wake-up of a wait for an ELD: a device change event of its own
  void EldAwayWakeUp();
  //! Hades: a device change event while the engine drains to reconfigure, kept (CKeptDeviceChanges)
  void KeepDeviceChangeWhileReconfiguring(int signal, const Message* msg);
  //! Hades: ... and sent again, once the engine is configured or in error
  void SendKeptDeviceChanges();
  bool NeedReconfigureBuffers();
  bool NeedReconfigureSink();
  void ApplySettingsToFormat(AEAudioFormat& format,
                             const AudioSettings& settings,
                             int* mode = NULL);
  //! Hades: says in the log what was done with the back centre of a track (AEBackCentre.h), when
  //! it changes
  void SayBackCentre(AE::PCM::BackCentre why,
                     const CAEChannelInfo& track,
                     const CAEChannelInfo& sent,
                     const std::string& device);
  void Configure(AEAudioFormat *desiredFmt = NULL);
  void ConfigureEqualizer();
  //! Hades: the output whose own filters are for its PCM, which passthrough can leave for another
  AE::PEQ::Place EqualizerPlace() const;
  //! Hades: the output with this key ("ALSA:hdmi:CARD=NVidia,DEV=0"), and the one of a setting
  AE::PEQ::Place PlaceOfOutput(const std::string& key) const;
  std::string KeyOfOutput(const std::string& device) const;
  //! Hades: a program without a channel for the subwoofer gets one, for the bass of small speakers
  void AddSubwoofer(CAEChannelInfo& layout, const AudioSettings& settings);
  void SayEqualizer();
  //! Hades: what goes into the chain next (RunChain())
  enum class ChainInput
  {
    NONE, //!< only sounds of the interface, which go round it
    PROGRAM,
    START, //!< of the program, which waits for its place: none of it comes out yet
    HELD, //!< nothing new: it has sound that goes first (AE::SOUND::Chain::Surplus())
    TAIL //!< silence, until all that the program gave has been heard
  };
  bool ChainHolds() const;
  bool ChainEnded() const;
  bool ChainTails() const;
  bool ChainStarves();
  void RunChain(CSampleBuffer*& out, ChainInput input, int programFrames, bool silent);
  void UpdateChain(); //!< with what the user changed since the last time
  size_t ChainFrames() const;
  double ChainDelay() const;
  void RestartChain();
  bool AheadOfTheChain(const CActiveAEStream* stream) const;
  double SkipChain(double ms); //!< what it left out, in ms
  //! Hades: a pause of music fades what comes out of the chain, not what goes in: what it holds goes
  //! on after the resume as if there had been no pause
  bool StartChainFade(const MsgStreamFade& fade);
  void PlayChainFade(CActiveAEStream* stream, CSoundPacket& packet);
  AEAudioFormat GetInputFormat(AEAudioFormat *desiredFmt = NULL);
  CActiveAEStream* CreateStream(MsgStreamNew *streamMsg);
  void DiscardStream(CActiveAEStream *stream);
  //! \brief a buffer that the stream filled (STREAMSAMPLE)
  void TakeStreamSample(const MsgStreamSample& msg);
  void SFlushStream(CActiveAEStream *stream);
  //! Hades: a pause or a resume of a stream, with an output that is configured or without one
  bool LimitPauseFade(CActiveAEStream* stream);
  void PauseWithOutput(CActiveAEStream* stream);
  void ResumeWithOutput(CActiveAEStream* stream);
  void PauseWithoutOutput(CActiveAEStream* stream);
  void ResumeWithoutOutput(CActiveAEStream* stream);
  //! Hades: the last pause or resume that each stream asked for while the engine drained to
  //! reconfigure
  void ApplyKeptPauses();
  //! Hades: a flush that a stream asks for, in any state (FLUSHSTREAM)
  void FlushRequested(Message* msg);
  void FlushEngine(bool discardOutput = false);
  //! Hades: pauses a passthrough stream keeping what the sink had not played (PassthroughPause.h);
  //! false when it does not apply, and nothing was done: the engine is flushed as before
  bool HoldRawStream(CActiveAEStream* stream);
  //! Hades: resumes a stream paused by HoldRawStream(): its kept packets go first, and its sync
  //! goes on where it was; false when it was not held, or when its sync starts again (SYNC_START)
  bool ResumeRawStream(CActiveAEStream* stream);
  //! Hades: the output was opened again: the sync of a stream starts anew with it
  void SyncWithNewOutput(CActiveAEStream* stream);
  //! Hades: lets the packets kept by HoldRawStream() go, saying why
  void DropRawHold(CActiveAEStream* stream, const char* why);
  //! Hades: the sink gives back the packets it has not written (HOLD), in order, and says what the
  //! device holds; false when it did not
  bool SinkHold(SinkHeldRaw& held, std::deque<CSampleBuffer*>& unwritten);
  //! Hades: pauses a PCM stream of the video player keeping its sound, also what the output had not
  //! played (PcmPause.h); false when it does not apply, and nothing was done: the engine is flushed
  //! as before
  bool HoldPcmStream(CActiveAEStream* stream);
  //! Hades: whether a PCM stream of the music player, which faded itself out, is left to play out
  //! what the engine mixed of it at its pause, rather than flushed (PcmPause.h)
  bool PlaysOutPcmStream(const CActiveAEStream* stream) const;
  //! Hades: resumes a stream paused by HoldPcmStream() (from ResumeRawStream())
  bool ResumePcmStream(CActiveAEStream* stream);
  //! Hades: a pause came once the player had run out of data (RawHold::ranDry), and the resume of it
  void HoldDryStream(CActiveAEStream* stream, bool pcm);
  void ResumeDryStream(CActiveAEStream* stream);
  //! Hades: a stream resumed in sync with only leftMs of its sound until it needs more of the player
  void PlaceAfterThinResume(CActiveAEStream* stream, double leftMs);
  //! Hades: the sink gives back what the device had not played and what it had not written
  //! (HOLDPCM), in order; false when it did not
  bool SinkHoldPcm(SinkHeldPcm& held,
                   std::vector<uint8_t>& frames,
                   std::deque<CSampleBuffer*>& unwritten);
  void ClearDiscardedBuffers();
  void SStopSound(CActiveAESound *sound);
  void DiscardSound(CActiveAESound *sound);
  void ChangeResamplers();
  void ConfigureLowLatency();

  bool RunStages();
  bool HasWork();
  struct SyncResult
  {
    CSampleBuffer* replacement{nullptr};
    bool silence{false};
    bool before{false}; //!< Hades: the replacement goes before what the chain has of the stream
  };
  SyncResult SyncStream(CActiveAEStream* stream);
  bool IsTrueHDPassthrough() const;
  //! Hades: whether the sync of a stream that plays is being measured (SYNC_START, SYNC_MUTE)
  bool IsSyncMeasuring() const;
  //! Hades: whether a stream that starts is placed at once (SyncStream())
  bool PlacesStart(const CActiveAEStream* stream) const;
  //! Hades: decoded sound (PCM) placed at its start (SyncStream()): what goes out in place of the
  //! stream's next buffer (a pause), or nullptr
  CSampleBuffer* PlacePcmStart(CActiveAEStream* stream);
  //! Hades: the error of the packet or buffer that a stream is about to send, measured now (ms;
  //! positive, the sound ahead); none without a time
  std::optional<double> StartError(CActiveAEStream* stream);

  //! Hades: puts a sound of what plays (IAE::MakeContentSound()) among those that sound, or not
  void PlayContentSound(CActiveAESound* sound);
  //! Hades: whether the sounds go out over silence: no stream has anything to mix them with
  bool SoundsGoOutAlone();
  void ResampleSounds();
  bool ResampleSound(CActiveAESound *sound);
  void MixSounds(CSoundPacket &dstSample);
  void Deamplify(CSoundPacket &dstSample);

  bool CompareFormat(const AEAudioFormat& lhs, const AEAudioFormat& rhs);

  CEvent m_inMsgEvent;
  CEvent m_outMsgEvent;
  CActiveAEControlProtocol m_controlPort;
  CActiveAEDataProtocol m_dataPort;
  int m_state;
  std::atomic<bool> m_noSink{false}; //!< m_state for other threads, see HasNoSink()
  //! The outputs that the two device settings follow (see FollowDisplay()), empty while the
  //! configured output is the one in use.
  std::string m_followedDevice;
  std::string m_followedPassthroughDevice;
  //! The outputs used in place of the two configured ones while those are not there (see
  //! FollowDisplay()), empty while they are
  std::string m_inPlaceOfDevice;
  std::string m_inPlaceOfPassthroughDevice;
  //! What ChooseOutputsForTheDisplay() last logged for each of the two settings
  std::string m_displayOutputTold[2];
  //! Hades: what FollowDisplay() last logged of an output kept for the user's own device
  //! (INTERNAL::DisplayInUseChoice::USER_OUTPUT), for each of the two settings; empty when none
  mutable std::string m_userOutputTold[2];
  //! Hades: what FollowDisplay() last logged of how each of the two settings is decided (issue #43)
  mutable std::string m_followTold[2];
  //! What LimitChannelsToDisplay() last logged (device, setting and channels), empty when it did
  //! not limit anything
  std::string m_channelsLimitTold;
  //! What ChannelsBeyondDisplay() last logged, empty while the setting is off
  std::string m_beyondEldTold;
  //! What LimitBitsToDisplay() last logged (device and bits), empty when it did not limit anything
  std::string m_bitsLimitTold;
  //! What ApplySettingsToFormat() last logged of a rate of PCM that the display does not take
  //! (device, the rate and the one used), empty when it did not change one
  std::string m_rateLimitTold;
  //! The audio data of the display of each output, the last ones read from a display of it in this
  //! run (DisplayAudioOf()), by "driver:name"
  std::map<std::string, AE::PCM::DisplayAudio> m_keptDisplayAudio;
  //! Hades: of each output that had a display in this run, by "driver:name", the last display it
  //! had and where its sound card is (PublishSoundOutputs())
  struct SoundSeen
  {
    KODI::UTILS::DisplayIdentity identity;
    std::string card;
    std::vector<std::string> suppliers;
    std::vector<uint8_t> eld; // (its ELD then)
  };
  std::map<std::string, SoundSeen> m_soundSeen;
  //! The channels of "Number of channels" before LimitChannelsToDisplay() (2.0 for S/PDIF)
  int m_channelsSetting{AE_CH_LAYOUT_2_0};
  //! What DolbyForDisplay() last logged, empty when it was not the case
  std::string m_dolbyForDisplayTold;
  //! What SayBackCentre() last logged, empty when it was not the case
  std::string m_backCentreTold;
  //! EncoderOpens(), by format
  std::map<int, bool> m_encoderOpens;
  //! The passthrough device that LoadSettings() took, for SupportsRaw(), which other threads
  //! call.
  std::string m_passthroughInUse;
  mutable CCriticalSection m_passthroughInUseLock;
  //! Hades: what KeptOnByUser() last logged for each output ("driver:name"); it runs from const
  //! methods, on more than one thread
  mutable CCriticalSection m_keptByUserLock;
  mutable std::map<std::string, std::string> m_keptByUserTold;
  bool m_bStateMachineSelfTrigger;
  std::chrono::milliseconds m_extTimeout;
  bool m_extError{false};
  //! The last InitSink() failed: the sink is opened again before anything is configured for
  //! m_sinkFormat.
  bool m_sinkInitFailed{false};
  unsigned int m_extErrorRetries{0};
  // Hades: in the error state, the display was lost and has not said it is back (DISPLAYRESET):
  // device changes do not bring the next try of the sink forward
  bool m_extDisplayLost{false};
  // Hades: configured, with the sink suspended for a lost display, device changes came: the
  // outputs are listed again when the display is back (DISPLAYRESET), unless only ELDs changed and
  // they are back as they were listed (ActiveAESuspendedChanges.h)
  INTERNAL::CSuspendedChanges m_extSuspendedChanges;
  bool m_extDrain;
  XbmcThreads::EndTime<> m_extDrainTimer;
  std::chrono::milliseconds m_extKeepConfig;
  bool m_extDeferData;
  //! Hades: the device change events acted on within the last second, and those kept to act on
  //! once when the bound allows (ActiveAEDeviceChangePace.h), with the wake-up for them
  INTERNAL::CDeviceChangePace m_extDeviceChangePace;
  CTimer m_extDeviceChangeTimer{[this] { DeviceChangeWakeUp(); }};
  //! Hades (3.0.1): configured, an ELD went away with no word of a lost display: it is waited for
  //! (ActiveAESuspendedChanges.h), with the wake-up for the end of the wait
  INTERNAL::CEldAway m_extEldAway;
  CTimer m_extEldAwayTimer{[this] { EldAwayWakeUp(); }};
  //! Hades: the device change events that came while the engine drained to reconfigure
  INTERNAL::CKeptDeviceChanges m_extReconfigureDeviceChanges;
  //! Settings changed while the engine was draining or its output was suspended.
  bool m_reloadSettings{false};
  bool m_extSuspended = false;
  bool m_isWinSysReg = false;

  enum
  {
    MODE_RAW,
    MODE_TRANSCODE,
    MODE_PCM
  }m_mode;

  CActiveAESink m_sink;
  AEAudioFormat m_sinkFormat;
  AEAudioFormat m_sinkRequestFormat;
  AEAudioFormat m_encoderFormat;
  AEAudioFormat m_internalFormat;
  AEAudioFormat m_inputFormat;
  AudioSettings m_settings;
  CEngineStats m_stats;
  IAEEncoder *m_encoder;
  std::string m_currDevice;
  std::string m_openedDevice;
  std::string m_openedDriver;
  std::map<std::string, AEPlayedOutput> m_played; //!< Hades: IAESink::GetPlayedOutput(), by device
  bool m_currentDeviceFollowsDefault{false};
  std::unique_ptr<CActiveAESettings> m_settingsHandler;

  // buffers
  std::unique_ptr<CActiveAEBufferPoolResample> m_sinkBuffers;
  AE::SOUND::Chain m_chain; //!< Hades: what the user does to decoded sound: nothing by default
  std::string m_equalizerTold; //!< whose they were in the log
  std::chrono::steady_clock::time_point m_chainFed{}; //!< the last time that the program went in
  std::optional<size_t> m_chainDry; //!< ChainFrames() where silence goes in after it (ChainStarves())
  bool m_chainShort{false}; //!< what can come out waits for what comes next (ChainHolds())
  std::unique_ptr<CActiveAEBufferPoolResample> m_vizBuffers;
  std::unique_ptr<CActiveAEBufferPool> m_vizBuffersInput;
  std::unique_ptr<CActiveAEBufferPool>
      m_silenceBuffers; // needed to drive gui sounds if we have no streams
  std::unique_ptr<CActiveAEBufferPool> m_encoderBuffers;

  // streams
  std::list<CActiveAEStream*> m_streams;
  std::list<std::unique_ptr<CActiveAEBufferPool>> m_discardBufferPools;
  unsigned int m_streamIdGen;

  // gui sounds
  struct SoundState
  {
    CActiveAESound *sound;
    int samples_played;
    //! Hades: a sound of what plays (IAE::MakeContentSound()) that began to go out over silence
    bool alone{false};
    //! ... and the samples it has left while it is faded out, as another one took its place
    std::optional<int> fading{};
  };
  std::list<SoundState> m_sounds_playing;
  std::vector<CActiveAESound*> m_sounds;

  float m_volume; // volume on a 0..1 scale corresponding to a proportion along the dB scale
  float m_volumeScaled; // multiplier to scale samples in order to achieve the volume specified in m_volume
  bool m_muted;
  bool m_sinkHasVolume;

  // viz
  std::vector<IAudioCallback*> m_audioCallback;
  bool m_vizInitialized;
  CCriticalSection m_vizLock;

  // polled via the interface
  float m_aeVolume;
  bool m_aeMuted;
  bool m_aeGUISoundForce;

  // Hades: a GUI sound whose samples did not fit the packet they were to be mixed into was told of
  // in the log (MixSounds())
  bool m_soundMismatchTold{false};
  // Hades: a sound of what plays was not played over passthrough, told once in the log
  bool m_contentSoundRawTold{false};

  float m_targetBufferLevel{0.0f};
  float m_initialTargetBufferLevel{0.0f};
};
};
